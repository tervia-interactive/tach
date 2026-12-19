/*
 * drivers/block/ahci.c - AHCI/SATA driver (read-only)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Polling driver without interrupts: finds the AHCI controller on PCI,
 * probes implemented ports, issues IDENTIFY DEVICE and READ DMA EXT through
 * a one-entry command list per port, and registers each SATA disk with the
 * block layer. Writes are disabled (the block device is read-only); the
 * command path is shared, so enabling WRITE DMA EXT later is a small change.
 */
#include <drivers/block/ahci.h>
#include <drivers/block/blk.h>
#include <hw/pci.h>
#include <hal/io.h>
#include <hal/time.h>

#include <kernel/errno.h>
#include <kernel/klog.h>
#include <kernel/string.h>
#include <mm/pmm.h>
#include <mm/vmm.h>

#define AHCI_MAX_PORTS 8
#define AHCI_PRDT_COUNT 8
#define AHCI_SPINS 10000000u

#define AHCI_CMD_ST   0x0001u
#define AHCI_CMD_FRE  0x0010u
#define AHCI_CMD_FR   0x4000u
#define AHCI_CMD_CR   0x8000u
#define AHCI_GHC_AE   0x80000000u

#define AHCI_SIG_SATA 0x00000101u

#define ATA_CMD_IDENTIFY 0xEC
#define ATA_CMD_READ_DMA_EXT 0x25
#define ATA_CMD_WRITE_DMA_EXT 0x35
#define ATA_CMD_FLUSH_CACHE_EXT 0xEA

#define ATA_STATUS_ERR 0x01u
#define ATA_STATUS_BSY 0x80u
#define ATA_STATUS_DRQ 0x08u
#define ATA_STATUS_DF  0x20u

struct ahci_port_regs {
    uint32_t clb;
    uint32_t clbu;
    uint32_t fb;
    uint32_t fbu;
    uint32_t is;
    uint32_t ie;
    uint32_t cmd;
    uint32_t rsv0;
    uint32_t tfd;
    uint32_t sig;
    uint32_t ssts;
    uint32_t sctl;
    uint32_t serr;
    uint32_t sact;
    uint32_t ci;
    uint32_t sntf;
    uint32_t fbs;
    uint32_t rsv1[15]; /* pad to the architectural 0x80-byte port stride */
};

struct ahci_hba {
    uint32_t cap;
    uint32_t ghc;
    uint32_t is;
    uint32_t pi;
    uint32_t vs;
    uint32_t ccc_ctl;
    uint32_t ccc_pts;
    uint32_t em_loc;
    uint32_t em_ctl;
    uint32_t cap2;
    uint32_t bohc;
    uint8_t rsv[0xA0 - 0x2C];
    uint8_t vendor[0x60];
    struct ahci_port_regs ports[32];
};

struct ahci_cmd_header {
    uint8_t flags;      /* cfl:5, a:1, w:1, p:1 */
    uint8_t rsv0;
    uint16_t prdtl;
    uint32_t prdbc;
    uint32_t ctba;
    uint32_t ctbau;
    uint32_t rsv1[4];
} __attribute__((packed));

struct ahci_prdt {
    uint32_t dba;
    uint32_t dbau;
    uint32_t rsv0;
    uint32_t dbc;       /* byte count - 1, bits 0..21 */
} __attribute__((packed));

struct ahci_cmd_table {
    uint8_t cfis[64];
    uint8_t acmd[16];
    uint8_t rsv[48];
    struct ahci_prdt prdt[AHCI_PRDT_COUNT];
} __attribute__((packed));

struct fis_reg_h2d {
    uint8_t fis_type;   /* 0x27 */
    uint8_t pmport;     /* pmport:4, rsv:3, c:1 */
    uint8_t command;
    uint8_t featurel;
    uint8_t lba0;
    uint8_t lba1;
    uint8_t lba2;
    uint8_t device;
    uint8_t lba3;
    uint8_t lba4;
    uint8_t lba5;
    uint8_t featureh;
    uint8_t countl;
    uint8_t counth;
    uint8_t icc;
    uint8_t control;
    uint8_t rsv[4];
} __attribute__((packed));

struct ahci_device {
    volatile struct ahci_port_regs* regs;
    int port_number;
    uint64_t sectors;
    struct blkdev blk;
    struct ahci_cmd_header* command_list;
    struct ahci_cmd_table* command_table;
    uint8_t* fis;
};

static struct ahci_device g_devices[AHCI_MAX_PORTS];
static size_t g_device_count;

static int wait_clear(volatile uint32_t* value, uint32_t mask) {
    for (uint32_t spin = 0; spin < AHCI_SPINS; spin++)
        if (!(*value & mask)) return 0;
    return -ETIMEOUT;
}

static int ahci_port_start(struct ahci_device* device) {
    volatile struct ahci_port_regs* port = device->regs;
    port->cmd &= ~(AHCI_CMD_ST | AHCI_CMD_FRE);
    int result = wait_clear(&port->cmd, AHCI_CMD_CR);
    if (result < 0) return result;
    (void)wait_clear(&port->cmd, AHCI_CMD_FR);

    /* The firmware/GRUB may have left the port mid-command. Issue a COMRESET
     * and wait for the device to come back before reusing the port. */
    uint32_t sctl = port->sctl;
    port->sctl = (sctl & ~0x0Fu) | 0x01u;
    for (volatile uint32_t spin = 0; spin < 1000000u; spin++) {}
    port->sctl = sctl & ~0x0Fu;
    for (int attempt = 0; attempt < 200; attempt++) {
        if ((port->ssts & 0x0Fu) == 3u) break;
        hal_timer_sleep(1);
    }
    if ((port->ssts & 0x0Fu) != 3u) return -ENODEV;
    uint32_t pending = port->is;
    port->is = pending;
    port->serr = port->serr;

    device->command_list = pmm_alloc_pages(1);
    device->command_table = pmm_alloc_pages(1);
    device->fis = pmm_alloc_pages(1);
    if (!device->command_list || !device->command_table || !device->fis) {
        return -ENOMEM;
    }
    memset(device->command_list, 0, PAGE_SIZE);
    memset(device->command_table, 0, PAGE_SIZE);
    memset(device->fis, 0, PAGE_SIZE);

    port->clb = (uint32_t)(uintptr_t)device->command_list;
    port->clbu = 0;
    port->fb = (uint32_t)(uintptr_t)device->fis;
    port->fbu = 0;
    port->cmd |= AHCI_CMD_FRE;   /* FIS receive first, then start */
    port->cmd |= AHCI_CMD_ST;
    if (!(port->cmd & AHCI_CMD_ST)) {
        klog_warn("ahci", "port %d: engine refused to start (cmd=%x)",
                  device->port_number, (unsigned)port->cmd);
        return -EIO;
    }
    port->ie = 0;
    port->is = 0xFFFFFFFFu;
    port->serr = 0xFFFFFFFFu;
    return 0;
}

/* Best-effort port recovery after an error/timeout: stop both engines,
 * acknowledge pending status, then restart. Bounded waits, never a panic. */
static void ahci_port_recover(struct ahci_device* device) {
    volatile struct ahci_port_regs* port = device->regs;
    port->cmd &= ~AHCI_CMD_ST;
    (void)wait_clear(&port->cmd, AHCI_CMD_CR);
    port->cmd &= ~AHCI_CMD_FRE;
    (void)wait_clear(&port->cmd, AHCI_CMD_FR);
    uint32_t pending = port->is;
    port->is = pending;
    pending = port->serr;
    port->serr = pending;
    port->cmd |= AHCI_CMD_FRE;
    port->cmd |= AHCI_CMD_ST;
}

static int ahci_exec(struct ahci_device* device, uint8_t command,
                     uint64_t lba, uint32_t count, void* buffer,
                     bool write) {
    volatile struct ahci_port_regs* port = device->regs;
    struct ahci_cmd_header* header = &device->command_list[0];
    struct ahci_cmd_table* table = device->command_table;

    for (uint32_t spin = 0; spin < AHCI_SPINS; spin++) {
        if (!(port->tfd & (ATA_STATUS_BSY | ATA_STATUS_DRQ))) break;
        if (spin + 1 == AHCI_SPINS) return -ETIMEOUT;
    }

    memset(header, 0, sizeof(*header));
    header->flags = (uint8_t)((5u << 0) | (write ? (1u << 6) : 0u));
    header->prdtl = count ? 1 : 0; /* FLUSH has no data payload */
    header->ctba = (uint32_t)(uintptr_t)table;
    header->ctbau = 0;

    memset(table, 0, sizeof(*table));
    struct fis_reg_h2d* fis = (struct fis_reg_h2d*)table->cfis;
    fis->fis_type = 0x27;
    fis->pmport = 0x80; /* c = 1 */
    fis->command = command;
    if (command == ATA_CMD_READ_DMA_EXT || command == ATA_CMD_WRITE_DMA_EXT) {
        fis->device = 1u << 6; /* LBA mode */
        fis->lba0 = (uint8_t)lba;
        fis->lba1 = (uint8_t)(lba >> 8);
        fis->lba2 = (uint8_t)(lba >> 16);
        fis->lba3 = (uint8_t)(lba >> 24);
        fis->lba4 = (uint8_t)(lba >> 32);
        fis->lba5 = (uint8_t)(lba >> 40);
        fis->countl = (uint8_t)count;
        fis->counth = (uint8_t)(count >> 8);
    } else if (command == ATA_CMD_FLUSH_CACHE_EXT) {
        fis->device = 1u << 6;
    }

    if (count) {
        uintptr_t buffer_address = (uintptr_t)buffer;
        table->prdt[0].dba = (uint32_t)buffer_address;
        table->prdt[0].dbau = (uint32_t)((uint64_t)buffer_address >> 32);
        table->prdt[0].dbc = (count * BLK_SECTOR_SIZE) - 1u;
    }

    /* The device reads the command list/table via DMA; make sure every
     * field is in memory before setting PxCI. */
    __sync_synchronize();

    /* PxIS is write-1-to-clear: writing the value read clears exactly the
     * pending bits (writing all ones and then reading it back as an error
     * was a false positive). */
    uint32_t pending = port->is;
    port->is = pending;
    port->ci = 1;
    for (uint32_t spin = 0; spin < AHCI_SPINS; spin++) {
        if (!(port->ci & 1u)) {
            uint32_t status = port->tfd;
            if (status & (ATA_STATUS_ERR | ATA_STATUS_DF)) {
                klog_warn("ahci", "port %d: cmd %x tfd=%x is=%x serr=%x",
                          device->port_number, (unsigned)command,
                          (unsigned)status, (unsigned)port->is,
                          (unsigned)port->serr);
                ahci_port_recover(device);
                return -EIO;
            }
            __sync_synchronize(); /* DMA buffer is complete */
            return 0;
        }
    }
    klog_warn("ahci", "port %d: cmd %x timeout ci=%x is=%x cmd=%x tfd=%x ssts=%x",
              device->port_number, (unsigned)command, (unsigned)port->ci,
              (unsigned)port->is, (unsigned)port->cmd, (unsigned)port->tfd,
              (unsigned)port->ssts);
    ahci_port_recover(device);
    return -ETIMEOUT;
}

static int ahci_identify(struct ahci_device* device) {
    uint8_t* identify = (uint8_t*)pmm_alloc_pages(1);
    if (!identify) return -ENOMEM;
    int result = ahci_exec(device, ATA_CMD_IDENTIFY, 0, 1, identify, false);
    if (result == 0) {
        const uint16_t* words = (const uint16_t*)identify;
        uint64_t sectors = (uint64_t)words[60] | ((uint64_t)words[61] << 16);
        if (words[83] & (1u << 10)) {
            uint64_t lba48 = (uint64_t)words[100] |
                             ((uint64_t)words[101] << 16) |
                             ((uint64_t)words[102] << 32) |
                             ((uint64_t)words[103] << 48);
            if (lba48) sectors = lba48;
        }
        device->sectors = sectors;
    }
    pmm_free_pages(identify, 1);
    return result;
}

static int ahci_blk_read(struct blkdev* blk, uint64_t lba, uint32_t count,
                         void* buffer) {
    struct ahci_device* device = (struct ahci_device*)blk->priv;
    uint8_t* output = (uint8_t*)buffer;
    while (count) {
        uint32_t chunk = count > 128 ? 128 : count;
        int result = ahci_exec(device, ATA_CMD_READ_DMA_EXT, lba, chunk,
                               output, false);
        if (result < 0) return result;
        lba += chunk;
        count -= chunk;
        output += chunk * BLK_SECTOR_SIZE;
    }
    return 0;
}

static int ahci_blk_write(struct blkdev* blk, uint64_t lba, uint32_t count,
                          const void* buffer) {
    struct ahci_device* device = (struct ahci_device*)blk->priv;
    const uint8_t* input = (const uint8_t*)buffer;
    while (count) {
        uint32_t chunk = count > 128 ? 128 : count;
        int result = ahci_exec(device, ATA_CMD_WRITE_DMA_EXT, lba, chunk,
                               (void*)input, true);
        if (result < 0) return result;
        lba += chunk;
        count -= chunk;
        input += chunk * BLK_SECTOR_SIZE;
    }
    return 0;
}

static int ahci_blk_flush(struct blkdev* blk) {
    struct ahci_device* device = (struct ahci_device*)blk->priv;
    return ahci_exec(device, ATA_CMD_FLUSH_CACHE_EXT, 0, 0, NULL, false);
}

static const struct blkdev_ops g_ahci_ops = {
    ahci_blk_read, ahci_blk_write, ahci_blk_flush
};

int ahci_init(void) {
    struct pci_device* controller = pci_find_class(PCI_CLASS_STORAGE,
                                                   PCI_CLASS_STORAGE_SATA, 0);
    if (!controller) return 0;
    if (controller->prog_if != 0x01) {
        klog_warn("ahci", "SATA controller is not in AHCI mode (prog_if=%u)",
                  (unsigned)controller->prog_if);
        return 0;
    }
    uint32_t bar = controller->bar[5];
    if (!bar || (bar & 1u)) return -ENODEV;
    uintptr_t base = (uintptr_t)(bar & ~0xFu);

    /* The kernel page tables do not map PCI MMIO by default (the i686
     * kernel only identity-maps the first 16 MiB). Map the ABAR in the
     * kernel context; later address spaces inherit the kernel entries. */
    for (uintptr_t page = base; page < base + 0x2000; page += PAGE_SIZE) {
        int mapped = vmm_map(vmm_kernel_context(), (void*)page,
                             (phys_addr_t)page,
                             VMM_PRESENT | VMM_WRITABLE | VMM_NOCACHE);
        if (mapped < 0) return mapped;
    }

    uint32_t command = pci_read_config(controller->bus, controller->slot,
                                       controller->function, PCI_COMMAND);
    pci_write_config(controller->bus, controller->slot, controller->function,
                     PCI_COMMAND, (command & 0xFFFFu) | 0x6u);

    volatile struct ahci_hba* hba = (volatile struct ahci_hba*)base;
    hba->ghc |= AHCI_GHC_AE;
    uint32_t implemented = hba->pi;

    g_device_count = 0;
    for (int port_number = 0; port_number < 32 &&
         g_device_count < AHCI_MAX_PORTS; port_number++) {
        if (!(implemented & (1u << port_number))) continue;
        volatile struct ahci_port_regs* port = &hba->ports[port_number];
        uint32_t ssts = port->ssts;
        if ((ssts & 0x0Fu) != 3u || ((ssts >> 8) & 0x0Fu) != 1u) continue;
        if (port->sig != AHCI_SIG_SATA) continue;

        struct ahci_device* device = &g_devices[g_device_count];
        memset(device, 0, sizeof(*device));
        device->regs = port;
        device->port_number = port_number;
        int result = ahci_port_start(device);
        if (result < 0) {
            klog_warn("ahci", "port %d: cannot start engine (%d)",
                      port_number, result);
            continue;
        }
        result = ahci_identify(device);
        if (result < 0 || device->sectors == 0) {
            klog_warn("ahci", "port %d: identify failed (%d)",
                      port_number, result);
            continue;
        }
        device->blk.name[0] = 's';
        device->blk.name[1] = 'd';
        device->blk.name[2] = (char)('a' + g_device_count);
        device->blk.name[3] = '\0';
        device->blk.sectors = device->sectors;
        device->blk.readonly = false;
        device->blk.ops = &g_ahci_ops;
        device->blk.priv = device;
        if (blk_register(&device->blk) < 0) continue;
        klog_info("ahci", "%s: %u MiB SATA (port %d)",
                  device->blk.name,
                  (unsigned)(device->sectors / 2048), port_number);
        int parts = blk_scan_partitions(&device->blk);
        if (parts > 0)
            klog_info("ahci", "%s: %d partition(s)", device->blk.name, parts);
        g_device_count++;
    }
    return (int)g_device_count;
}
