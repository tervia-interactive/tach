/*
 * drivers/input/virtio_input.c - virtio-input keyboard (modern PCI)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Virtio 1.0 modern PCI interface: the common/notify regions are located
 * through the vendor capabilities in PCI config space. Eight 8-byte event
 * buffers are posted to queue 0 and refilled as the device reports key
 * events; decoded characters go to the shared keyboard queue
 * (keyboard_inject), so virtio and PS/2 input follow the same TTY path.
 */
#include <drivers/input/virtio_input.h>
#include <drivers/input/keyboard.h>
#include <fs/devfs.h>
#include <fs/vfs.h>
#include <hw/pci.h>
#include <hal/io.h>
#include <hal/paging.h>
#include <kernel/errno.h>
#include <kernel/klog.h>
#include <kernel/string.h>
#include <mm/pmm.h>
#include <mm/vmm.h>

#define VIRTIO_VENDOR 0x1AF4
#define VIRTIO_INPUT_DEVICE 0x1052

#define VIRTIO_CAP_COMMON 1
#define VIRTIO_CAP_NOTIFY 2

#define COMMON_DEVICE_FEATURE_SELECT 0x00
#define COMMON_DEVICE_FEATURE        0x04
#define COMMON_DRIVER_FEATURE_SELECT 0x08
#define COMMON_DRIVER_FEATURE        0x0C
#define COMMON_DEVICE_STATUS        0x14
#define COMMON_QUEUE_SELECT         0x16
#define COMMON_QUEUE_SIZE           0x18
#define COMMON_QUEUE_ENABLE         0x1C
#define COMMON_QUEUE_NOTIFY_OFF     0x1E
#define COMMON_QUEUE_DESC           0x20
#define COMMON_QUEUE_DRIVER         0x28
#define COMMON_QUEUE_DEVICE         0x30

#define STATUS_ACK        0x01
#define STATUS_DRIVER     0x02
#define STATUS_FEATURES   0x08
#define STATUS_DRIVER_OK  0x04

#define VIRTQ_DESC_F_WRITE 0x2
#define VIRTIO_INPUT_BUFFERS 8
#define VIRTIO_SPINS 10000000u

struct virtq_desc {
    uint64_t address;
    uint32_t length;
    uint16_t flags;
    uint16_t next;
} __attribute__((packed));

struct virtq_avail {
    uint16_t flags;
    uint16_t index;
    uint16_t ring[];
} __attribute__((packed));

struct virtq_used_element {
    uint32_t id;
    uint32_t length;
} __attribute__((packed));

struct virtq_used {
    uint16_t flags;
    uint16_t index;
    struct virtq_used_element ring[];
} __attribute__((packed));

struct virtio_input_event {
    uint16_t type;
    uint16_t code;
    uint32_t value;
} __attribute__((packed));

struct virtio_input_device {
    volatile uint8_t* common;
    volatile uint8_t* notify;
    uint32_t notify_multiplier;
    uint16_t notify_offset;
    uint16_t queue_size;
    struct virtq_desc* descriptors;
    struct virtq_avail* available;
    volatile struct virtq_used* used;
    struct virtio_input_event* events;
    uint16_t last_used;
    bool present;
};

static struct virtio_input_device g_device;
static bool g_shift;
static bool g_caps;

/* Event queue for /dev/input/event0 (EV_KEY/EV_REL/EV_ABS/buttons). */
#define INPUT_EVENT_QUEUE 64
struct input_event_record {
    uint16_t type;
    uint16_t code;
    int32_t value;
};
static struct input_event_record g_events[INPUT_EVENT_QUEUE];
static uint8_t g_event_head;
static uint8_t g_event_tail;

static void queue_event(uint16_t type, uint16_t code, int32_t value) {
    uint8_t next = (uint8_t)((g_event_tail + 1) % INPUT_EVENT_QUEUE);
    if (next == g_event_head) return; /* full: drop */
    g_events[g_event_tail].type = type;
    g_events[g_event_tail].code = code;
    g_events[g_event_tail].value = value;
    g_event_tail = next;
}

static ssize_t input_event_read(struct vnode* vnode, void* buffer,
                                size_t count, int64_t offset) {
    (void)vnode; (void)offset;
    if (!buffer) return -EINVAL;
    size_t copied = 0;
    while (g_event_head != g_event_tail &&
           copied + sizeof(struct input_event_record) <= count) {
        memcpy((uint8_t*)buffer + copied, &g_events[g_event_head],
               sizeof(struct input_event_record));
        g_event_head = (uint8_t)((g_event_head + 1) % INPUT_EVENT_QUEUE);
        copied += sizeof(struct input_event_record);
    }
    return copied ? (ssize_t)copied : -EAGAIN;
}

static struct vnode_ops g_input_event_ops = {
    .read = input_event_read
};

static uint8_t common_read8(struct virtio_input_device* device, size_t offset) {
    return device->common[offset];
}

static void common_write8(struct virtio_input_device* device, size_t offset,
                          uint8_t value) {
    device->common[offset] = value;
}

static uint32_t common_read32(struct virtio_input_device* device,
                              size_t offset) {
    return *(volatile uint32_t*)(device->common + offset);
}

static void common_write32(struct virtio_input_device* device, size_t offset,
                           uint32_t value) {
    *(volatile uint32_t*)(device->common + offset) = value;
}

static void common_write64(struct virtio_input_device* device,
                           size_t low_offset, uint64_t value) {
    common_write32(device, low_offset, (uint32_t)value);
    common_write32(device, low_offset + 4, (uint32_t)(value >> 32));
}

static char key_letter(char base, bool shift, bool caps) {
    bool upper = shift != caps;
    return upper ? (char)(base - 'a' + 'A') : base;
}

static char decode_key(uint16_t code, bool shift, bool caps) {
    static const char digits[] = "1234567890";
    static const char shifted_digits[] = "!@#$%^&*()";
    static const char row_qwerty[] = "qwertyuiop";
    static const char row_asdf[] = "asdfghjkl";
    static const char row_zxcv[] = "zxcvbnm";
    if (code >= 2 && code <= 11)
        return shift ? shifted_digits[code - 2] : digits[code - 2];
    if (code >= 16 && code <= 25)
        return key_letter(row_qwerty[code - 16], shift, caps);
    if (code >= 30 && code <= 38)
        return key_letter(row_asdf[code - 30], shift, caps);
    if (code >= 44 && code <= 50)
        return key_letter(row_zxcv[code - 44], shift, caps);
    switch (code) {
        case 1: return 27;
        case 12: return shift ? '_' : '-';
        case 13: return shift ? '+' : '=';
        case 14: return '\b';
        case 15: return '\t';
        case 26: return shift ? '{' : '[';
        case 27: return shift ? '}' : ']';
        case 28: return '\n';
        case 39: return shift ? ':' : ';';
        case 40: return shift ? '"' : '\'';
        case 41: return shift ? '~' : '`';
        case 43: return shift ? '|' : '\\';
        case 51: return shift ? '<' : ',';
        case 52: return shift ? '>' : '.';
        case 53: return shift ? '?' : '/';
        case 57: return ' ';
        default: return 0;
    }
}

static void handle_event(const struct virtio_input_event* event) {
    /* Every event (keys, relative/absolute motion, buttons) is visible to
     * userland through /dev/input/event0. */
    queue_event(event->type, event->code, (int32_t)event->value);
    if (event->type != 1) return; /* keyboard decoding is EV_KEY only */
    if (event->code == 42 || event->code == 54) {
        g_shift = event->value != 0;
        return;
    }
    if (event->code == 58 && event->value == 1) {
        g_caps = !g_caps;
        return;
    }
    if (event->value == 0) return; /* release */
    char c = decode_key(event->code, g_shift, g_caps);
    if (c) keyboard_inject(c);
}

void virtio_input_poll(void) {
    struct virtio_input_device* device = &g_device;
    if (!device->present) return;
    uint16_t size = device->queue_size;
    bool reposted = false;
    while (device->used->index != device->last_used) {
        uint32_t id = device->used->ring[device->last_used % size].id;
        if (id < VIRTIO_INPUT_BUFFERS) {
            handle_event(&device->events[id]);
            device->available->ring[device->available->index % size] =
                (uint16_t)id;
            __sync_synchronize();
            device->available->index++;
            reposted = true;
        }
        device->last_used++;
    }
    if (reposted) {
        __sync_synchronize();
        *(volatile uint16_t*)(device->notify +
            device->notify_multiplier * device->notify_offset) = 0;
    }
}

/* First vendor capability with cfg_type, from PCI config space. */
static int find_capability(struct pci_device* pci, uint8_t wanted_type,
                           uint8_t* bar, uint32_t* offset, uint32_t* length,
                           uint32_t* extra) {
    uint32_t status = pci_read_config(pci->bus, pci->slot, pci->function,
                                     PCI_STATUS);
    if (!(status & (1u << 4))) return -ENODEV;
    uint8_t capability = (uint8_t)(pci_read_config(pci->bus, pci->slot,
        pci->function, 0x34) & 0xFCu);
    for (int guard = 0; capability && guard < 48; guard++) {
        uint8_t id = (uint8_t)pci_read_config(pci->bus, pci->slot,
                                             pci->function, capability);
        uint8_t next = (uint8_t)pci_read_config(pci->bus, pci->slot,
                                               pci->function, capability + 1);
        if (id == 0x09) {
            uint8_t type = (uint8_t)pci_read_config(pci->bus, pci->slot,
                                                   pci->function,
                                                   capability + 3);
            if (type == wanted_type) {
                *bar = (uint8_t)pci_read_config(pci->bus, pci->slot,
                                               pci->function,
                                               capability + 4);
                *offset = pci_read_config(pci->bus, pci->slot, pci->function,
                                          capability + 8);
                *length = pci_read_config(pci->bus, pci->slot, pci->function,
                                          capability + 12);
                if (extra)
                    *extra = pci_read_config(pci->bus, pci->slot,
                                            pci->function, capability + 16);
                return 0;
            }
        }
        capability = (uint8_t)(next & 0xFCu);
    }
    return -ENODEV;
}

static uint64_t pci_bar_address(struct pci_device* pci, uint8_t bar) {
    uint64_t address = pci->bar[bar] & ~0xFu;
    if ((pci->bar[bar] & 0x4u) && bar + 1 < 6)
        address |= (uint64_t)pci->bar[bar + 1] << 32;
    return address;
}

static int map_region(uint64_t address, uint32_t length) {
    if (!address || address > (uint64_t)(uintptr_t)-1) return -ENODEV;
    uintptr_t base = (uintptr_t)address;
    for (uintptr_t page = base; page < base + length; page += PAGE_SIZE) {
        int result = arch_paging_map(vmm_kernel_context()->page_table, page,
                                     (phys_addr_t)page,
                                     VMM_PRESENT | VMM_WRITABLE);
        if (result < 0) return result;
    }
    return 0;
}

int virtio_input_init(void) {
    struct pci_device* controller = NULL;
    for (size_t i = 0; i < pci_device_count() && !controller; i++) {
        struct pci_device* candidate = pci_device_at(i);
        if (!candidate || candidate->vendor_id != VIRTIO_VENDOR) continue;
        if (candidate->device_id == VIRTIO_INPUT_DEVICE)
            controller = candidate;
    }
    if (!controller) return 0;

    uint32_t command = pci_read_config(controller->bus, controller->slot,
                                       controller->function, PCI_COMMAND);
    pci_write_config(controller->bus, controller->slot, controller->function,
                     PCI_COMMAND, (command & 0xFFFFu) | 0x6u);

    uint8_t common_bar, notify_bar;
    uint32_t common_offset, common_length, notify_offset, notify_length;
    uint32_t notify_multiplier = 0;
    if (find_capability(controller, VIRTIO_CAP_COMMON, &common_bar,
                        &common_offset, &common_length, NULL) < 0)
        return -ENODEV;
    if (find_capability(controller, VIRTIO_CAP_NOTIFY, &notify_bar,
                        &notify_offset, &notify_length,
                        &notify_multiplier) < 0)
        return -ENODEV;

    uint64_t common_address = pci_bar_address(controller, common_bar) +
                              common_offset;
    uint64_t notify_address = pci_bar_address(controller, notify_bar) +
                              notify_offset;
    int result = map_region(common_address, common_length);
    if (result < 0) return result;
    result = map_region(notify_address, notify_length);
    if (result < 0) return result;

    struct virtio_input_device* device = &g_device;
    memset(device, 0, sizeof(*device));
    device->common = (volatile uint8_t*)(uintptr_t)common_address;
    device->notify = (volatile uint8_t*)(uintptr_t)notify_address;
    device->notify_multiplier = notify_multiplier;

    common_write8(device, COMMON_DEVICE_STATUS, 0);
    for (uint32_t spin = 0; spin < VIRTIO_SPINS; spin++)
        if (common_read8(device, COMMON_DEVICE_STATUS) == 0) break;
    common_write8(device, COMMON_DEVICE_STATUS, STATUS_ACK);
    common_write8(device, COMMON_DEVICE_STATUS, STATUS_ACK | STATUS_DRIVER);

    common_write32(device, COMMON_DEVICE_FEATURE_SELECT, 0);
    uint32_t device_features = common_read32(device, COMMON_DEVICE_FEATURE);
    (void)device_features;
    common_write32(device, COMMON_DRIVER_FEATURE_SELECT, 0);
    common_write32(device, COMMON_DRIVER_FEATURE, 0);
    /* VIRTIO_F_VERSION_1 is feature bit 32: select 1, write bit 0. */
    common_write32(device, COMMON_DRIVER_FEATURE_SELECT, 1);
    common_write32(device, COMMON_DRIVER_FEATURE, 1);
    common_write8(device, COMMON_DEVICE_STATUS,
                  STATUS_ACK | STATUS_DRIVER | STATUS_FEATURES);
    if (!(common_read8(device, COMMON_DEVICE_STATUS) & STATUS_FEATURES))
        return -ENODEV;

    *(volatile uint16_t*)(device->common + COMMON_QUEUE_SELECT) = 0;
    uint16_t queue_size = (uint16_t)(common_read32(device, COMMON_QUEUE_SIZE) &
                                     0xFFFFu);
    if (!queue_size || queue_size < VIRTIO_INPUT_BUFFERS) return -ENODEV;
    device->queue_size = queue_size;

    size_t descriptor_bytes = (size_t)queue_size * sizeof(struct virtq_desc);
    size_t available_bytes = 6 + (size_t)queue_size * 2;
    uintptr_t used_offset = (descriptor_bytes + available_bytes + 4095) &
                            ~(uintptr_t)4095;
    size_t used_bytes = 6 + (size_t)queue_size * sizeof(struct virtq_used_element);
    size_t queue_bytes = used_offset + used_bytes;
    size_t queue_pages = (queue_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    void* queue = pmm_alloc_pages(queue_pages);
    void* events = pmm_alloc_pages(1);
    if (!queue || !events) return -ENOMEM;
    memset(queue, 0, queue_pages * PAGE_SIZE);
    memset(events, 0, PAGE_SIZE);

    device->descriptors = (struct virtq_desc*)queue;
    device->available = (struct virtq_avail*)((uint8_t*)queue +
                                               descriptor_bytes);
    device->used = (struct virtq_used*)((uint8_t*)queue + used_offset);
    device->events = (struct virtio_input_event*)events;

    for (uint16_t i = 0; i < VIRTIO_INPUT_BUFFERS; i++) {
        device->descriptors[i].address =
            (uint64_t)(uintptr_t)&device->events[i];
        device->descriptors[i].length = sizeof(struct virtio_input_event);
        device->descriptors[i].flags = VIRTQ_DESC_F_WRITE;
        device->available->ring[i] = i;
    }
    device->available->index = VIRTIO_INPUT_BUFFERS;
    __sync_synchronize();

    common_write64(device, COMMON_QUEUE_DESC,
                   (uint64_t)(uintptr_t)device->descriptors);
    common_write64(device, COMMON_QUEUE_DRIVER,
                   (uint64_t)(uintptr_t)device->available);
    common_write64(device, COMMON_QUEUE_DEVICE,
                   (uint64_t)(uintptr_t)device->used);
    common_write32(device, COMMON_QUEUE_ENABLE, 1);
    uint16_t queue_notify_offset =
        (uint16_t)common_read32(device, COMMON_QUEUE_NOTIFY_OFF);
    device->notify_offset = queue_notify_offset;

    common_write8(device, COMMON_DEVICE_STATUS,
                  STATUS_ACK | STATUS_DRIVER | STATUS_FEATURES |
                  STATUS_DRIVER_OK);
    *(volatile uint16_t*)(device->notify +
        device->notify_multiplier * device->notify_offset) = 0;

    device->present = true;
    (void)devfs_register_device("input/event0", &g_input_event_ops);
    klog_info("virtio", "virtio-input keyboard ready");
    return 1;
}
