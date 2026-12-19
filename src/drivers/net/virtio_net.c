/*
 * drivers/net/virtio_net.c - virtio-net (modern PCI)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * RX and TX virtqueues over the Virtio 1.0 modern PCI interface. The driver
 * exposes raw Ethernet frames (virtio_net_send/poll); the IPv4/TCP-IP stack
 * is a separate optional layer on top.
 */
#include <drivers/net/virtio_net.h>
#include <hw/pci.h>
#include <hal/io.h>
#include <hal/paging.h>
#include <kernel/errno.h>
#include <kernel/klog.h>
#include <kernel/string.h>
#include <mm/pmm.h>
#include <mm/vmm.h>

#define VIRTIO_VENDOR 0x1AF4
#define VIRTIO_NET_DEVICE 0x1041
/* Transitional devices keep the legacy id; the modern capabilities in BAR4
 * are still present, so the modern setup below works for both. */
#define VIRTIO_NET_TRANSITIONAL 0x1000

#define VIRTIO_CAP_COMMON 1
#define VIRTIO_CAP_NOTIFY 2
#define VIRTIO_CAP_DEVICE 4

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

#define VIRTIO_NET_F_MAC 5
#define VIRTQ_DESC_F_WRITE 0x2

#define VIRTIO_NET_HEADER_SIZE 12
#define RX_BUFFERS 16
#define RX_BUFFER_SIZE 2048
#define VIRTIO_SPINS 1000000u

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

struct virtqueue {
    uint16_t size;
    uint16_t notify_offset;
    struct virtq_desc* descriptors;
    struct virtq_avail* available;
    volatile struct virtq_used* used;
    uint16_t last_used;
};

struct virtio_net_device {
    volatile uint8_t* common;
    volatile uint8_t* notify;
    volatile uint8_t* config;
    uint32_t notify_multiplier;
    struct virtqueue rx;
    struct virtqueue tx;
    uint8_t* rx_buffers;
    uint8_t* tx_buffer;
    uint8_t mac[6];
    size_t received;
    bool present;
};

static struct virtio_net_device g_device;

static uint8_t common_read8(struct virtio_net_device* device, size_t offset) {
    return device->common[offset];
}
static void common_write8(struct virtio_net_device* device, size_t offset,
                          uint8_t value) {
    device->common[offset] = value;
}
static uint32_t common_read32(struct virtio_net_device* device,
                              size_t offset) {
    return *(volatile uint32_t*)(device->common + offset);
}
static void common_write32(struct virtio_net_device* device, size_t offset,
                           uint32_t value) {
    *(volatile uint32_t*)(device->common + offset) = value;
}
static void common_write64(struct virtio_net_device* device,
                           size_t low_offset, uint64_t value) {
    common_write32(device, low_offset, (uint32_t)value);
    common_write32(device, low_offset + 4, (uint32_t)(value >> 32));
}
static void notify_queue(struct virtio_net_device* device,
                         struct virtqueue* queue) {
    *(volatile uint16_t*)(device->notify +
        device->notify_multiplier * queue->notify_offset) = 0;
}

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

static int setup_queue(struct virtio_net_device* device, uint16_t index,
                       struct virtqueue* queue) {
    *(volatile uint16_t*)(device->common + COMMON_QUEUE_SELECT) = index;
    uint16_t size = (uint16_t)(common_read32(device, COMMON_QUEUE_SIZE) &
                              0xFFFFu);
    if (!size || size < RX_BUFFERS) return -ENODEV;
    queue->size = size;

    size_t descriptor_bytes = (size_t)size * sizeof(struct virtq_desc);
    size_t available_bytes = 6 + (size_t)size * 2;
    uintptr_t used_offset = (descriptor_bytes + available_bytes + 4095) &
                            ~(uintptr_t)4095;
    size_t used_bytes = 6 + (size_t)size * sizeof(struct virtq_used_element);
    size_t pages = (used_offset + used_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    void* memory = pmm_alloc_pages(pages);
    if (!memory) return -ENOMEM;
    memset(memory, 0, pages * PAGE_SIZE);

    queue->descriptors = (struct virtq_desc*)memory;
    queue->available = (struct virtq_avail*)((uint8_t*)memory +
                                             descriptor_bytes);
    queue->used = (struct virtq_used*)((uint8_t*)memory + used_offset);

    common_write64(device, COMMON_QUEUE_DESC,
                   (uint64_t)(uintptr_t)queue->descriptors);
    common_write64(device, COMMON_QUEUE_DRIVER,
                   (uint64_t)(uintptr_t)queue->available);
    common_write64(device, COMMON_QUEUE_DEVICE,
                   (uint64_t)(uintptr_t)queue->used);
    common_write32(device, COMMON_QUEUE_ENABLE, 1);
    queue->notify_offset =
        (uint16_t)common_read32(device, COMMON_QUEUE_NOTIFY_OFF);
    return 0;
}

static void post_rx_buffers(struct virtio_net_device* device) {
    struct virtqueue* queue = &device->rx;
    for (uint16_t i = 0; i < RX_BUFFERS; i++) {
        queue->descriptors[i].address =
            (uint64_t)(uintptr_t)(device->rx_buffers + i * RX_BUFFER_SIZE);
        queue->descriptors[i].length = RX_BUFFER_SIZE;
        queue->descriptors[i].flags = VIRTQ_DESC_F_WRITE;
        queue->available->ring[i] = i;
    }
    queue->available->index = RX_BUFFERS;
    __sync_synchronize();
    notify_queue(device, queue);
}

int virtio_net_recv(void* buffer, size_t capacity, size_t* length) {
    struct virtio_net_device* device = &g_device;
    if (!device->present) return 0;
    struct virtqueue* queue = &device->rx;
    if (queue->used->index == queue->last_used) return 0;
    uint32_t slot = queue->last_used % queue->size;
    uint32_t id = queue->used->ring[slot].id;
    uint32_t received = queue->used->ring[slot].length;
    queue->last_used++;
    size_t payload = received > VIRTIO_NET_HEADER_SIZE
        ? received - VIRTIO_NET_HEADER_SIZE : 0;
    if (id >= RX_BUFFERS) return -EIO;
    if (payload > capacity) payload = capacity;
    if (buffer && payload)
        memcpy(buffer, device->rx_buffers + id * RX_BUFFER_SIZE +
               VIRTIO_NET_HEADER_SIZE, payload);
    if (length) *length = payload;
    if (received > VIRTIO_NET_HEADER_SIZE) device->received++;
    queue->available->ring[queue->available->index % queue->size] =
        (uint16_t)id;
    __sync_synchronize();
    queue->available->index++;
    notify_queue(device, queue);
    return 1;
}

int virtio_net_poll(void) {
    int consumed = 0;
    while (virtio_net_recv(NULL, 0, NULL) == 1) consumed++;
    return consumed;
}

int virtio_net_send(const void* frame, size_t length) {
    struct virtio_net_device* device = &g_device;
    if (!device->present || !frame || !length || length > 1514)
        return -EINVAL;
    struct virtqueue* queue = &device->tx;
    memset(device->tx_buffer, 0, VIRTIO_NET_HEADER_SIZE);
    memcpy(device->tx_buffer + VIRTIO_NET_HEADER_SIZE, frame, length);
    queue->descriptors[0].address = (uint64_t)(uintptr_t)device->tx_buffer;
    queue->descriptors[0].length = (uint32_t)(VIRTIO_NET_HEADER_SIZE + length);
    queue->descriptors[0].flags = 0;
    uint16_t slot = queue->available->index % queue->size;
    queue->available->ring[slot] = 0;
    __sync_synchronize();
    queue->available->index++;
    __sync_synchronize();
    /* Read the completion index BEFORE notifying: the device may complete
     * the request as soon as it sees the doorbell. */
    uint16_t last = queue->used->index;
    notify_queue(device, queue);
    for (uint32_t spin = 0; spin < VIRTIO_SPINS; spin++) {
        __sync_synchronize();
        if (queue->used->index != last) return 0;
    }
    return -ETIMEOUT;
}

const uint8_t* virtio_net_mac(void) { return g_device.mac; }
size_t virtio_net_received(void) { return g_device.received; }

int virtio_net_init(void) {
    struct pci_device* controller = NULL;
    for (size_t i = 0; i < pci_device_count() && !controller; i++) {
        struct pci_device* candidate = pci_device_at(i);
        if (!candidate || candidate->vendor_id != VIRTIO_VENDOR) continue;
        if (candidate->device_id == VIRTIO_NET_DEVICE ||
            candidate->device_id == VIRTIO_NET_TRANSITIONAL)
            controller = candidate;
    }
    if (!controller) return 0;

    uint32_t command = pci_read_config(controller->bus, controller->slot,
                                       controller->function, PCI_COMMAND);
    pci_write_config(controller->bus, controller->slot, controller->function,
                     PCI_COMMAND, (command & 0xFFFFu) | 0x6u);

    uint8_t common_bar, notify_bar, device_bar;
    uint32_t common_offset, common_length, notify_offset, notify_length;
    uint32_t device_offset, device_length, notify_multiplier = 0;
    if (find_capability(controller, VIRTIO_CAP_COMMON, &common_bar,
                        &common_offset, &common_length, NULL) < 0)
        return -ENODEV;
    if (find_capability(controller, VIRTIO_CAP_NOTIFY, &notify_bar,
                        &notify_offset, &notify_length,
                        &notify_multiplier) < 0)
        return -ENODEV;
    bool has_device_config = find_capability(controller, VIRTIO_CAP_DEVICE,
        &device_bar, &device_offset, &device_length, NULL) == 0;

    uint64_t common_address = pci_bar_address(controller, common_bar) +
                              common_offset;
    uint64_t notify_address = pci_bar_address(controller, notify_bar) +
                              notify_offset;
    int result = map_region(common_address, common_length);
    if (result < 0) return result;
    result = map_region(notify_address, notify_length);
    if (result < 0) return result;

    struct virtio_net_device* device = &g_device;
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
    uint32_t features = common_read32(device, COMMON_DEVICE_FEATURE);
    common_write32(device, COMMON_DRIVER_FEATURE_SELECT, 0);
    common_write32(device, COMMON_DRIVER_FEATURE,
                   (features >> VIRTIO_NET_F_MAC) & 1u
                       ? (1u << VIRTIO_NET_F_MAC) : 0);
    common_write32(device, COMMON_DRIVER_FEATURE_SELECT, 1);
    common_write32(device, COMMON_DRIVER_FEATURE, 1); /* VERSION_1 */
    common_write8(device, COMMON_DEVICE_STATUS,
                  STATUS_ACK | STATUS_DRIVER | STATUS_FEATURES);
    if (!(common_read8(device, COMMON_DEVICE_STATUS) & STATUS_FEATURES))
        return -ENODEV;

    if (has_device_config &&
        (features & (1u << VIRTIO_NET_F_MAC))) {
        uint64_t config_address = pci_bar_address(controller, device_bar) +
                                  device_offset;
        result = map_region(config_address, device_length);
        if (result < 0) return result;
        device->config = (volatile uint8_t*)(uintptr_t)config_address;
        for (int i = 0; i < 6; i++) device->mac[i] = device->config[i];
    } else {
        static const uint8_t fallback[6] = {0x52, 0x54, 0x00, 0x12, 0x34, 0x56};
        memcpy(device->mac, fallback, 6);
    }

    result = setup_queue(device, 0, &device->rx);
    if (result < 0) return result;
    result = setup_queue(device, 1, &device->tx);
    if (result < 0) return result;
    device->rx_buffers = pmm_alloc_pages(
        (RX_BUFFERS * RX_BUFFER_SIZE + PAGE_SIZE - 1) / PAGE_SIZE);
    device->tx_buffer = pmm_alloc_pages(1);
    if (!device->rx_buffers || !device->tx_buffer) return -ENOMEM;
    memset(device->rx_buffers, 0,
           ((RX_BUFFERS * RX_BUFFER_SIZE + PAGE_SIZE - 1) / PAGE_SIZE) *
           PAGE_SIZE);

    common_write8(device, COMMON_DEVICE_STATUS,
                  STATUS_ACK | STATUS_DRIVER | STATUS_FEATURES |
                  STATUS_DRIVER_OK);
    device->present = true;
    post_rx_buffers(device);
    klog_info("virtio", "eth0: virtio-net %02x:%02x:%02x:%02x:%02x:%02x",
              device->mac[0], device->mac[1], device->mac[2],
              device->mac[3], device->mac[4], device->mac[5]);
    return 1;
}
