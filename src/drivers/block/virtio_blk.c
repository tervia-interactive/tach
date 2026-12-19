/*
 * drivers/block/virtio_blk.c - legacy virtio-blk over PCI
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Synchronous (one request at a time) driver using the legacy virtio-PCI
 * interface (I/O BAR0, virtqueue 0). The virtqueue and the request
 * header/status live in PMM pages, which are identity-mapped in this kernel,
 * so their virtual addresses are valid DMA addresses.
 */
#include <drivers/block/virtio_blk.h>
#include <drivers/block/blk.h>
#include <hw/pci.h>
#include <hal/io.h>
#include <kernel/errno.h>
#include <kernel/klog.h>
#include <kernel/string.h>
#include <mm/pmm.h>

#define VIRTIO_VENDOR 0x1AF4
#define VIRTIO_BLK_LEGACY 0x1001
#define VIRTIO_BLK_MODERN 0x1042

#define VIRTIO_PCI_DEVICE_FEATURES 0x00
#define VIRTIO_PCI_GUEST_FEATURES  0x04
#define VIRTIO_PCI_QUEUE_ADDRESS  0x08
#define VIRTIO_PCI_QUEUE_SIZE     0x0C
#define VIRTIO_PCI_QUEUE_SELECT   0x0E
#define VIRTIO_PCI_QUEUE_NOTIFY   0x10
#define VIRTIO_PCI_STATUS        0x12
#define VIRTIO_PCI_CONFIG        0x14

#define VIRTIO_STATUS_ACK       0x01
#define VIRTIO_STATUS_DRIVER    0x02
#define VIRTIO_STATUS_DRIVER_OK 0x04

#define VIRTIO_BLK_T_IN      0
#define VIRTIO_BLK_T_OUT     1
#define VIRTIO_BLK_T_FLUSH   4
#define VIRTIO_BLK_F_FLUSH   9

#define VIRTQ_DESC_F_NEXT  0x1
#define VIRTQ_DESC_F_WRITE 0x2

#define VIRTIO_MAX_QUEUE 1024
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

struct virtio_blk_request {
    uint32_t type;
    uint32_t reserved;
    uint64_t sector;
} __attribute__((packed));

struct virtio_blk_device {
    uint16_t io_base;
    uint16_t queue_size;
    struct virtq_desc* descriptors;
    struct virtq_avail* available;
    volatile struct virtq_used* used;
    volatile uint16_t* used_index;
    struct virtio_blk_request* request;
    volatile uint8_t* status;
    uint64_t capacity;
    bool has_flush;
    struct blkdev blk;
};

static struct virtio_blk_device g_devices[4];
static size_t g_device_count;

static uintptr_t align_up(uintptr_t value, uintptr_t alignment) {
    return (value + alignment - 1) & ~(alignment - 1);
}

static int virtio_blk_request(struct virtio_blk_device* device, uint32_t type,
                              uint64_t sector, uint32_t count, void* buffer) {
    uint16_t size = device->queue_size;
    if (!size || size < 3) return -ENODEV;
    device->request->type = type;
    device->request->reserved = 0;
    device->request->sector = sector;
    *device->status = 0xFF;

    uint32_t bytes = count * BLK_SECTOR_SIZE;
    device->descriptors[0].address = (uint64_t)(uintptr_t)device->request;
    device->descriptors[0].length = sizeof(*device->request);
    device->descriptors[0].flags = VIRTQ_DESC_F_NEXT;
    device->descriptors[0].next = 1;

    device->descriptors[1].address = (uint64_t)(uintptr_t)buffer;
    device->descriptors[1].length = bytes;
    device->descriptors[1].flags = (uint16_t)(VIRTQ_DESC_F_NEXT |
        (type == VIRTIO_BLK_T_IN ? VIRTQ_DESC_F_WRITE : 0));
    device->descriptors[1].next = 2;

    device->descriptors[2].address = (uint64_t)(uintptr_t)device->status;
    device->descriptors[2].length = 1;
    device->descriptors[2].flags = VIRTQ_DESC_F_WRITE;
    device->descriptors[2].next = 0;

    uint16_t slot = device->available->index % size;
    device->available->ring[slot] = 0;
    __sync_synchronize();
    device->available->index++;
    __sync_synchronize();
    hal_port_out16(device->io_base + VIRTIO_PCI_QUEUE_NOTIFY, 0);

    uint16_t last = *device->used_index;
    for (uint32_t spin = 0; spin < VIRTIO_SPINS; spin++) {
        __sync_synchronize();
        if (*device->used_index != last) {
            return *device->status == 0 ? 0 : -EIO;
        }
    }
    return -ETIMEOUT;
}

static int virtio_blk_read(struct blkdev* blk, uint64_t lba, uint32_t count,
                           void* buffer) {
    struct virtio_blk_device* device = (struct virtio_blk_device*)blk->priv;
    uint8_t* output = (uint8_t*)buffer;
    while (count) {
        uint32_t chunk = count > 128 ? 128 : count;
        int result = virtio_blk_request(device, VIRTIO_BLK_T_IN, lba, chunk,
                                        output);
        if (result < 0) return result;
        lba += chunk;
        count -= chunk;
        output += chunk * BLK_SECTOR_SIZE;
    }
    return 0;
}

static int virtio_blk_write(struct blkdev* blk, uint64_t lba, uint32_t count,
                            const void* buffer) {
    struct virtio_blk_device* device = (struct virtio_blk_device*)blk->priv;
    const uint8_t* input = (const uint8_t*)buffer;
    while (count) {
        uint32_t chunk = count > 128 ? 128 : count;
        int result = virtio_blk_request(device, VIRTIO_BLK_T_OUT, lba, chunk,
                                        (void*)input);
        if (result < 0) return result;
        lba += chunk;
        count -= chunk;
        input += chunk * BLK_SECTOR_SIZE;
    }
    return 0;
}

static int virtio_blk_flush(struct blkdev* blk) {
    struct virtio_blk_device* device = (struct virtio_blk_device*)blk->priv;
    if (!device->has_flush) return 0;
    return virtio_blk_request(device, VIRTIO_BLK_T_FLUSH, 0, 0, NULL);
}

static const struct blkdev_ops g_virtio_blk_ops = {
    virtio_blk_read, virtio_blk_write, virtio_blk_flush
};

static int virtio_blk_probe(struct pci_device* pci) {
    if (!(pci->bar[0] & 1u)) return -ENODEV; /* legacy I/O BAR0 */
    uint16_t io_base = (uint16_t)(pci->bar[0] & ~3u);
    uint32_t command = pci_read_config(pci->bus, pci->slot, pci->function,
                                       PCI_COMMAND);
    pci_write_config(pci->bus, pci->slot, pci->function, PCI_COMMAND,
                     (command & 0xFFFFu) | 0x5u); /* I/O + bus master */

    struct virtio_blk_device* device = &g_devices[g_device_count];
    memset(device, 0, sizeof(*device));
    device->io_base = io_base;

    hal_port_out(io_base + VIRTIO_PCI_STATUS, 0);
    for (uint32_t spin = 0; spin < VIRTIO_SPINS; spin++)
        if (hal_port_in(io_base + VIRTIO_PCI_STATUS) == 0) break;
    hal_port_out(io_base + VIRTIO_PCI_STATUS, VIRTIO_STATUS_ACK);
    hal_port_out(io_base + VIRTIO_PCI_STATUS,
                  VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER);

    uint32_t features = hal_port_in32(io_base + VIRTIO_PCI_DEVICE_FEATURES);
    uint32_t guest_features = 0;
    if (features & (1u << VIRTIO_BLK_F_FLUSH)) {
        guest_features |= 1u << VIRTIO_BLK_F_FLUSH;
        device->has_flush = true;
    }
    hal_port_out32(io_base + VIRTIO_PCI_GUEST_FEATURES, guest_features);

    hal_port_out16(io_base + VIRTIO_PCI_QUEUE_SELECT, 0);
    uint16_t queue_size = hal_port_in16(io_base + VIRTIO_PCI_QUEUE_SIZE);
    if (!queue_size || queue_size > VIRTIO_MAX_QUEUE) return -ENODEV;
    device->queue_size = queue_size;

    size_t descriptor_bytes = (size_t)queue_size * sizeof(struct virtq_desc);
    size_t available_bytes = 6 + (size_t)queue_size * 2;
    uintptr_t used_offset = align_up(descriptor_bytes + available_bytes, 4096);
    size_t used_bytes = 6 + (size_t)queue_size * sizeof(struct virtq_used_element);
    size_t queue_bytes = used_offset + used_bytes;
    size_t queue_pages = (queue_bytes + PAGE_SIZE - 1) / PAGE_SIZE;
    void* queue = pmm_alloc_pages(queue_pages);
    void* request_page = pmm_alloc_pages(1);
    if (!queue || !request_page) {
        klog_warn("virtio", "cannot allocate queue memory");
        return -ENOMEM;
    }
    memset(queue, 0, queue_pages * PAGE_SIZE);
    memset(request_page, 0, PAGE_SIZE);

    device->descriptors = (struct virtq_desc*)queue;
    device->available = (struct virtq_avail*)((uint8_t*)queue +
                                              descriptor_bytes);
    device->used = (struct virtq_used*)((uint8_t*)queue + used_offset);
    device->used_index = &device->used->index;
    device->request = (struct virtio_blk_request*)request_page;
    device->status = (volatile uint8_t*)request_page + sizeof(*device->request);

    hal_port_out32(io_base + VIRTIO_PCI_QUEUE_ADDRESS,
                   (uint32_t)((uintptr_t)queue >> 12));

    uint64_t low = hal_port_in32(io_base + VIRTIO_PCI_CONFIG);
    uint64_t high = hal_port_in32(io_base + VIRTIO_PCI_CONFIG + 4);
    device->capacity = low | (high << 32);

    hal_port_out(io_base + VIRTIO_PCI_STATUS,
                  VIRTIO_STATUS_ACK | VIRTIO_STATUS_DRIVER |
                  VIRTIO_STATUS_DRIVER_OK);

    device->blk.name[0] = 'v';
    device->blk.name[1] = 'd';
    device->blk.name[2] = (char)('a' + g_device_count);
    device->blk.name[3] = '\0';
    device->blk.sectors = device->capacity;
    device->blk.readonly = false;
    device->blk.ops = &g_virtio_blk_ops;
    device->blk.priv = device;
    if (blk_register(&device->blk) < 0) {
        klog_warn("virtio", "block layer rejected the disk");
        return -ENOMEM;
    }
    klog_info("virtio", "%s: %u MiB virtio-blk", device->blk.name,
              (unsigned)(device->capacity / 2048));
    int parts = blk_scan_partitions(&device->blk);
    if (parts > 0)
        klog_info("virtio", "%s: %d partition(s)", device->blk.name, parts);
    g_device_count++;
    return 0;
}

int virtio_blk_init(void) {
    int found = 0;
    for (int index = 0; ; index++) {
        struct pci_device* pci =
            pci_find_class(0x01, 0x00, index); /* storage, SCSI/other */
        if (!pci) break;
        if (pci->vendor_id != VIRTIO_VENDOR) continue;
        if (pci->device_id != VIRTIO_BLK_LEGACY &&
            pci->device_id != VIRTIO_BLK_MODERN) continue;
        if (g_device_count >= sizeof(g_devices) / sizeof(g_devices[0])) break;
        if (virtio_blk_probe(pci) == 0) found++;
    }
    if (!found) {
        /* Subclass can also be 0x01 (IDE) depending on the QEMU model. */
        for (int index = 0; ; index++) {
            struct pci_device* pci = pci_find_class(0x01, 0x01, index);
            if (!pci) break;
            if (pci->vendor_id != VIRTIO_VENDOR) continue;
            if (pci->device_id != VIRTIO_BLK_LEGACY &&
                pci->device_id != VIRTIO_BLK_MODERN) continue;
            if (g_device_count >= sizeof(g_devices) / sizeof(g_devices[0])) break;
            if (virtio_blk_probe(pci) == 0) found++;
        }
    }
    return found;
}
