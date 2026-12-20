# tach Root Makefile

include Config.mk

HOST_CC ?= cc

# Architectures with a real, supported port.
SUPPORTED_ARCHS := i686 x86_64
# Skeleton ports: the code exists for future work, but these targets are not
# supported and may not build or boot. all-archs skips them on purpose.
SKELETON_ARCHS := arm32 aarch64 riscv32 riscv64

.PHONY: all all-archs clean test test-host userland i686 x86_64 arm32 aarch64 riscv32 riscv64 iso

all: $(ARCH)

i686 x86_64 arm32 aarch64 riscv32 riscv64:
	@echo "Building tach for $@..."
	$(MAKE) -C src ARCH=$@ CROSS_COMPILE=$(CROSS_COMPILE)

# Build only the supported architectures. The ARM and RISC-V ports are
# skeletons, so they are reported as unsupported instead of being built.
all-archs:
	@for arch in $(SKELETON_ARCHS); do \
		echo "Skipping $$arch: skeleton port (unsupported)"; \
	done
	@for arch in $(SUPPORTED_ARCHS); do \
		echo "Building tach for $$arch..."; \
		$(MAKE) -C src ARCH=$$arch CROSS_COMPILE=$(CROSS_COMPILE) || exit $$?; \
	done

iso:
	@echo "Creating bootable ISO for $(ARCH)..."
	@if [ -z "$(INITRD)" ] && { [ "$(ARCH)" = x86_64 ] || [ "$(ARCH)" = i686 ]; }; then \
		$(MAKE) userland ARCH=$(ARCH); \
	fi
	$(MAKE) -C src iso ARCH=$(ARCH) CROSS_COMPILE=$(CROSS_COMPILE) \
		INITRD="$(if $(strip $(INITRD)),$(INITRD),$(if $(filter $(ARCH),x86_64 i686),$(CURDIR)/src/build/$(ARCH)/user/initrd.tar,))"

userland:
	$(MAKE) -C user ARCH=$(ARCH) BUILD=$(CURDIR)/src/build/$(ARCH)/user \
		ROOTFS=$(CURDIR)/src/build/$(ARCH)/rootfs \
		FULL_USERLAND=$(TACH_FULL_USERLAND)

test: test-host

test-host:
	@mkdir -p src/build/host
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/userspace_test.c \
		src/fs/fat32.c src/fs/ext2.c src/drivers/block/blk.c src/drivers/block/blk_part.c src/drivers/block/ramdisk.c \
		src/mm/kheap.c src/mm/slab.c \
		src/lib/string.c src/lib/printf.c src/kernel/klog.c src/kernel/userptr.c \
		src/fs/vfs.c src/fs/devfs.c src/proc/fd.c src/proc/process.c \
		src/proc/scheduler.c src/proc/syscall.c src/ipc/kqueue.c src/ipc/port.c src/proc/signal.c src/proc/wait.c src/proc/pipe.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/time.c src/kernel/timer.c src/hal/user.c src/hal/smp.c src/hal/io.c src/hal/host_stubs.c src/ipc/sem.c \
		src/term/tty.c src/term/vterm.c src/term/shell.c \
		src/userland/runtime.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/userspace-test
	@src/build/host/userspace-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/syscall_userptr_test.c \
		src/fs/fat32.c src/fs/ext2.c src/drivers/block/blk.c src/drivers/block/blk_part.c src/drivers/block/ramdisk.c \
		src/mm/kheap.c src/mm/slab.c \
		src/lib/string.c src/kernel/userptr.c src/proc/syscall.c src/ipc/kqueue.c src/ipc/port.c src/proc/process.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/console.c \
		src/lib/printf.c src/kernel/klog.c src/fs/vfs.c src/fs/devfs.c src/proc/fd.c src/proc/pipe.c src/proc/signal.c \
		src/proc/wait.c src/proc/scheduler.c src/hal/time.c src/kernel/timer.c src/sync/mutex.c src/hal/io.c src/hal/smp.c src/hal/host_stubs.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/syscall-userptr-test
	@src/build/host/syscall-userptr-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/mm_elf_test.c src/lib/string.c src/mm/pmm.c \
		src/proc/elf_loader.c src/sync/atomic.c src/sync/spinlock.c \
		src/hal/cpu.c src/hal/irq.c -o src/build/host/mm-elf-test
	@src/build/host/mm-elf-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/vmm_fault_test.c src/lib/string.c src/kernel/userptr.c src/mm/vmm.c \
		src/mm/swap.c src/mm/kheap.c src/mm/slab.c src/drivers/block/blk.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/console.c src/hal/io.c src/hal/host_stubs.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/vmm-fault-test
	@src/build/host/vmm-fault-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/heap_test.c src/lib/string.c src/mm/kheap.c src/mm/slab.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c src/hal/host_stubs.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/heap-test
	@src/build/host/heap-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/watchdog_test.c src/kernel/timer.c src/kernel/watchdog.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c src/hal/host_stubs.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/watchdog-test
	@src/build/host/watchdog-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/tmpfs_test.c src/fs/tmpfs.c src/fs/vfs.c src/fs/devfs.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c -o src/build/host/tmpfs-test
	@src/build/host/tmpfs-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/vfs_dir_test.c src/fs/tmpfs.c src/fs/vfs.c src/fs/devfs.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c -o src/build/host/vfs-dir-test
	@src/build/host/vfs-dir-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/vfs_mount_test.c src/fs/tmpfs.c src/fs/vfs.c src/fs/devfs.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c -o src/build/host/vfs-mount-test
	@src/build/host/vfs-mount-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/blk_test.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/drivers/block/ata_pio.c \
		src/lib/string.c src/lib/printf.c src/kernel/klog.c src/mm/kheap.c src/mm/slab.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/console.c \
		src/hal/host_stubs.c src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c -o src/build/host/blk-test
	@src/build/host/blk-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/vfs_disk_test.c src/fs/tmpfs.c src/fs/vfs.c src/fs/devfs.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		src/hal/io.c src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c -o src/build/host/vfs-disk-test
	@src/build/host/vfs-disk-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fat32_test.c src/fs/fat32.c src/fs/vfs.c src/fs/devfs.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		src/hal/io.c src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c -o src/build/host/fat32-test
	@src/build/host/fat32-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fat32_write_test.c src/fs/fat32.c src/fs/vfs.c src/fs/devfs.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		src/hal/io.c src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c -o src/build/host/fat32-write-test
	@src/build/host/fat32-write-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fat32_dir_test.c src/fs/fat32.c src/fs/vfs.c src/fs/devfs.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		src/hal/io.c src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c -o src/build/host/fat32-dir-test
	@src/build/host/fat32-dir-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fat32_bug_repro.c src/fs/fat32.c src/fs/vfs.c src/fs/devfs.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		src/hal/io.c src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		src/proc/fd.c src/proc/process.c src/proc/syscall.c src/proc/scheduler.c src/ipc/kqueue.c src/ipc/port.c \
		src/proc/signal.c src/proc/wait.c src/proc/pipe.c src/term/tty.c src/term/vterm.c src/term/shell.c \
		src/sync/mutex.c src/hal/time.c src/kernel/timer.c src/hal/smp.c src/kernel/userptr.c \
		-o src/build/host/fat32-bug-repro
	@src/build/host/fat32-bug-repro
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fat32_stress_test.c src/fs/fat32.c src/fs/vfs.c src/fs/devfs.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		src/hal/io.c src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		src/proc/fd.c src/proc/process.c src/proc/syscall.c src/proc/scheduler.c src/ipc/kqueue.c src/ipc/port.c \
		src/proc/signal.c src/proc/wait.c src/proc/pipe.c src/term/tty.c src/term/vterm.c src/term/shell.c \
		src/sync/mutex.c src/hal/time.c src/kernel/timer.c src/hal/smp.c src/kernel/userptr.c \
		-o src/build/host/fat32-stress-test
	@src/build/host/fat32-stress-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/ext2_test.c src/fs/ext2.c src/fs/vfs.c src/fs/devfs.c src/drivers/block/blk.c src/drivers/block/blk_part.c \
		src/drivers/block/ramdisk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/mm/kheap.c src/mm/slab.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		src/hal/io.c src/hal/host_stubs.c src/hal/console.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c -o src/build/host/ext2-test
	@src/build/host/ext2-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HAVE_KQUEUE -Iuser/include \
		tests/host/tachcore_host_test.c -o src/build/host/tachcore-host-test
	@src/build/host/tachcore-host-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fuzz_elf_test.c src/lib/string.c src/proc/elf_loader.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c \
		-o src/build/host/fuzz-elf-test
	@src/build/host/fuzz-elf-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fuzz_ustar_test.c src/fs/initrd.c src/fs/vfs.c src/fs/devfs.c \
		src/lib/string.c src/lib/printf.c src/kernel/klog.c src/mm/kheap.c src/mm/slab.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/fuzz-ustar-test
	@src/build/host/fuzz-ustar-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/fuzz_syscall_test.c \
		src/fs/fat32.c src/fs/ext2.c src/drivers/block/blk.c src/drivers/block/blk_part.c src/drivers/block/ramdisk.c \
		src/mm/kheap.c src/mm/slab.c \
		src/lib/string.c src/kernel/userptr.c src/proc/syscall.c src/ipc/kqueue.c src/ipc/port.c src/proc/process.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/console.c \
		src/lib/printf.c src/kernel/klog.c src/fs/vfs.c src/fs/devfs.c src/proc/fd.c src/proc/pipe.c src/proc/signal.c \
		src/proc/wait.c src/proc/scheduler.c src/hal/time.c src/kernel/timer.c src/sync/mutex.c src/hal/io.c src/hal/smp.c src/hal/host_stubs.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/fuzz-syscall-test
	@src/build/host/fuzz-syscall-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/kqueue_test.c src/ipc/kqueue.c src/fs/vfs.c src/fs/devfs.c \
		src/proc/pipe.c src/proc/fd.c src/proc/process.c src/proc/scheduler.c \
		src/proc/signal.c src/proc/wait.c \
		src/kernel/timer.c src/hal/time.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/smp.c src/hal/host_stubs.c src/lib/string.c \
		src/lib/printf.c src/kernel/klog.c src/mm/kheap.c src/mm/slab.c \
		src/sync/atomic.c src/sync/spinlock.c src/sync/mutex.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c -o src/build/host/kqueue-test
	@src/build/host/kqueue-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/port_test.c src/ipc/port.c src/fs/vfs.c src/fs/devfs.c \
		src/proc/fd.c src/proc/process.c src/proc/scheduler.c \
		src/proc/signal.c src/proc/wait.c \
		src/kernel/timer.c src/hal/time.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/smp.c src/hal/host_stubs.c src/lib/string.c \
		src/lib/printf.c src/kernel/klog.c src/mm/kheap.c src/mm/slab.c \
		src/sync/atomic.c src/sync/spinlock.c src/sync/mutex.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c -o src/build/host/port-test
	@src/build/host/port-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/pci_test.c src/hw/pci.c src/lib/string.c \
		-o src/build/host/pci-test
	@src/build/host/pci-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/net_test.c src/net/net_parse.c src/lib/string.c \
		-o src/build/host/net-test
	@src/build/host/net-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/tachfs_test.c src/lib/string.c \
		-o src/build/host/tachfs-test
	@src/build/host/tachfs-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/tachfs_tools.c src/fs/tachfs.c src/lib/string.c \
		-Wno-unused-function -o src/build/host/tachfs-tools
	@src/build/host/tachfs-tools mkfs src/build/host/tachfs.img 4096
	@src/build/host/tachfs-tools fsck src/build/host/tachfs.img
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/audio_test.c src/drivers/audio/virtio_snd.c src/fs/vfs.c src/fs/devfs.c \
		src/lib/string.c src/lib/printf.c src/kernel/klog.c src/mm/kheap.c src/mm/slab.c \
		src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/host_stubs.c src/drivers/char/serial_8250.c \
		src/drivers/video/vga_text.c src/drivers/input/keyboard_ps2.c \
		-o src/build/host/audio-test
	@src/build/host/audio-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -Iuser/include \
		-include tests/host/userlibc_rename.h -c user/libc/ext.c -o src/build/host/userlibc-ext.o
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -Iuser/include -Itests/host \
		tests/host/userlibc_test.c src/build/host/userlibc-ext.o -o src/build/host/userlibc-test
	@src/build/host/userlibc-test
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/dyntest_host.c src/proc/loader_dyn.c src/fs/vfs.c src/fs/devfs.c \
		src/lib/string.c src/mm/kheap.c src/mm/slab.c src/sync/atomic.c \
		src/sync/spinlock.c src/hal/cpu.c src/hal/irq.c src/hal/io.c \
		src/hal/console.c src/hal/host_stubs.c src/kernel/klog.c src/lib/printf.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c \
		-o src/build/host/dyntest-host
	@src/build/host/dyntest-host
	$(HOST_CC) -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HOST_TEST -Iinclude \
		tests/host/vm_swap_test.c src/mm/vmm.c src/mm/swap.c src/mm/kheap.c src/mm/slab.c \
		src/drivers/block/blk.c src/lib/string.c src/lib/printf.c src/kernel/klog.c \
		src/kernel/userptr.c src/sync/atomic.c src/sync/spinlock.c src/hal/cpu.c \
		src/hal/irq.c src/hal/io.c src/hal/console.c src/hal/host_stubs.c \
		src/drivers/char/serial_8250.c src/drivers/video/vga_text.c \
		src/drivers/input/keyboard_ps2.c \
		-o src/build/host/vm-swap-test
	@src/build/host/vm-swap-test
	@echo "Host userspace, PMM, VMM/ELF/fault, heap/slab, timer wheel, watchdog, preemption, process, signal, semaphore, tmpfs, VFS directory/stat, block layer/ATA, FAT32 read/write, ext2 read-only, user libc, dynamic loader, and VM guard/COW/swap tests passed."

clean:
	rm -rf src/build/
	find src -name "*.o" -delete
	find src -name "*.bin" -delete
