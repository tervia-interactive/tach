<p align="center">
  <img src="branding/tach.png" alt="tach" width="480">
</p>

---

A free, practical and universal operating system written in C, for many architectures and many kinds of devices. Current version: **0.0.12** (0.0.13 in progress, see versions/0.0.13.md).

## Overview

**tach** is an operating system that lets *you* decide what it becomes. It is built around:
- **Freedom**: you choose the shape of the system. Nothing is forced on you
- **Practicality**: it should be useful out of the box, with real tools and a real shell
- **Stability**: solid foundations and proper error handling, whatever you enable
- **Universality**: the same code base targets x86, x86_64, ARM, ARM64 and RISC-V 32/64, from PCs to unusual devices
- **Modularity**: every large piece is optional. Headless and tiny, a text-mode PC, or a full graphical desktop with a compositor are all valid configurations of the same system

tach is no longer aiming to be "minimal". The core stays small and well tested, but the system is meant to grow big, as optional layers you pick at build time. See [ROADMAP.md](ROADMAP.md).

## Supported Architectures

| Architecture | Status | Boot Method |
|-------------|--------|-------------|
| i686 (32-bit x86) | ✅ Supported | Multiboot (GRUB) + ISO |
| x86_64 (64-bit x86) | ✅ Supported | Multiboot (GRUB) + ISO |
| arm32 (32-bit ARM) | 🧩 Skeleton (unsupported) | Device Tree |
| aarch64 (64-bit ARM) | 🧩 Skeleton (unsupported) | Device Tree |
| riscv32 (32-bit RISC-V) | 🧩 Skeleton (unsupported) | SBI |
| riscv64 (64-bit RISC-V) | 🧩 Skeleton (unsupported) | SBI |

The project currently focuses on x86 (i686 and x86_64). The ARM and RISC-V
ports are skeletons kept for future work: they are **not supported**, may not
build or boot, and issues about them are out of scope for now. `make all-archs`
builds only the supported architectures.

## Building

### Prerequisites

```bash
# Ubuntu/Debian
sudo apt-get install -y \
    nasm \
    xorriso \
    grub-pc-bin \
    mtools \
    qemu-system-x86 \
    gcc make

# Cross-compilers (see OSDev wiki for installation)
# i686-elf-gcc, x86_64-elf-gcc, etc.
```

### Build Commands

```bash
# Build for default architecture (x86_64)
make

# Build for specific architecture (only i686 and x86_64 are supported)
make ARCH=i686
make ARCH=x86_64

# Skeleton ports (unsupported, may not build or boot)
make ARCH=arm32
make ARCH=aarch64
make ARCH=riscv32
make ARCH=riscv64

# Build every supported architecture (skeleton ports are skipped)
make all-archs

# Clean build
make clean

# Run tests
make test

# Build crt0, libc, /sbin/init, /bin/sh and their USTAR initrd
make userland ARCH=x86_64

# Build an x86 ISO. The userspace initrd is generated and attached by default.
make iso ARCH=x86_64

# A custom USTAR image may still override the default payload.
make iso ARCH=x86_64 INITRD="$PWD/custom-initrd.tar"

# Format code
make format
```

## Running with QEMU

```bash
# x86/x86_64 (using ISO)
qemu-system-i386 -cdrom src/build/i686/tach.iso
qemu-system-x86_64 -cdrom src/build/x86_64/tach.iso

# Or using kernel directly
qemu-system-i386 -kernel src/build/i686/tach.bin
qemu-system-x86_64 -kernel src/build/x86_64/tach.bin

# ARM and RISC-V below are skeleton ports (unsupported, may not boot)
# ARM
qemu-system-arm -M virt -cpu cortex-a9 -kernel src/build/arm32/tach.bin -nographic

# ARM64
qemu-system-aarch64 -M virt -cpu cortex-a57 -kernel src/build/aarch64/tach.bin -nographic

# RISC-V 32
qemu-system-riscv32 -M virt -kernel src/build/riscv32/tach.bin -nographic

# RISC-V 64
qemu-system-riscv64 -M virt -kernel src/build/riscv64/tach.bin -nographic
```

## Using Scripts

```bash
# One-shot build
./scripts/build.sh x86_64

# Run in QEMU
./scripts/run-qemu.sh x86_64

# Format code
./scripts/format.sh

# Run tests
./scripts/run-tests.sh x86_64
```

## Project Structure

```
tach/
├── Config.mk              # Global build configuration
├── Makefile               # Root Makefile
├── rules.mk               # Generic build rules
├── README.md              # This file
├── LICENSE                # Apache License 2.0
├── NOTICE                 # Third-party notices
│
├── scripts/               # Build and utility scripts
│   ├── build.sh           # One-shot build script
│   ├── run-qemu.sh        # QEMU runner
│   ├── format.sh          # Code formatter
│   └── run-tests.sh       # Test runner
│
├── link/                  # Linker scripts per architecture
│   ├── i686.ld
│   ├── x86_64.ld
│   ├── arm32.ld
│   ├── aarch64.ld
│   ├── riscv32.ld
│   └── riscv64.ld
│
├── include/               # Public kernel headers
│   ├── kernel/            # Core kernel interfaces
│   ├── hal/               # Hardware Abstraction Layer
│   ├── boot/              # Bootloader structures
│   ├── hw/                # Hardware discovery
│   ├── mm/                # Memory management
│   ├── proc/              # Process management
│   ├── fs/                # Filesystem
│   ├── drivers/           # Device drivers
│   └── term/              # Terminal subsystem
│
├── src/                   # Kernel source code
│   ├── kernel/            # Core kernel logic
│   ├── arch/              # Architecture-specific code
│   │   ├── i686/
│   │   ├── x86_64/
│   │   ├── arm32/
│   │   ├── aarch64/
│   │   ├── riscv32/
│   │   └── riscv64/
│   └── ...                # Other subsystems
│
├── tests/                 # Test suites
│   ├── kernel/            # Kernel-level tests
│   └── userland/          # Userland tests
│
├── user/                  # Freestanding ring-3 programs
│   ├── crt/               # Architecture-specific _start
│   ├── libc/              # Minimal syscall libc and brk allocator
│   ├── init.c             # PID 1 supervisor
│   └── sh.c               # Userspace shell
│
└── .github/workflows/     # GitHub Actions CI/CD
    └── build.yml          # Automated builds
```

## Features

### Kernel Core
- Modular initialization with ordered initcalls
- Kernel panic with register dump
- Assertion macros (KASSERT)
- Atomic operations for SMP safety
- Spinlocks, mutexes, RW locks
- Reference counting
- Per-CPU data support
- Timer wheel for delayed work (100 Hz, driven from the boot CPU tick)
- Supervised-process watchdog: missed deadline sends `SIGKILL`, with a bounded
  auto-restart budget the supervisor consumes via `watchdog_rebind()`

### Memory Management
- Bitmap physical frame allocator populated from Multiboot memory maps
- Reference-counted physical frames and copy-on-write `fork`
- Per-process VMM contexts backed by x86, ARM, AArch64, and RISC-V page tables
- Page allocation, fixed mappings, unmapping, address-space switching, and cleanup
- PMM-backed `kmalloc`, `kzalloc`, `krealloc`, and `kfree`
- Fixed-size slab caches layered over the kernel heap
- W^X enforcement

### Filesystems
- USTAR initrd (read-only), tmpfs at `/tmp`, devfs at `/dev`, procfs at `/proc`
- FAT32 read/write and ext2 (rev 0/1) read-only, mounted with `mount`/`umount`

### IPC & Synchronization
- Message ports (XPC-style) with blocking receive and a global name registry
- Counting semaphores with an unbounded FIFO waiter list
- kqueue event notification (read/write filters, timers, signals)
- POSIX-style signal actions, pending delivery, fatal defaults, and `SIGCHLD`

### Userspace Foundation
- Static process table with PID/PPID, lifecycle state, credentials, and accounting
- 100 Hz preemptive round-robin scheduling driven by PIT, ARM generic timer,
  and RISC-V timer interrupts
- Per-process file descriptor tables with inherited console standard streams
- Syscalls for I/O plus `fork`, `execve`, `waitpid`, `kill`, `sigaction`,
  `brk`, `mmap`, and `munmap`
- Anonymous pipes (`pipe`), `dup`/`dup2`, `lseek` on regular files, `getppid`
  and `getuid`; pipe ends are counted per descriptor, so EOF and `EPIPE`
  work across `fork` and process exit
- Real directories: `/`, `/bin`, `/sbin`, `/dev`, `/proc`, `/proc/self` and any
  initrd path prefix exist as directories, listed with `getdents`; `stat` /
  `fstat` report type, mode and size (fixed 32-byte ABI layout)
- Per-process working directory (`chdir`, `getcwd`), inherited across `fork`
  and `execve`; relative paths, `.` and `..` are resolved in the kernel for
  `open`, `unlink`, `execve`, `stat` and `chdir`
- Read-only shared fork mappings with first-write page-fault separation
- Freestanding `_start`/crt0 and a minimal libc with syscall wrappers,
  string routines, and a `brk`-backed allocator
- External `/sbin/init` as PID 1, using `fork`, `execve`, and `waitpid` to
  supervise the ring-3 `/bin/sh`
- Embedded init/shell retained only as a no-initrd fallback
- Writable RAM filesystem at `/tmp` (`open` with `O_CREAT`/`O_TRUNC`/`O_APPEND`, `unlink`, up to 32 files of 1 MiB; reading `/tmp` lists its files)
- `/dev/console` and `/dev/tty` through the VFS character-device interface
- Interactive EN-US shell with quoting, command status, history, and line editing
- `ps` reads `/proc/ps`; `forktest` exercises `fork` + `execve` + `waitpid`
- TachCore framework: refcounted `TCString`/`TCArray`/`TCDictionary` and a
  `TCRunLoop` with fd sources and timers over the kernel kqueue
- `bootstrapd` name server and `tachd` launchd-like daemon: services register on
  ports and are started on demand when an activation message arrives
- Shell builtins `kill`, `touch`, `rm` and stdout redirection (`>`, `>>`) into `/tmp`
- Serial and PS/2 keyboard input with mirrored serial/VGA output
- ELF32/ELF64 executable validation and `PT_LOAD` segment mapping
- USTAR initrd import and external ELF execution from the shell (`/bin` searched)
- x86 and x86_64 ring-3 entry through per-process TSS kernel stacks,
  DPL3 `int 0x80`, and `iret`/`iretq`
- Demand-grown user stacks and heap pages; invalid user faults become `SIGSEGV`
- FIFO semaphores that block and wake processes through the scheduler

### Userland utilities (`user/bin`)

External ring-3 programs shipped in the initrd under `/bin` (the shell runs them when no builtin matches):

- text: `head`, `tail`, `wc`, `nl`, `rev`, `tac`, `sort` (`-rnfu`), `uniq` (`-cdui`), `cut` (`-f -d -c -s`), `tr` (`-d -s`, ranges and `[:class:]`), `hexdump`, `comm` (`-123`), `paste` (`-d`)
- search: `grep` (regex subset `^ $ . * + ? [..] \c`, plus `-i -v -c -n -l -q -F -H -h -e`), `find` (`-name -type -maxdepth`)
- files: `cp`, `mv`, `rm` (`-rf`), `touch`, `ls` (`-la1`, sorted), `tee`, `stat`, `du`, `cat`, `echo`, `cmp` (`-s`)
- misc: `seq`, `basename`, `dirname`, `free` (from `/proc/meminfo`), `xargs`

The shell supports pipelines (`a | b | c`, up to 4 stages) and `<`, `>`, `>>` redirection, e.g. `cat /proc/ps | grep init | wc -l`.

They are built on `user/libc/ext.c` / `user/include/tachc.h`: `printf`/`snprintf` family (no libgcc needed for 64-bit values), `ctype`, `strtol`/`strtoul`, heapsort `qsort`, `getopt`, buffered line reader/writer and the regex matcher; `make test` runs `tests/host/userlibc_test.c` against it. Notes: `cp`/`mv` handle regular files only (no `mkdir`/`rename` syscall yet) and `mv` is copy + unlink; `xargs` cannot run shell builtins.

On x86 targets, `make iso` builds and attaches the real userspace payload by
default. Its ELF processes execute in ring 3 and enter the kernel with `int 0x80`.
ARM/AArch64 and RISC-V have timer-driven SMP scheduling and isolated page tables,
but their EL0/U-mode syscall entry is still future architecture work.

### Hardware Support
- VGA text mode console
- Serial port (UART) debugging
- PS/2 keyboard
- ATA/AHCI storage
- USB (planned)
- ACPI (x86) / Device Tree (ARM/RISC-V)
- SMP startup through x86 INIT/SIPI, ARM PSCI CPU_ON, and RISC-V SBI HSM
- Per-CPU scheduler queues, current-process state, TSS state, and timer setup

## CI/CD

GitHub Actions automatically:
- Builds the supported architectures (i686 and x86_64) on every push
- Boots both in QEMU and checks boot, the userspace shell, pipelines and
  `fork`/`exec` (`forktest`)
- Runs the host test suite, including fuzzing of syscall arguments and the
  ELF/USTAR parsers
- Creates bootable ISOs for x86/x86_64
- Uploads artifacts for download
- Creates releases on version tags

## Development Status

This is an **active development** project. Many features are stubs or placeholders.
See individual component headers for implementation status.

## License

Copyright 2026 Tervia Interactive™

Licensed under the Apache License, Version 2.0.
See [LICENSE](LICENSE) for details.

## Contributing

1. Fork the repository
2. Create a feature branch
3. Make your changes
4. Run `make format` to format code
5. Submit a pull request
 
## Resources

- [OSDev Wiki](https://wiki.osdev.org/)
- [Intel SDM](https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html)
- [ARM Documentation](https://developer.arm.com/documentation)
- [RISC-V Specs](https://riscv.org/specifications/)
