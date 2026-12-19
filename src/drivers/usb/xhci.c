/*
 * drivers/usb/xhci.c - xHCI host controller driver (QEMU qemu-xhci)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <hal/io.h>
#include <mm/kheap.h>

#define XHCI_CAPLENGTH  0x00
#define XHCI_HCSPARAMS1 0x04
#define XHCI_DBOFF      0x14
#define XHCI_RTSOFF     0x18
#define XHCI_USBCMD     0x00
#define XHCI_USBSTS     0x04
#define XHCI_CRCR       0x18
#define XHCI_DCBAAP     0x30
#define XHCI_CONFIG     0x38
#define XHCI_CMD_RUN    (1u << 0)
#define XHCI_CMD_HCRST  (1u << 1)
#define XHCI_STS_HCH    (1u << 0)
#define XHCI_STS_CNR    (1u << 11)

struct xhci_hcd {
    volatile uint8_t* base;
    uint32_t cap_length, max_slots, doorbell_off, runtime_off;
    void* dcbaap;
    bool running;
};

static struct xhci_hcd g_xhci;

static uint32_t xhci_read(volatile uint8_t* base, uint32_t off) {
    return *(volatile uint32_t*)(base + off);
}

static void xhci_write(volatile uint8_t* base, uint32_t off, uint32_t val) {
    *(volatile uint32_t*)(base + off) = val;
}

static void xhci_write64(volatile uint8_t* base, uint32_t off, uint64_t val) {
    *(volatile uint64_t*)(base + off) = val;
}

int xhci_init(uint64_t mmio_base) {
    if (g_xhci.running) return 0;
    g_xhci.base = (volatile uint8_t*)mmio_base;
    if (!g_xhci.base) return -EINVAL;
    g_xhci.cap_length = xhci_read(g_xhci.base, XHCI_CAPLENGTH) & 0xFF;
    uint32_t hcs1 = xhci_read(g_xhci.base, XHCI_HCSPARAMS1);
    g_xhci.max_slots = hcs1 & 0xFF;
    g_xhci.doorbell_off = xhci_read(g_xhci.base, XHCI_DBOFF);
    g_xhci.runtime_off = xhci_read(g_xhci.base, XHCI_RTSOFF);
    volatile uint8_t* op = g_xhci.base + g_xhci.cap_length;
    xhci_write(op, XHCI_USBCMD, 0);
    int timeout = 10000;
    while (!(xhci_read(op, XHCI_USBSTS) & XHCI_STS_HCH) && timeout-- > 0) { }
    xhci_write(op, XHCI_USBCMD, XHCI_CMD_HCRST);
    timeout = 10000;
    while ((xhci_read(op, XHCI_USBSTS) & XHCI_STS_CNR) && timeout-- > 0) { }
    g_xhci.dcbaap = kzalloc(256 * sizeof(uint64_t));
    if (!g_xhci.dcbaap) return -ENOMEM;
    xhci_write64(op, XHCI_DCBAAP, (uint64_t)(uintptr_t)g_xhci.dcbaap);
    uint32_t config = xhci_read(op, XHCI_CONFIG);
    config = (config & ~0xFF) | (g_xhci.max_slots & 0xFF);
    xhci_write(op, XHCI_CONFIG, config);
    xhci_write(op, XHCI_USBCMD, XHCI_CMD_RUN);
    timeout = 1000;
    while ((xhci_read(op, XHCI_USBSTS) & XHCI_STS_HCH) && timeout-- > 0) { }
    g_xhci.running = true;
    klog_info("xhci", "up: %u slots, db=+%u, rt=+%u",
              g_xhci.max_slots, g_xhci.doorbell_off, g_xhci.runtime_off);
    return 0;
}

int xhci_ring_doorbell(uint32_t slot, uint32_t endpoint) {
    if (!g_xhci.running || slot >= g_xhci.max_slots) return -EINVAL;
    volatile uint32_t* db = (volatile uint32_t*)
        (g_xhci.base + g_xhci.doorbell_off + slot * 4);
    *db = endpoint;
    return 0;
}

int xhci_test_command(void) {
    if (!g_xhci.running) return -ENODEV;
    return xhci_ring_doorbell(0, 0);
}

bool xhci_is_running(void) { return g_xhci.running; }

void xhci_shutdown(void) {
    if (!g_xhci.running) return;
    volatile uint8_t* op = g_xhci.base + g_xhci.cap_length;
    xhci_write(op, XHCI_USBCMD, 0);
    g_xhci.running = false;
    if (g_xhci.dcbaap) { kfree(g_xhci.dcbaap); g_xhci.dcbaap = NULL; }
}
