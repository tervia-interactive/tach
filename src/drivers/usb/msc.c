/*
 * drivers/usb/msc.c - USB Mass Storage (Bulk-Only Transport)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * SCSI commands over two bulk endpoints (OUT for CBW, IN for CSW/data,
 * direction encoded in the CBW flags). Registers a blkdev for each
 * attached MSC unit so the block layer, partition scanning and FAT32
 * all see USB sticks.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <mm/kheap.h>
#include <hw/usb_core.h>
#include <drivers/block/blk.h>

#define MSC_CBW_SIG 0x43425355u     /* "USBC" */
#define MSC_CSW_SIG 0x53425355u      /* "USBS" */
#define MSC_BLOCK   512

#define MSC_MAX_UNITS 4

#define SCSI_TEST_UNIT_READY 0x00
#define SCSI_REQUEST_SENSE   0x03
#define SCSI_INQUIRY         0x12
#define SCSI_READ_CAPACITY   0x25
#define SCSI_READ_10         0x28
#define SCSI_WRITE_10        0x2A

struct msc_cbw {
    uint32_t signature;
    uint32_t tag;
    uint32_t data_length;
    uint8_t flags;                  /* 0x80 = IN */
    uint8_t lun;
    uint8_t cb_length;
    uint8_t cb[16];
} __attribute__((packed));

struct msc_csw {
    uint32_t signature;
    uint32_t tag;
    uint32_t data_residue;
    uint8_t status;
} __attribute__((packed));

struct msc_unit {
    bool present;
    struct usb_device* dev;
    uint8_t bulk_out;               /* endpoint addresses */
    uint8_t bulk_in;
    uint16_t max_packet;
    uint32_t tag;                   /* CBW tag counter */
    uint64_t sectors;
    struct blkdev* blk;
};

static struct msc_unit g_units[MSC_MAX_UNITS];

/* ------------------------------------------------------------ CBW/CSW */

static int cbw_send(struct msc_unit* u, uint8_t dir, uint32_t data_len,
                    const uint8_t* cb, uint8_t cb_len) {
    struct msc_cbw cbw;
    memset(&cbw, 0, sizeof(cbw));
    cbw.signature = MSC_CBW_SIG;
    cbw.tag = ++u->tag;
    cbw.data_length = data_len;
    cbw.flags = dir;
    cbw.lun = 0;
    cbw.cb_length = cb_len;
    memcpy(cbw.cb, cb, cb_len);
    size_t done = 0;
    int result = usb_transfer(u->dev, u->bulk_out, &cbw, sizeof(cbw), &done);
    if (result < 0) return result;
    if (done != sizeof(cbw)) return -EIO;
    return 0;
}

static int csw_recv(struct msc_unit* u) {
    struct msc_csw csw;
    memset(&csw, 0, sizeof(csw));
    size_t done = 0;
    int result = usb_transfer(u->dev, u->bulk_in, &csw, sizeof(csw), &done);
    if (result < 0) return result;
    if (done != sizeof(csw) || csw.signature != MSC_CSW_SIG)
        return -EIO;
    if (csw.tag != u->tag) return -EIO;
    /* 0 = good, 1 = reset needed, 2 = phase error */
    if (csw.status == 0) return 0;
    return csw.status == 1 ? -EAGAIN : -EIO;
}

/* One BOT transaction: CBW -> optional data -> CSW. */
static int bot_command(struct msc_unit* u, uint8_t dir, void* data,
                       uint32_t data_len, const uint8_t* cb, uint8_t cb_len) {
    int result = cbw_send(u, dir, data_len, cb, cb_len);
    if (result < 0) return result;
    if (data_len) {
        size_t done = 0;
        result = usb_transfer(u->dev, dir & 0x80u ? u->bulk_in : u->bulk_out,
                               data, data_len, &done);
        if (result < 0) return result;
        if (done != data_len) return -EIO;
    }
    return csw_recv(u);
}

/* ------------------------------------------------------------ SCSI ops */

int msc_test_unit_ready(struct msc_unit* u) {
    uint8_t cb[16];
    memset(cb, 0, sizeof(cb));
    return bot_command(u, 0, NULL, 0, cb, 6);
}

int msc_inquiry(struct msc_unit* u, void* buffer, size_t length) {
    uint8_t cb[16];
    memset(cb, 0, sizeof(cb));
    cb[0] = SCSI_INQUIRY;
    cb[4] = 36;                                  /* allocation length */
    return bot_command(u, 0x80, buffer, (uint32_t)length, cb, 6);
}

int msc_read_capacity(struct msc_unit* u, uint64_t* sectors) {
    uint8_t cb[16];
    uint8_t reply[8];
    memset(cb, 0, sizeof(cb));
    cb[0] = SCSI_READ_CAPACITY;
    int result = bot_command(u, 0x80, reply, 8, cb, 10);
    if (result < 0) return result;
    uint32_t last_lba = ((uint32_t)reply[0] << 24) | ((uint32_t)reply[1] << 16) |
                        ((uint32_t)reply[2] << 8) | reply[3];
    *sectors = (uint64_t)last_lba + 1u;
    return 0;
}

int msc_read10(struct msc_unit* u, uint32_t lba, void* buffer,
               uint16_t blocks) {
    uint8_t cb[16];
    memset(cb, 0, sizeof(cb));
    cb[0] = SCSI_READ_10;
    cb[2] = (uint8_t)(lba >> 24);
    cb[3] = (uint8_t)(lba >> 16);
    cb[4] = (uint8_t)(lba >> 8);
    cb[5] = (uint8_t)lba;
    cb[7] = (uint8_t)(blocks >> 8);
    cb[8] = (uint8_t)blocks;
    return bot_command(u, 0x80, buffer, (uint32_t)blocks * MSC_BLOCK, cb, 10);
}

int msc_write10(struct msc_unit* u, uint32_t lba, const void* buffer,
                uint16_t blocks) {
    uint8_t cb[16];
    memset(cb, 0, sizeof(cb));
    cb[0] = SCSI_WRITE_10;
    cb[2] = (uint8_t)(lba >> 24);
    cb[3] = (uint8_t)(lba >> 16);
    cb[4] = (uint8_t)(lba >> 8);
    cb[5] = (uint8_t)lba;
    cb[7] = (uint8_t)(blocks >> 8);
    cb[8] = (uint8_t)blocks;
    return bot_command(u, 0x00, (void*)buffer, (uint32_t)blocks * MSC_BLOCK,
                       cb, 10);
}

/* --------------------------------------------------------- block glue */

static struct msc_unit* unit_of(struct blkdev* dev) {
    for (int i = 0; i < MSC_MAX_UNITS; i++)
        if (g_units[i].present && g_units[i].blk == dev)
            return &g_units[i];
    return NULL;
}

static int msc_blk_read(struct blkdev* dev, uint64_t lba, uint32_t count,
                       void* buf) {
    struct msc_unit* u = unit_of(dev);
    if (!u) return -ENODEV;
    uint8_t* out = buf;
    uint32_t done = 0;
    while (done < count) {                        /* 16 blocks per command */
        uint32_t chunk = count - done > 16 ? 16 : count - done;
        int result = msc_read10(u, (uint32_t)(lba + done), out + done * 512u,
                               (uint16_t)chunk);
        if (result < 0) return result;
        done += chunk;
    }
    return 0;
}

static int msc_blk_write(struct blkdev* dev, uint64_t lba, uint32_t count,
                         const void* buf) {
    struct msc_unit* u = unit_of(dev);
    if (!u) return -ENODEV;
    const uint8_t* in = buf;
    uint32_t done = 0;
    while (done < count) {
        uint32_t chunk = count - done > 16 ? 16 : count - done;
        int result = msc_write10(u, (uint32_t)(lba + done),
                                in + done * 512u, (uint16_t)chunk);
        if (result < 0) return result;
        done += chunk;
    }
    return 0;
}

static const struct blkdev_ops g_msc_ops = { msc_blk_read, msc_blk_write, NULL };

/* ------------------------------------------------------------ attach */

int msc_init(struct usb_device* dev) {
    if (!dev) return -EINVAL;
    struct msc_unit* u = NULL;
    for (int i = 0; i < MSC_MAX_UNITS && !u; i++)
        if (!g_units[i].present) u = &g_units[i];
    if (!u) return -ENOSPC;

    /* find the two bulk endpoints: one OUT and one IN */
    uint8_t out_ep = 0, in_ep = 0;
    uint16_t maxpkt = 0;
    for (uint8_t i = 0; i < dev->endpoint_count; i++) {
        const struct usb_endpoint_descriptor* e = &dev->endpoints[i];
        if ((e->attributes & 3u) != USB_ENDPOINT_TYPE_BULK) continue;
        if (e->endpoint_address & 0x80u) {
            if (!in_ep) { in_ep = e->endpoint_address; maxpkt = e->max_packet_size; }
        } else if (!out_ep) {
            out_ep = e->endpoint_address;
        }
    }
    if (!out_ep || !in_ep) {
        klog_warn("msc", "%04x:%04x has no bulk pair", dev->vendor_id,
                  dev->product_id);
        return -ENODEV;
    }

    memset(u, 0, sizeof(*u));
    u->present = true;
    u->dev = dev;
    u->bulk_out = out_ep;
    u->bulk_in = in_ep;
    u->max_packet = maxpkt;

    int result = msc_test_unit_ready(u);
    if (result < 0) {
        klog_warn("msc", "unit not ready: %d", result);
        u->present = false;
        return result;
    }
    uint8_t inquiry[36];
    result = msc_inquiry(u, inquiry, sizeof(inquiry));
    if (result < 0) {
        u->present = false;
        return result;
    }
    result = msc_read_capacity(u, &u->sectors);
    if (result < 0) {
        u->present = false;
        return result;
    }

    char name[8];
    int idx = 0;
    for (int i = 0; i < MSC_MAX_UNITS; i++)
        if (&g_units[i] == u) idx = i;
    name[0] = 'u'; name[1] = 's'; name[2] = 'b';
    name[3] = '0' + (char)idx;
    name[4] = '\0';
    struct blkdev* blk = kzalloc(sizeof(*blk));
    if (!blk) { u->present = false; return -ENOMEM; }
    blk->sectors = u->sectors;
    blk->readonly = false;
    blk->ops = &g_msc_ops;
    blk->priv = u;
    if (blk_register(blk) < 0) {
        kfree(blk);
        u->present = false;
        return -EEXIST;
    }
    u->blk = blk;
    klog_info("msc", "%s: %04x:%04x, %u sectors", name, dev->vendor_id,
              dev->product_id, (unsigned)u->sectors);
    (void)name;
    return 0;
}

/* Attach all MSC (class 8) devices found by xHCI enumeration. */
int msc_scan(void) {
    int attached = 0;
    for (size_t i = 0; i < usb_device_count(); i++) {
        struct usb_device* dev = usb_device_at(i);
        if (!dev || dev->class_code != USB_CLASS_MASS_STORAGE) continue;
        if (msc_init(dev) == 0) attached++;
    }
    klog_info("msc", "%u mass-storage unit(s)", attached);
    return attached;
}
