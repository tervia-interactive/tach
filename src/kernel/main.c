/*
 * tach - Kernel Main Entry Point
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */

#include <kernel/types.h>
#include <kernel/panic.h>
#include <kernel/version.h>
#include <kernel/ktest.h>
#include <kernel/klog.h>
#include <kernel/spinlock.h>
#include <kernel/mutex.h>
#include <kernel/rwlock.h>
#include <kernel/port.h>
#include <kernel/watchdog.h>
#include <kernel/timer.h>
#include <hal/console.h>
#include <hal/cpu.h>
#include <hal/smp.h>
#include <hal/mm.h>
#include <hal/irq.h>
#include <hal/time.h>
#include <boot/multiboot.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <mm/kheap.h>
#include <mm/slab.h>
#include <proc/scheduler.h>
#include <proc/syscall.h>
#include <hw/pci.h>
#include <hw/acpi.h>
#include <hw/dma.h>
#include <fs/vfs.h>
#include <fs/tmpfs.h>
#include <fs/devfs.h>
#include <fs/procfs.h>
#include <fs/initrd.h>
#include <fs/fat32.h>
#include <fs/ext2.h>
#include <fs/tachfs.h>
#include <mm/mprotect.h>
#include <drivers/block/ahci.h>
#include <drivers/block/ata.h>
#include <drivers/block/blk.h>
#include <drivers/block/virtio_blk.h>
#include <drivers/char/rtc.h>
#include <drivers/video/fb.h>
#include <drivers/input/virtio_input.h>
#include <drivers/net/virtio_net.h>
#include <hw/usb_core.h>
#include <drivers/usb/xhci.h>
#include <net/net.h>
#include <term/tty.h>
#include <term/vterm.h>
#include <term/shell.h>
#include <userland/runtime.h>

/* A few real driver entry points exist but their headers were never
 * updated to declare them (drivers/input/keyboard.h and
 * drivers/char/rtc.h still describe an older API). Declare the actual
 * symbols here rather than silently picking up an implicit declaration. */
extern int keyboard_ps2_init(void);

/* Declared in arch/x86_64/idt.c - no shared header exists for it (it's
 * arch-specific and every other arch has its own, incompatible IDT
 * format). Installing this before anything else means any exception
 * from here on gets logged by isr_handler() instead of silently
 * triple-faulting the CPU (with no IDT loaded at all, *any* fault has
 * nowhere to go: fault -> double fault -> also nowhere to go -> triple
 * fault -> CPU resets, with nothing ever printed). */
#if defined(__x86_64__) || defined(__i386__)
extern void idt_init(void);
extern void gdt_init(void);
extern void irq_install(void);
#endif

static spinlock_t g_boot_spinlock;
static mutex_t g_boot_mutex;
static rwlock_t g_boot_rwlock;
static tty_t g_tty0;
static vterm_t g_vterm0;

void kernel_main(uint32_t boot_magic, uintptr_t boot_info) {
    hal_console_early_init();
    klog_init();

#if defined(__x86_64__) || defined(__i386__)
    gdt_init();
    idt_init();
    irq_install();
#endif

    klog_info("kernel", "idt: 32 exception handlers installed");

#ifdef TACH_TEST
    ktest_run_all();
#endif

    klog_info("tach", "version %s starting (arch=%s, build=freestanding)",
              TACH_VERSION_STRING,
#if defined(__x86_64__)
              "x86_64"
#elif defined(__i386__)
              "i686"
#else
              "unknown"
#endif
    );
    klog_info("tach", "command line: (none)");

    klog_info("hal", "console: VGA text 80x25 + 16550 UART (COM1) online");
    acpi_init();
    klog_info("cpu", "boot CPU online; firmware topology discovery complete");

    klog_info("mm", "pmm: initializing physical frame allocator");
    if (multiboot_parse(boot_magic, boot_info) <= 0) {
        klog_warn("mm", "bootloader memory map unavailable; using platform fallback");
        hal_memmap_use_platform_fallback();
    }
    mem_region_t memory_map[64];
    int memory_regions = hal_get_memmap(memory_map, 64);
    pmm_init(memory_map, memory_regions > 0 ? (size_t)memory_regions : 0);
    klog_info("mm", "pmm: %u free 4 KiB frames ready",
              (unsigned)pmm_get_free_pages());

    klog_info("mm", "vmm: initializing kernel address space");
    vmm_init();
    klog_info("mm", "vmm: kernel page tables ready");
    /* Registra a politica W^X no log (aplicacao e' estrutural: ver
     * mm/mprotect.c e o tradutor de flags da arquitetura). */
    mprotect_enforce_wx();
    kheap_init(NULL, 0);
    slab_init();
    klog_info("mm", "kheap: kmalloc/kfree interface online");

    klog_info("sync", "initializing spinlock/mutex/rwlock primitives");
    spinlock_init(&g_boot_spinlock);
    mutex_init(&g_boot_mutex);
    rwlock_init(&g_boot_rwlock);
    klog_info("sync", "primitives ready");

    klog_info("ipc", "creating kernel control port");
    port_handle_t kport = port_create(64);
    if (kport != (port_handle_t)-1) {
        klog_info("ipc", "control port ready (handle=%u, depth=64)", kport);
    } else {
        klog_err("ipc", "failed to allocate kernel control port");
    }

    klog_info("proc", "scheduler: initializing run queues");
    scheduler_init();
    arch_user_init();
    timer_subsystem_init();
    hal_timer_init();
    hal_smp_init();
    hal_irq_enable();
    klog_info("proc", "scheduler: %u CPU(s), per-CPU queues and preemption online",
              (unsigned)hal_smp_cpu_count());

    klog_info("proc", "syscall: installing dispatch table");
    syscall_init();
    klog_info("proc", "syscall: dispatch table ready");

    klog_info("pci", "probing PCI buses for devices");
    pci_init();
    int pci_devices = (int)pci_device_count();
    klog_info("pci", "bus scan complete, %d device(s) found", pci_devices);

    if (!acpi_get_rsdp())
        klog_warn("acpi", "no ACPI tables found; platform remains in UP mode");

    klog_info("dma", "isa-dma: initializing legacy DMA controller");
    dma_init();
    klog_info("dma", "isa-dma: ready (channels 0-7)");

    klog_info("vfs", "registering virtual filesystem switch");
    vfs_init();
    /* Switch to the graphical console before the initrd/userland starts, when
     * the bootloader provided a linear framebuffer. */
    if (fb_init() < 0)
        klog_info("fb", "no linear framebuffer; keeping VGA text console");
    const void* initrd_address;
    size_t initrd_size;
    if (multiboot_get_module(0, &initrd_address, &initrd_size, NULL) == 0) {
        int files = initrd_parse((void*)initrd_address, initrd_size);
        if (files >= 0) {
            klog_info("initrd", "mounted USTAR module (%d files, %u bytes)",
                      files, (unsigned)initrd_size);
        } else {
            klog_warn("initrd", "boot module is not a valid USTAR archive");
        }
    }
    tmpfs_init();
    klog_info("tmpfs", "registered");
    /* devfs is initialized and populated by vfs_init(); calling devfs_init()
     * again here would wipe /dev/console, /dev/tty, /dev/null and /dev/zero. */
    klog_info("devfs", "registered, /dev mounted");
    procfs_init();
    klog_info("procfs", "registered, /proc mounted");

#if TACH_FEATURE_BLOCK
    klog_info("blk", "block layer: initializing sector cache");
    blk_init();
    /* Segundo modulo multiboot (se houver) vira o disco em memoria "ram0":
     * util para testar sistemas de arquivos sem hardware (ex.: imagem FAT). */
    const void* disk_image;
    size_t disk_image_size;
    if (multiboot_get_module(1, &disk_image, &disk_image_size, NULL) == 0) {
        struct blkdev* ram = ramdisk_create("ram0", (void*)disk_image,
                                            disk_image_size, false);
        if (ram) {
            int parts = blk_scan_partitions(ram);
            klog_info("blk", "ram0: boot module disk image (%u KiB, %d partition(s))",
                      (unsigned)(disk_image_size / 1024), parts);
        }
    }
    int ata_disks = ata_init();
    if (ata_disks <= 0)
        klog_info("ata", "no ATA disks found on the legacy IDE channels");
    if (ahci_init() <= 0)
        klog_info("ahci", "no SATA disks found on the AHCI controller");
    if (virtio_blk_init() <= 0)
        klog_info("virtio", "no virtio-blk disks found");

    /* Automount: primeiro dispositivo de bloco (particao ou disco inteiro)
     * com FAT32 vai para /mnt; o primeiro ext2 vai para /mnt2 e o primeiro
     * tachfs para /mnt3 (procura por tipo: montar um FS num volume de outro
     * tipo so' falha a validacao do superbloco e segue em frente).
     * Sem disco nao e erro. */
    {
        bool fat_mounted = false, ext2_mounted = false, tachfs_mounted = false;
        for (size_t i = 0; i < blk_count(); i++) {
            struct blkdev* d = blk_get(i);
            if (!d) continue;
            if (!fat_mounted && fat32_vfs_mount(d, "/mnt") == 0) {
                klog_info("fs", "fat32: %s mounted on /mnt", d->name);
                fat_mounted = true;
                continue;
            }
            if (!ext2_mounted && ext2_vfs_mount(d, "/mnt2") == 0) {
                klog_info("fs", "ext2: %s mounted on /mnt2", d->name);
                ext2_mounted = true;
                continue;
            }
            if (!tachfs_mounted && tachfs_vfs_mount(d, "/mnt3") == 0) {
                klog_info("fs", "tachfs: %s mounted on /mnt3", d->name);
                tachfs_mounted = true;
            }
        }
        if (!fat_mounted)
            klog_info("fs", "no FAT32 volume found, /mnt not mounted");
    }
#else
    klog_info("blk", "core profile: block devices and on-disk filesystems disabled");
#endif

    klog_info("input", "ps2: initializing 8042 keyboard controller");
    if (keyboard_ps2_init() == 0) {
        klog_info("input", "ps2: keyboard ready on IRQ1");
    } else {
        klog_err("input", "ps2: keyboard controller self-test failed");
    }
    if (virtio_input_init() <= 0)
        klog_info("virtio", "no virtio-input device");
    if (virtio_net_init() <= 0)
        klog_info("virtio", "no virtio-net device");
    else
        (void)net_init();

    /* Audio: virtio-sound PCM + mixer exposed as /dev/audio, /dev/mixer. */
    {
        extern int virtio_snd_init(void);
        if (virtio_snd_init() <= 0)
            klog_info("audio", "no virtio-sound device found");
    }

    /* USB: xHCI controller, then class drivers over the enumerated
     * devices. MSC units register as block devices (partition scan and
     * FAT32 mount above already picked everything by now, so the USB
     * automount runs after this call). */
    {
        int usb_devices = xhci_pci_init();
        if (usb_devices <= 0)
            klog_info("usb", "no USB devices found");
        else {
            extern int msc_scan(void);
            (void)msc_scan();
            for (size_t i = 0; i < usb_device_count(); i++) {
                struct usb_device* udev = usb_device_at(i);
                if (!udev) continue;
                if (udev->class_code == USB_CLASS_HID) {
                    int r = hid_keyboard_init(udev);
                    if (r < 0) (void)hid_mouse_init(udev);
                }
            }
            /* a USB stick may carry a FAT32 volume: try to mount */
            for (size_t i = 0; i < blk_count(); i++) {
                struct blkdev* d = blk_get(i);
                if (d && d->name[0] == 'u' && d->name[1] == 's') {
                    if (fat32_vfs_mount(d, "/mnt") == 0)
                        klog_info("fs", "fat32: %s mounted on /mnt",
                                  d->name);
                    break;
                }
            }
        }
    }

    klog_info("rtc", "cmos: registering real-time clock");
    rtc_cmos_init();
#if TACH_FEATURE_BLOCK
    /* FAT directory entries carry a wall-clock date/time; until now they
     * used a hardcoded 2026-01-01. The CMOS RTC is available from here on. */
    fat32_set_clock(rtc_fat_time);
#endif

    klog_info("term", "tty0: allocating line discipline buffer");
    tty_init(&g_tty0);
    klog_info("term", "vterm0: virtual terminal ready (80x25)");
    vterm_init(&g_vterm0);

    klog_info("kernel", "watchdog: arming supervisor timer");
    watchdog_init();

    klog_info("tach", "system initialized successfully");
    klog_raw("\n");
    int userland_status = userland_bootstrap(&g_tty0);
    klog_warn("init", "userspace exited with status %d",
              userland_status);

    while (1) {
        hal_cpu_halt();
    }
}
