/*
 * drivers/usb/xhci.c - xHCI host controller driver (QEMU qemu-xhci)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Implements the xHCI subset a hobby OS needs:
 *   - capability/operational/runtime register discovery, reset and run
 *   - command ring and event ring with cycle-bit handling
 *   - DCBAA (device context base address array)
 *   - Enable Slot / Address Device / Configure Endpoint commands
 *   - port reset and speed detection, device enumeration
 *   - control (SETUP/DATA/STATUS) and bulk/interrupt transfers
 *   - doorbell ringing and poll-based event processing
 *
 * Event processing is poll-based: the transfer waits spin on the event
 * ring, which works under QEMU and keeps the IRQ path optional.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <hal/io.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <hw/pci.h>
#include <hw/usb_core.h>
#include <drivers/usb/xhci.h>

/* ------------------------------------------------------------ registers */

#define XHCI_CAPLENGTH     0x00
#define XHCI_HCSPARAMS1    0x04
#define XHCI_DBOFF         0x14
#define XHCI_RTSOFF        0x18

/* operational registers (base + CAPLENGTH) */
#define XHCI_USBCMD        0x00
#define XHCI_USBSTS        0x04
#define XHCI_PAGESIZE      0x08
#define XHCI_CRCR          0x18
#define XHCI_DCBAAP        0x30
#define XHCI_CONFIG        0x38

#define XHCI_CMD_RUN      (1u << 0)
#define XHCI_CMD_HCRST    (1u << 1)
#define XHCI_STS_HCH      (1u << 0)
#define XHCI_STS_CNR      (1u << 11)

/* port registers: opbase + 0x400 + n*0x10 (xHCI 1.2 5.4.x) */
#define XHCI_PORTSC(n)    (0x400u + (n) * 0x10u)
#define XHCI_PORT_CONNECT (1u << 0)
#define XHCI_PORT_RESET   (1u << 4)
#define XHCI_PORT_SPEED_SHIFT 25

/* runtime registers */
#define XHCI_IR0           0x20
#define XHCI_ERSTSZ         0x0C
#define XHCI_ERSTBA         0x10
#define XHCI_ERDP           0x18

#define XHCI_ERDP_DESI     (1u << 3)

/* ------------------------------------------------------------- TRB types */

#define TRB_NORMAL         1
#define TRB_SETUP_STAGE    2
#define TRB_DATA_STAGE     3
#define TRB_STATUS_STAGE   4
#define TRB_LINK           6
#define TRB_ENABLE_SLOT    9
#define TRB_ADDR_DEVICE    11
#define TRB_CONFIG_EP      12

#define TRB_TRANSFER_EVENT      32
#define TRB_COMMAND_COMPLETION  33

/* completion codes */
#define CC_SUCCESS          1
#define CC_SHORT_PACKET     13
#define CC_STALL            6

/* TRB control bits (DW3) */
#define TRB_CYCLE           (1u << 0)
#define TRB_IOC             (1u << 5)
#define TRB_IDT             (1u << 6)
#define TRB_TRT_SHIFT       16
#define TRB_TYPE_SHIFT      10

/* 16-byte TRB: DW0/DW1 = 64-bit parameter, DW2 = status/length,
 * DW3 = control (cycle, type, slot, endpoint). */
struct trb {
    volatile uint32_t dw0, dw1, dw2, dw3;
} __attribute__((packed));

/* Event ring segment table entry (16 bytes). */
struct erst_entry {
    volatile uint64_t addr;
    volatile uint32_t size;
    volatile uint32_t reserved;
} __attribute__((packed));

/* ---------------------------------------------------------- slot model */

struct xhci_slot {
    bool used;
    uint8_t slot_id;
    uint8_t port;
    uint8_t speed;
    uint8_t address;
    struct usb_device device;
    void* input_ctx;                 /* 4 KiB: A1/B1 + slot + 31 EP ctx */
    void* output_ctx;                /* device context, 4 KiB */
    struct xhci_ring ep_rings[XHCI_MAX_ENDPOINTS];
    bool ep_enabled[XHCI_MAX_ENDPOINTS];
};

/* Input context layout: A0 add flags (dword), A1 reserved, then B0 drop
 * flags, B1 reserved, then slot ctx (32 B) + 31 EP ctx (32 B each).
 * Spec 6.2.5.2: add/dword flags are 2 dwords, contexts start at +32. */
#define INPUT_ADD_FLAGS   0
#define INPUT_DROP_FLAGS  1
#define INPUT_CTX_BASE    8          /* in dwords: after 2+2+2+2 */
#define INPUT_SLOT_OFF    32         /* bytes from ctx base to slot ctx */

static struct {
    volatile uint8_t* cap;
    volatile uint8_t* op;
    volatile uint8_t* rt;
    volatile uint32_t* doorbells;
    uint32_t max_slots, max_ports, db_off, rt_off, cap_length;
    bool running;
    struct xhci_ring command_ring;
    struct xhci_ring event_ring;
    struct erst_entry* erst;
    uint64_t* dcbaap;
    struct xhci_slot slots[XHCI_MAX_SLOTS + 1];
    uint32_t device_count;
    uint8_t address_next;
    uint32_t event_dequeue;
    uint32_t event_cycle;
} g_xhci;

/* --------------------------------------------------------- register I/O */

static uint32_t rd32(volatile uint8_t* base, uint32_t off) {
    return *(volatile uint32_t*)(base + off);
}
static void wr32(volatile uint8_t* base, uint32_t off, uint32_t v) {
    *(volatile uint32_t*)(base + off) = v;
}
static void wr64(volatile uint8_t* base, uint32_t off, uint64_t v) {
    *(volatile uint64_t*)(base + off) = v;
}

/* Kernel PMM memory is identity-mapped in the kernel context, so the
 * physical address of a page returned by pmm_alloc_pages is its address. */
static phys_addr_t vtop(void* virt) {
    return (phys_addr_t)(uintptr_t)virt;
}

static int wait_mask(volatile uint8_t* base, uint32_t off, uint32_t mask,
                     bool set, uint32_t spins) {
    while (spins--) {
        uint32_t v = rd32(base, off);
        if (set ? (v & mask) : !(v & mask)) return 0;
    }
    return -ETIMEOUT;
}

/* ------------------------------------------------------------ ring core */

static int ring_alloc(struct xhci_ring* ring) {
    memset(ring, 0, sizeof(*ring));
    void* pages = pmm_alloc_pages(1);
    if (!pages) return -ENOMEM;
    ring->trbs = (volatile uint32_t*)pages;
    memset(pages, 0, PAGE_SIZE);
    ring->dma = (phys_addr_t)(uintptr_t)pages;
    ring->enqueue = 0;
    ring->cycle = 1;
    return 0;
}

static void ring_free(struct xhci_ring* ring) {
    if (ring->trbs) pmm_free_pages((void*)ring->trbs, 1);
    memset(ring, 0, sizeof(*ring));
}

/* TRB at a given index. */
static volatile struct trb* ring_trb(struct xhci_ring* r, uint32_t idx) {
    return (volatile struct trb*)((uint8_t*)r->trbs + idx * 16u);
}

/* Advance enqueue over the link TRB at the last slot. */
static void ring_advance(struct xhci_ring* r) {
    r->enqueue++;
    if (r->enqueue >= XHCI_RING_TRBS - 1u) {
        /* link TRB points to the ring start; cycle toggles when the
         * controller passes it. */
        volatile struct trb* link = ring_trb(r, XHCI_RING_TRBS - 1u);
        link->dw0 = (uint32_t)r->dma;
        link->dw1 = 0;
        link->dw2 = 0;
        link->dw3 = (TRB_LINK << TRB_TYPE_SHIFT) | TRB_CYCLE |
                    (r->cycle ? 0u : TRB_CYCLE);
        /* When the producer wraps it must toggle the cycle used for new
         * TRBs so the consumer can tell them apart. */
        link->dw3 |= (1u << 1);          /* TGSE: toggle cycle on link */
        r->enqueue = 0;
        r->cycle ^= 1;
    }
}

/* Enqueue one TRB with the current cycle bit. */
static void ring_put(struct xhci_ring* r, uint64_t param, uint32_t status,
                     uint32_t control) {
    volatile struct trb* t = ring_trb(r, r->enqueue);
    t->dw0 = (uint32_t)param;
    t->dw1 = (uint32_t)(param >> 32);
    t->dw2 = status;
    t->dw3 = control | (r->cycle ? TRB_CYCLE : 0);
    ring_advance(r);
}

static void xhci_db(uint32_t slot_id, uint32_t endpoint) {
    if (g_xhci.doorbells) g_xhci.doorbells[slot_id] = endpoint;
}

/* ------------------------------------------------------------- events */

/* Consume one event TRB if a fresh one is available. Returns 1 when an
 * event was consumed. Cycle state lives in g_xhci.event_cycle. */
static int event_next(uint32_t* out_type, uint32_t* out_code,
                     uint32_t* out_slot, uint32_t* out_ep,
                     uint64_t* out_param, uint32_t* out_len) {
    volatile struct trb* t = ring_trb(&g_xhci.event_ring, g_xhci.event_dequeue);
    if ((t->dw3 & TRB_CYCLE) != g_xhci.event_cycle) return 0;
    uint32_t type = (t->dw3 >> TRB_TYPE_SHIFT) & 0x3Fu;
    uint32_t code = (t->dw2 >> 24) & 0xFFu;
    uint32_t slot = (t->dw3 >> 24) & 0xFFu;
    uint32_t ep = (t->dw3 >> 16) & 0x1Fu;
    uint64_t param = (uint64_t)t->dw0 | ((uint64_t)t->dw1 << 32);
    uint32_t len = t->dw2 & 0x1FFFFu;
    g_xhci.event_dequeue = (g_xhci.event_dequeue + 1u) % XHCI_RING_TRBS;
    if (g_xhci.event_dequeue == 0) g_xhci.event_cycle ^= 1;
    if (out_type) *out_type = type;
    if (out_code) *out_code = code;
    if (out_slot) *out_slot = slot;
    if (out_ep) *out_ep = ep;
    if (out_param) *out_param = param;
    if (out_len) *out_len = len;
    return 1;
}

/* Update ERDP after consuming events. */
static void event_update_erdp(void) {
    uint64_t addr = g_xhci.event_ring.dma + g_xhci.event_dequeue * 16u;
    wr64(g_xhci.rt, XHCI_IR0 + XHCI_ERDP, addr | XHCI_ERDP_DESI);
}

/* Run one command on the command ring and wait for its completion. */
static int xhci_command(uint64_t param, uint32_t status, uint32_t control,
                        uint32_t* out_slot, uint32_t* out_code) {
    if (!g_xhci.running) return -ENODEV;
    ring_put(&g_xhci.command_ring, param, status, control | TRB_IOC);
    xhci_db(0, 0);
    uint32_t spins = 4000000u;
    while (spins--) {
        uint32_t type, code, slot;
        if (event_next(&type, &code, &slot, NULL, NULL, NULL)) {
            event_update_erdp();
            if (type == TRB_COMMAND_COMPLETION) {
                if (out_code) *out_code = code;
                if (out_slot) *out_slot = slot;
                return (code == CC_SUCCESS) ? 0 : -EIO;
            }
        }
    }
    return -ETIMEOUT;
}

/* ------------------------------------------------------------- contexts */

/* All contexts are 32 bytes (8 dwords). Device context: slot ctx then
 * EP1..EP31. Input context: 16 B of flags then the same layout. */
static uint32_t* ctx32(void* base, uint32_t index) {
    return (uint32_t*)((uint8_t*)base + 16u + index * 32u);
}

/* Endpoint context index: EP0 = 1; for endpoint N dir D it is N*2 + (D). */
static uint32_t ep_ctx_index(uint8_t ep_addr) {
    uint8_t number = ep_addr & 0x0Fu;
    uint8_t in = (ep_addr & 0x80u) ? 1u : 0u;
    return number ? (uint32_t)(number * 2u + in) : 1u;
}

/* Slot context dwords (xHCI 6.2.1): dw0 route/speed entries. */
static void fill_slot_ctx(uint32_t* sc, uint32_t port, uint8_t speed,
                          uint32_t num_eps) {
    memset(sc, 0, 32);
    sc[0] = (port & 0xFFu) | (1u << 31)        /* route string = port 1 */
            | (0u << 27);
    uint32_t speeds = speed == USB_SPEED_FULL ? 1u
                    : speed == USB_SPEED_LOW  ? 2u
                    : speed == USB_SPEED_HIGH ? 3u : 4u;
    sc[1] = (speeds << 20) | (num_eps << 27) | 1u;   /* hub=1, depth 0 */
}

/* Endpoint context dwords (xHCI 6.2.3). */
static void fill_ep_ctx(uint32_t* ec, uint32_t ep_type, uint16_t maxpkt,
                        uint8_t interval, phys_addr_t tr_dq) {
    memset(ec, 0, 32);
    ec[0] = (ep_type << 3) | 1u;      /* ctx type/iso/maxP, mult = 0 */
    ec[1] = interval;
    ec[2] = (uint32_t)tr_dq | 1u;      /* TR dequeue ptr, DCS = 1 */
    ec[3] = (uint32_t)(tr_dq >> 32);
    ec[4] = (uint32_t)maxpkt << 16;
    ec[5] = 0;
    ec[6] = maxpkt;                   /* average TRB length */
}

/* ep_type codes: 1=iso, 2=bulk, 3=interrupt; +4 for IN. */
static uint32_t ep_type_xhci(uint8_t usb_type, bool in) {
    uint32_t t = usb_type == USB_ENDPOINT_TYPE_BULK ? 2u
               : usb_type == USB_ENDPOINT_TYPE_INTERRUPT ? 3u : 2u;
    return in ? t + 4u : t;
}

/* -------------------------------------------------------- device setup */

/* Enable Slot + Address Device with a valid EP0 context. */
static int slot_address_device(struct xhci_slot* s, uint32_t port,
                               uint8_t speed) {
    uint32_t slot = 0;
    int result = xhci_command(0, 0, TRB_ENABLE_SLOT << TRB_TYPE_SHIFT,
                              &slot, NULL);
    if (result < 0) return result;
    if (slot == 0 || slot > XHCI_MAX_SLOTS) return -ENOSPC;

    memset(s, 0, sizeof(*s));
    s->used = true;
    s->slot_id = (uint8_t)slot;
    s->port = (uint8_t)port;
    s->speed = speed;
    s->address = g_xhci.address_next++;

    s->output_ctx = pmm_alloc_pages(1);
    s->input_ctx = pmm_alloc_pages(1);
    if (!s->output_ctx || !s->input_ctx) return -ENOMEM;
    memset(s->output_ctx, 0, PAGE_SIZE);
    memset(s->input_ctx, 0, PAGE_SIZE);
    result = ring_alloc(&s->ep_rings[0]);
    if (result < 0) return result;

    /* input context: add slot ctx + EP0 ctx */
    ((uint32_t*)s->input_ctx)[INPUT_ADD_FLAGS / 4] =
        (1u << 0) | (1u << 1);
    ((uint32_t*)s->input_ctx)[INPUT_DROP_FLAGS / 4] = 0;
    uint32_t* sc = ctx32(s->input_ctx, 0);
    fill_slot_ctx(sc, port, speed, 1);
    uint32_t* ec = ctx32(s->input_ctx, 1);
    uint16_t maxpkt0 = speed == USB_SPEED_LOW ? 8 : 64;
    fill_ep_ctx(ec, 4u, maxpkt0, 0, s->ep_rings[0].dma); /* 4 = control OUT */

    g_xhci.dcbaap[slot] = vtop(s->output_ctx);

    result = xhci_command(vtop(s->input_ctx), 0,
                          (TRB_ADDR_DEVICE << TRB_TYPE_SHIFT) |
                          ((uint32_t)s->slot_id << 24),
                          NULL, NULL);
    if (result < 0) return result;

    s->device.slot_id = (uint8_t)slot;
    s->device.address = s->address;
    s->device.speed = speed;
    s->device.max_packet_size0 = (uint8_t)maxpkt0;
    s->ep_enabled[0] = true;
    return 0;
}

/* ----------------------------------------------------- control transfer */

static int xhci_control_internal(struct xhci_slot* s,
                                 const struct usb_setup_packet* setup,
                                 void* data, size_t length) {
    if (!s || !setup) return -EINVAL;
    if (length && !data) return -EINVAL;
    struct xhci_ring* ring = &s->ep_rings[0];
    if (!ring->trbs) return -ENODEV;
    bool in = (setup->request_type & 0x80u) != 0;

    /* SETUP stage: setup packet as immediate data (IDT), 8 bytes.
     * TRT: 0 = no data, 2 = OUT data, 3 = IN data. */
    uint64_t imm;
    memcpy(&imm, setup, sizeof(*setup));
    uint32_t trt = length == 0 ? 0u : (in ? 3u : 2u);
    ring_put(ring, imm, 8u,
             (TRB_SETUP_STAGE << TRB_TYPE_SHIFT) | TRB_IDT |
             (trt << TRB_TRT_SHIFT));

    /* DATA stage (single TRB; control data <= 4 KiB per call). */
    if (length) {
        ring_put(ring, (uint64_t)(uintptr_t)data, (uint32_t)length,
                 (TRB_DATA_STAGE << TRB_TYPE_SHIFT) |
                 (in ? (1u << 16) : 0u) | TRB_IOC);
    }

    /* STATUS stage: IN if the data was OUT (or no data). */
    ring_put(ring, 0, 0,
             (TRB_STATUS_STAGE << TRB_TYPE_SHIFT) |
             ((length && !in) ? (1u << 16) : 0u) | TRB_IOC);
    xhci_db(s->slot_id, 1);

    uint32_t spins = 6000000u;
    while (spins--) {
        uint32_t type, code, slot, ep, len;
        if (event_next(&type, &code, &slot, &ep, NULL, &len)) {
            event_update_erdp();
            if (type == TRB_TRANSFER_EVENT && slot == s->slot_id && ep == 1) {
                if (code == CC_SUCCESS || code == CC_SHORT_PACKET)
                    return 0;
                if (code == CC_STALL) return -EPIPE;
                return -EIO;
            }
        }
    }
    return -ETIMEOUT;
}

int usb_control_transfer(struct usb_device* dev,
                         const struct usb_setup_packet* setup,
                         void* data, size_t length) {
    if (!dev || dev->slot_id == 0 || dev->slot_id > XHCI_MAX_SLOTS)
        return -ENODEV;
    struct xhci_slot* s = &g_xhci.slots[dev->slot_id];
    if (!s->used) return -ENODEV;
    return xhci_control_internal(s, setup, data, length);
}

/* ------------------------------------------------- endpoint configuration */

static int endpoint_configure(struct xhci_slot* s, uint8_t ep_addr,
                              uint8_t usb_type, uint16_t maxpkt,
                              uint8_t interval) {
    uint32_t idx = ep_ctx_index(ep_addr);
    if (idx == 0 || idx >= XHCI_MAX_ENDPOINTS) return -EINVAL;
    if (s->ep_rings[idx].trbs) return 0;          /* already configured */

    int result = ring_alloc(&s->ep_rings[idx]);
    if (result < 0) return result;

    ((uint32_t*)s->input_ctx)[INPUT_ADD_FLAGS / 4] = (1u << idx);
    ((uint32_t*)s->input_ctx)[INPUT_DROP_FLAGS / 4] = 0;
    uint32_t* ec = ctx32(s->input_ctx, idx);
    bool in = (ep_addr & 0x80u) != 0;
    fill_ep_ctx(ec, ep_type_xhci(usb_type, in), maxpkt, interval,
                s->ep_rings[idx].dma);

    result = xhci_command(vtop(s->input_ctx), 0,
                          (TRB_CONFIG_EP << TRB_TYPE_SHIFT) |
                          ((uint32_t)s->slot_id << 24),
                          NULL, NULL);
    if (result < 0) {
        ring_free(&s->ep_rings[idx]);
        return result;
    }
    s->ep_enabled[idx] = true;
    return 0;
}

/* ----------------------------------------------------- data transfers */

static int xhci_ep_transfer(struct usb_device* dev, uint8_t ep_addr,
                             void* buffer, size_t length, size_t* done) {
    if (!dev || dev->slot_id == 0 || dev->slot_id > XHCI_MAX_SLOTS)
        return -ENODEV;
    struct xhci_slot* s = &g_xhci.slots[dev->slot_id];
    if (!s->used) return -ENODEV;
    uint32_t idx = ep_ctx_index(ep_addr);
    if (idx == 0 || idx >= XHCI_MAX_ENDPOINTS) return -EINVAL;
    struct xhci_ring* ring = &s->ep_rings[idx];
    if (!ring->trbs) return -ENODEV;
    if (length && !buffer) return -EINVAL;
    if (length > 0x10000u) return -EINVAL;        /* 64 KiB per TRB */

    ring_put(ring, (uint64_t)(uintptr_t)buffer, (uint32_t)length,
             TRB_NORMAL << TRB_TYPE_SHIFT);
    xhci_db(s->slot_id, idx);

    uint32_t spins = 10000000u;
    while (spins--) {
        uint32_t type, code, slot, ep, len;
        if (event_next(&type, &code, &slot, &ep, NULL, &len)) {
            event_update_erdp();
            if (type == TRB_TRANSFER_EVENT && slot == s->slot_id &&
                ep == idx) {
                if (done) *done = len;
                if (code == CC_SUCCESS || code == CC_SHORT_PACKET)
                    return 0;
                if (code == CC_STALL) return -EPIPE;
                return -EIO;
            }
        }
    }
    return -ETIMEOUT;
}

int usb_transfer(struct usb_device* dev, uint8_t endpoint_address,
                 void* buffer, size_t length, size_t* done) {
    return xhci_ep_transfer(dev, endpoint_address, buffer, length, done);
}

size_t usb_device_count(void) { return g_xhci.device_count; }

struct usb_device* usb_device_at(size_t index) {
    if (index >= g_xhci.device_count) return NULL;
    uint32_t seen = 0;
    for (uint32_t i = 1; i <= XHCI_MAX_SLOTS; i++) {
        if (g_xhci.slots[i].used) {
            if (seen == index) return &g_xhci.slots[i].device;
            seen++;
        }
    }
    return NULL;
}

int xhci_device_info(uint32_t slot_id, struct xhci_device_info* out) {
    if (slot_id == 0 || slot_id > XHCI_MAX_SLOTS || !out)
        return -EINVAL;
    struct xhci_slot* s = &g_xhci.slots[slot_id];
    if (!s->used) return -ENODEV;
    out->slot_id = s->slot_id;
    out->address = s->address;
    out->class_code = s->device.class_code;
    out->vendor_id = s->device.vendor_id;
    out->product_id = s->device.product_id;
    out->max_packet_size0 = s->device.max_packet_size0;
    return 0;
}

int xhci_slot_count(void) { return (int)g_xhci.device_count; }

/* ---------------------------------------------------------- controller */

static int xhci_halt(void) {
    wr32(g_xhci.op, XHCI_USBCMD, 0);
    return wait_mask(g_xhci.op, XHCI_USBSTS, XHCI_STS_HCH, false, 100000);
}

static int xhci_reset(void) {
    int result = xhci_halt();
    if (result < 0) return result;
    wr32(g_xhci.op, XHCI_USBCMD, XHCI_CMD_HCRST);
    int result2 = wait_mask(g_xhci.op, XHCI_USBSTS, XHCI_STS_CNR, false,
                            100000);
    if (result2 < 0) return result2;
    return wait_mask(g_xhci.op, XHCI_USBSTS, XHCI_STS_HCH, false, 100000);
}

int xhci_init(uint64_t mmio_base) {
    if (g_xhci.running) return 0;
    if (!mmio_base) return -EINVAL;

    /* map the MMIO window (2 pages cover all registers we touch) */
    uintptr_t base = (uintptr_t)mmio_base & ~(uintptr_t)(PAGE_SIZE - 1);
    for (uintptr_t page = base; page < base + 2 * PAGE_SIZE;
         page += PAGE_SIZE) {
        int mapped = vmm_map(vmm_kernel_context(), (void*)page,
                             (phys_addr_t)page,
                             VMM_PRESENT | VMM_WRITABLE | VMM_NOCACHE);
        if (mapped < 0) return mapped;
    }

    memset(&g_xhci.slots, 0, sizeof(g_xhci.slots));
    g_xhci.cap = (volatile uint8_t*)base;
    g_xhci.cap_length = rd32(g_xhci.cap, XHCI_CAPLENGTH) & 0xFFu;
    uint32_t hcs1 = rd32(g_xhci.cap, XHCI_HCSPARAMS1);
    g_xhci.max_slots = (hcs1 & 0xFFu) + 1u;
    g_xhci.max_ports = (hcs1 >> 24) & 0xFFu;
    g_xhci.db_off = rd32(g_xhci.cap, XHCI_DBOFF) & 0xFFFFFFFCu;
    g_xhci.rt_off = rd32(g_xhci.cap, XHCI_RTSOFF) & 0xFFFFFFFCu;
    g_xhci.op = g_xhci.cap + g_xhci.cap_length;
    g_xhci.rt = g_xhci.cap + g_xhci.rt_off;
    g_xhci.doorbells = (volatile uint32_t*)(g_xhci.cap + g_xhci.db_off);

    klog_info("xhci", "controller: %u slots, %u ports, db=+%#x rt=+%#x",
              g_xhci.max_slots, g_xhci.max_ports, g_xhci.db_off,
              g_xhci.rt_off);

    int result = xhci_reset();
    if (result < 0) {
        klog_err("xhci", "controller reset failed");
        return result;
    }

    /* DCBAA (slot count + 1 entries) */
    g_xhci.dcbaap = kzalloc((g_xhci.max_slots + 1u) * sizeof(uint64_t));
    if (!g_xhci.dcbaap) return -ENOMEM;
    wr64(g_xhci.op, XHCI_DCBAAP, vtop(g_xhci.dcbaap));

    /* command ring (CRCR bit 0 = cycle) */
    result = ring_alloc(&g_xhci.command_ring);
    if (result < 0) return result;
    wr64(g_xhci.op, XHCI_CRCR, g_xhci.command_ring.dma | 1u);

    /* event ring + single-segment ERST */
    result = ring_alloc(&g_xhci.event_ring);
    if (result < 0) return result;
    g_xhci.erst = kzalloc(sizeof(struct erst_entry));
    if (!g_xhci.erst) return -ENOMEM;
    g_xhci.erst->addr = g_xhci.event_ring.dma;
    g_xhci.erst->size = XHCI_RING_TRBS;
    wr32(g_xhci.rt, XHCI_IR0 + XHCI_ERSTSZ, 1);
    wr64(g_xhci.rt, XHCI_IR0 + XHCI_ERSTBA, vtop(g_xhci.erst));
    g_xhci.event_dequeue = 0;
    g_xhci.event_cycle = 1;
    wr64(g_xhci.rt, XHCI_IR0 + XHCI_ERDP,
         g_xhci.event_ring.dma | XHCI_ERDP_DESI);

    /* max device slots enabled, run the controller */
    wr32(g_xhci.op, XHCI_CONFIG, g_xhci.max_slots & 0xFFu);
    wr32(g_xhci.op, XHCI_USBCMD, XHCI_CMD_RUN);
    result = wait_mask(g_xhci.op, XHCI_USBSTS, XHCI_STS_HCH, false, 200000);
    if (result < 0) {
        klog_err("xhci", "controller did not start");
        return result;
    }
    g_xhci.running = true;
    g_xhci.address_next = 1;
    klog_info("xhci", "controller running");
    return 0;
}

int xhci_pci_init(void) {
    struct pci_device* dev = pci_find_class(PCI_CLASS_USB, 0x03, 0);
    if (!dev) {
        klog_info("xhci", "no xHCI controller found");
        return 0;
    }
    uint32_t bar = dev->bar[0];
    if (!bar || (bar & 1u)) {
        klog_err("xhci", "BAR0 is not MMIO");
        return -ENODEV;
    }
    uint32_t command = pci_read_config(dev->bus, dev->slot, dev->function,
                                       PCI_COMMAND);
    pci_write_config(dev->bus, dev->slot, dev->function, PCI_COMMAND,
                     (command & 0xFFFFu) | 0x6u);        /* MSE | BME */
    int result = xhci_init((uint64_t)(bar & ~0xFu));
    if (result < 0) return result;
    return usb_enumerate_ports();
}

bool xhci_is_running(void) { return g_xhci.running; }

void xhci_shutdown(void) {
    if (!g_xhci.running) return;
    (void)xhci_halt();
    g_xhci.running = false;
    ring_free(&g_xhci.command_ring);
    ring_free(&g_xhci.event_ring);
    for (uint32_t i = 1; i <= XHCI_MAX_SLOTS; i++) {
        struct xhci_slot* s = &g_xhci.slots[i];
        if (!s->used) continue;
        for (uint32_t e = 0; e < XHCI_MAX_ENDPOINTS; e++)
            ring_free(&s->ep_rings[e]);
        if (s->input_ctx) pmm_free_pages(s->input_ctx, 1);
        if (s->output_ctx) pmm_free_pages(s->output_ctx, 1);
        memset(s, 0, sizeof(*s));
    }
    if (g_xhci.erst) kfree(g_xhci.erst);
    if (g_xhci.dcbaap) kfree(g_xhci.dcbaap);
    g_xhci.erst = NULL;
    g_xhci.dcbaap = NULL;
}

int xhci_ring_doorbell(uint32_t slot, uint32_t endpoint) {
    if (!g_xhci.running || slot >= XHCI_MAX_SLOTS) return -EINVAL;
    xhci_db(slot, endpoint);
    return 0;
}

/* -------------------------------------------------------- enumeration */

static int port_reset_and_wait(uint32_t port) {
    volatile uint8_t* op = g_xhci.op;
    uint32_t portsc = rd32(op, XHCI_PORTSC(port));
    portsc = (portsc & ~(1u << 28) /* RWS bits: preserve most */)
             | XHCI_PORT_RESET;
    wr32(op, XHCI_PORTSC(port), portsc);
    uint32_t spins = 5000000u;
    while (spins--) {
        portsc = rd32(op, XHCI_PORTSC(port));
        if (!(portsc & XHCI_PORT_RESET)) break;
    }
    if (!spins) return -ETIMEOUT;
    /* clear change bits (write-1-to-clear: CSC/PLC etc.) */
    portsc = rd32(op, XHCI_PORTSC(port));
    wr32(op, XHCI_PORTSC(port), portsc & 0x0F0100u);
    return 0;
}

/* Read the full configuration and populate endpoints of the device. */
static int read_configuration(struct xhci_slot* s) {
    struct usb_device* dev = &s->device;
    struct usb_setup_packet get_cfg = {
        .request_type = 0x80, .request = USB_REQUEST_GET_DESCRIPTOR,
        .value = (uint16_t)(USB_DESCRIPTOR_CONFIGURATION << 8),
        .index = 0, .length = 128,
    };
    uint8_t cfgbuf[128];
    memset(cfgbuf, 0, sizeof(cfgbuf));
    int result = xhci_control_internal(s, &get_cfg, cfgbuf, 128);
    if (result < 0) return result;
    uint32_t total = (uint32_t)cfgbuf[2] | ((uint32_t)cfgbuf[3] << 8);
    if (total < 4 || total > sizeof(cfgbuf)) total = 4;
    uint32_t at = 0;
    while (at + 2 <= total) {
        uint8_t len = cfgbuf[at];
        uint8_t type = cfgbuf[at + 1];
        if (len < 2) break;
        if (at + len > total) break;
        if (type == USB_DESCRIPTOR_INTERFACE && len >= 9) {
            dev->class_code = cfgbuf[at + 5];
            dev->subclass = cfgbuf[at + 6];
            dev->protocol = cfgbuf[at + 7];
        } else if (type == USB_DESCRIPTOR_ENDPOINT && len >= 7) {
            if (dev->endpoint_count < USB_DEV_ENDPOINTS_MAX) {
                memcpy(&dev->endpoints[dev->endpoint_count], cfgbuf + at, 7);
                dev->endpoint_count++;
            }
        }
        at += len;
    }
    return 0;
}

static int enumerate_port(uint32_t port) {
    uint32_t portsc = rd32(g_xhci.op, XHCI_PORTSC(port));
    if (!(portsc & XHCI_PORT_CONNECT)) return 0;
    uint8_t speed;
    switch ((portsc >> XHCI_PORT_SPEED_SHIFT) & 0x7u) {
    case 1: speed = USB_SPEED_FULL; break;
    case 2: speed = USB_SPEED_LOW; break;
    case 3: speed = USB_SPEED_HIGH; break;
    case 4: speed = USB_SPEED_SUPER; break;
    default: speed = USB_SPEED_FULL; break;
    }

    int result = port_reset_and_wait(port);
    if (result < 0) return result;

    struct xhci_slot* free_slot = NULL;
    for (uint32_t i = 1; i <= XHCI_MAX_SLOTS && !free_slot; i++)
        if (!g_xhci.slots[i].used) free_slot = &g_xhci.slots[i];
    if (!free_slot) return -ENOSPC;

    result = slot_address_device(free_slot, port, speed);
    if (result < 0) return result;
    struct usb_device* dev = &free_slot->device;

    /* device descriptor (vendor/product/class) */
    struct usb_setup_packet get_dev = {
        .request_type = 0x80, .request = USB_REQUEST_GET_DESCRIPTOR,
        .value = (uint16_t)(USB_DESCRIPTOR_DEVICE << 8), .index = 0,
        .length = 18,
    };
    struct usb_device_descriptor desc;
    memset(&desc, 0, sizeof(desc));
    result = xhci_control_internal(free_slot, &get_dev, &desc, 18);
    if (result < 0) return result;
    if (desc.length < 18 || desc.descriptor_type != USB_DESCRIPTOR_DEVICE)
        return -EPIPE;
    dev->vendor_id = desc.vendor_id;
    dev->product_id = desc.product_id;
    dev->max_packet_size0 = desc.max_packet_size0;

    /* set configuration 1 */
    struct usb_setup_packet set_cfg = {
        .request_type = 0x00, .request = USB_REQUEST_SET_CONFIGURATION,
        .value = 1, .index = 0, .length = 0,
    };
    result = xhci_control_internal(free_slot, &set_cfg, NULL, 0);
    if (result < 0) return result;
    dev->configured = true;

    /* endpoints from the configuration descriptor */
    result = read_configuration(free_slot);
    if (result < 0) return result;

    for (uint8_t i = 0; i < dev->endpoint_count; i++) {
        struct usb_endpoint_descriptor* e = &dev->endpoints[i];
        result = endpoint_configure(free_slot, e->endpoint_address,
                                    e->attributes & 3u, e->max_packet_size,
                                    e->interval);
        if (result < 0)
            klog_warn("xhci", "endpoint %#x config failed: %d",
                      e->endpoint_address, result);
    }

    g_xhci.device_count++;
    klog_info("xhci", "port %u: %04x:%04x class %u, %u endpoint(s)",
              port, dev->vendor_id, dev->product_id, dev->class_code,
              dev->endpoint_count);
    return 1;
}

int usb_enumerate_ports(void) {
    if (!g_xhci.running) return -ENODEV;
    int found = 0;
    uint32_t ports = g_xhci.max_ports < 32 ? g_xhci.max_ports : 32;
    for (uint32_t port = 0; port < ports; port++) {
        int result = enumerate_port(port);
        if (result > 0) found += result;
        else if (result < 0)
            klog_warn("xhci", "port %u enumeration failed: %d",
                      port, result);
    }
    klog_info("xhci", "enumeration complete: %u device(s)", found);
    return found;
}

/* Event poll hook (periodic tick drains leftover events). */
void xhci_event_poll(void) {
    if (!g_xhci.running) return;
    uint32_t consumed = 0;
    while (event_next(NULL, NULL, NULL, NULL, NULL, NULL) && consumed < 64)
        consumed++;
    if (consumed) event_update_erdp();
}
