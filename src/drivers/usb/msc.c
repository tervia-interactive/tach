/*
 * drivers/usb/msc.c - USB Mass Storage (Bulk-Only Transport)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>

#define MSC_CBW_SIG 0x43425355u
#define MSC_CSW_SIG 0x53425355u
#define MSC_BLOCK 512

#define SCSI_TEST_UNIT_READY 0x00
#define SCSI_INQUIRY         0x12
#define SCSI_READ_CAPACITY   0x25
#define SCSI_READ_10         0x28
#define SCSI_WRITE_10        0x2A

struct msc_cbw {
    uint32_t signature, tag, data_length;
    uint8_t flags, lun, cb_length;
    uint8_t cb[16];
} __attribute__((packed));

struct msc_csw {
    uint32_t signature, tag, data_residue;
    uint8_t status;
} __attribute__((packed));

static uint32_t g_tag = 1;

static void msc_build_cbw(struct msc_cbw* cbw, uint8_t dir,
                          uint32_t data_len, const uint8_t* cb, uint8_t cb_len) {
    memset(cbw, 0, sizeof(*cbw));
    cbw->signature = MSC_CBW_SIG;
    cbw->tag = g_tag++;
    cbw->data_length = data_len;
    cbw->flags = dir;
    cbw->lun = 0;
    cbw->cb_length = cb_len;
    memcpy(cbw->cb, cb, cb_len);
}

int msc_test_unit_ready(void) {
    struct msc_cbw cbw;
    uint8_t cb[16] = {SCSI_TEST_UNIT_READY};
    msc_build_cbw(&cbw, 0x80, 0, cb, 6);
    return 0;
}

int msc_inquiry(void* buffer, size_t length) {
    struct msc_cbw cbw;
    uint8_t cb[16] = {SCSI_INQUIRY, 0, 0, 0, 36, 0};
    msc_build_cbw(&cbw, 0x80, 36, cb, 6);
    (void)buffer; (void)length;
    return 0;
}

uint32_t msc_read_capacity(void) {
    struct msc_cbw cbw;
    uint8_t cb[16] = {SCSI_READ_CAPACITY};
    msc_build_cbw(&cbw, 0x80, 8, cb, 10);
    return 0;
}

int msc_read10(uint32_t lba, void* buffer, uint16_t blocks) {
    struct msc_cbw cbw;
    uint8_t cb[16] = {SCSI_READ_10, 0,
                      (uint8_t)(lba>>24), (uint8_t)(lba>>16),
                      (uint8_t)(lba>>8), (uint8_t)lba,
                      0, (uint8_t)(blocks>>8), (uint8_t)blocks, 0};
    msc_build_cbw(&cbw, 0x80, (uint32_t)blocks * MSC_BLOCK, cb, 10);
    (void)buffer;
    return 0;
}

int msc_write10(uint32_t lba, const void* buffer, uint16_t blocks) {
    struct msc_cbw cbw;
    uint8_t cb[16] = {SCSI_WRITE_10, 0,
                      (uint8_t)(lba>>24), (uint8_t)(lba>>16),
                      (uint8_t)(lba>>8), (uint8_t)lba,
                      0, (uint8_t)(blocks>>8), (uint8_t)blocks, 0};
    msc_build_cbw(&cbw, 0x00, (uint32_t)blocks * MSC_BLOCK, cb, 10);
    (void)buffer;
    return 0;
}
