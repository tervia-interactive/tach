# tach Source Makefile

ARCH ?= x86_64
CURDIR := $(shell pwd)
ROOTDIR := $(CURDIR)/..

include $(ROOTDIR)/Config.mk

# Config.mk builds LDFLAGS' -T path using $(CURDIR), which here is src/ (not
# the project root), so it points at a nonexistent src/link/*.ld. Rewrite it
# to the real link/ directory at the project root.
LDFLAGS := $(subst $(CURDIR)/link,$(ROOTDIR)/link,$(LDFLAGS))

# Set cross-compiler based on architecture
ifeq ($(ARCH),i686)
    CROSS_COMPILE :=
    ARCH_CFLAGS := -m32 -mno-mmx -mno-sse
    LINKER_SCRIPT := $(ROOTDIR)/link/i686.ld
else ifeq ($(ARCH),x86_64)
    CROSS_COMPILE :=
    ARCH_CFLAGS := -m64 -mno-red-zone -mcmodel=large -mgeneral-regs-only
    LINKER_SCRIPT := $(ROOTDIR)/link/x86_64.ld
else ifeq ($(ARCH),arm32)
    override CROSS_COMPILE := arm-linux-gnueabihf-
    ARCH_CFLAGS := -march=armv7-a -marm -mfloat-abi=softfp
    LINKER_SCRIPT := $(ROOTDIR)/link/arm32.ld
else ifeq ($(ARCH),aarch64)
    override CROSS_COMPILE := aarch64-linux-gnu-
    ARCH_CFLAGS := -mno-outline-atomics
    LINKER_SCRIPT := $(ROOTDIR)/link/aarch64.ld
else ifeq ($(ARCH),riscv32)
    override CROSS_COMPILE := riscv64-linux-gnu-
    ARCH_CFLAGS := -march=rv32imac_zicsr -mabi=ilp32 -mcmodel=medany
    LINKER_SCRIPT := $(ROOTDIR)/link/riscv32.ld
else ifeq ($(ARCH),riscv64)
    override CROSS_COMPILE := riscv64-linux-gnu-
    ARCH_CFLAGS := -march=rv64imac_zicsr -mabi=lp64 -mcmodel=medany
    LINKER_SCRIPT := $(ROOTDIR)/link/riscv64.ld
endif

CC := $(CROSS_COMPILE)gcc
LD := $(CROSS_COMPILE)ld
# The kernel is linked with ld and -nostdlib, so compiler runtime helpers
# (e.g. __aeabi_uidiv/__aeabi_uidivmod on ARM, __udivdi3 on 32-bit targets)
# must be pulled in explicitly from libgcc. Recursive '=' so CFLAGS is final.
LIBGCC_PATH = $(shell $(CC) $(CFLAGS) -print-libgcc-file-name 2>/dev/null)
LIBGCC = $(if $(wildcard $(LIBGCC_PATH)),$(LIBGCC_PATH))
# The Ubuntu cross toolchains used by CI ship only a hard-float ARM libgcc and
# a rv64 one, whose ABI tags the linker refuses to merge with the soft-float
# arm32 / rv32 kernel. Those two targets provide their own 64-bit division
# helpers (arch/arm32/aeabi.c, arch/riscv32/divdi3.c) instead.
ifneq ($(filter $(ARCH),arm32 riscv32),)
LIBGCC =
endif

INCLUDE_DIR := $(ROOTDIR)/include
SRC_DIRS := kernel sync ipc hal boot hw mm proc fs term lib userland net
SRC_DIRS += drivers/char drivers/video drivers/input drivers/net
SRC_DIRS += drivers/usb drivers/audio
ifeq ($(TACH_BLOCK_LAYER),1)
SRC_DIRS += drivers/block
endif
SRC_DIRS += arch/$(ARCH)

C_SOURCES := $(foreach dir,$(SRC_DIRS),$(wildcard $(dir)/*.c))
ASM_SOURCES := $(foreach dir,$(SRC_DIRS),$(wildcard $(dir)/*.S))
ifeq ($(TACH_BLOCK_LAYER),0)
# The core profile has no disks, so the on-disk filesystems are not linked.
C_SOURCES := $(filter-out fs/fat32.c fs/ext2.c,$(C_SOURCES))
endif

# Object files live under build/$(ARCH)/obj, mirroring the source tree,
# rather than next to the .c/.S sources. Building a different ARCH without
# an intervening 'make clean' would otherwise silently reuse object files
# compiled for the previous architecture and fail (or worse, produce a
# broken binary) at link time.
OBJ_DIR := $(BUILD_DIR)/obj
OBJECTS := $(addprefix $(OBJ_DIR)/,$(C_SOURCES:.c=.o) $(ASM_SOURCES:.S=.o))

CFLAGS := -ffreestanding -fno-stack-protector -fno-builtin \
          -fno-pic -fno-pie \
          -Wall -Wextra -nostdlib -nodefaultlibs \
          -I$(INCLUDE_DIR) $(ARCH_CFLAGS) -O2 -DNDEBUG

# The assignment above replaces Config.mk's CFLAGS, so feature switches from
# the profile have to be re-applied here (otherwise every kernel silently
# behaves like the core profile).
CFLAGS += -DTACH_FEATURE_BLOCK=$(TACH_BLOCK_LAYER)
ifeq ($(PROFILE),desktop)
CFLAGS += -DTACH_REQUEST_FRAMEBUFFER
endif

ifdef TACH_TEST
CFLAGS += -DTACH_TEST
endif

all: $(BUILD_DIR) $(KERNEL_BIN)

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(OBJ_DIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -c $< -o $@

$(KERNEL_BIN): $(OBJECTS)
	$(LD) $(LDFLAGS) -o $@ $(OBJECTS) $(LIBGCC)

iso: $(KERNEL_BIN)
ifeq ($(filter $(ARCH),i686 x86_64),)
	@echo "ISO creation only supported for i686 and x86_64"
else
	@command -v grub-mkrescue >/dev/null 2>&1 || { \
		echo "ERROR: grub-mkrescue not found."; \
		echo "Install it with: sudo apt install grub-pc-bin grub-common xorriso mtools"; \
		exit 1; \
	}
	@command -v xorriso >/dev/null 2>&1 || { \
		echo "ERROR: xorriso not found (grub-mkrescue needs it)."; \
		echo "Install it with: sudo apt install grub-pc-bin grub-common xorriso mtools"; \
		exit 1; \
	}
	mkdir -p $(BUILD_DIR)/iso/boot/grub
	cp $(KERNEL_BIN) $(BUILD_DIR)/iso/boot/tach.bin
	echo "set timeout=3" > $(BUILD_DIR)/iso/boot/grub/grub.cfg
	echo "set default=0" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
	echo "" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
	echo "menuentry \"tach\" {" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
ifeq ($(PROFILE),desktop)
	echo "  insmod all_video" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
	echo "  set gfxmode=1024x768x32" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
endif
	echo "  $(if $(filter $(ARCH),x86_64),multiboot2,multiboot) /boot/tach.bin" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
ifneq ($(strip $(INITRD)),)
	@test -f "$(INITRD)" || { echo "ERROR: initrd not found: $(INITRD)"; exit 1; }
	cp "$(INITRD)" $(BUILD_DIR)/iso/boot/initrd.tar
	echo "  $(if $(filter $(ARCH),x86_64),module2,module) /boot/initrd.tar" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
endif
	echo "  boot" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
	echo "}" >> $(BUILD_DIR)/iso/boot/grub/grub.cfg
	grub-mkrescue -o $(KERNEL_ISO) $(BUILD_DIR)/iso
	@test -f $(KERNEL_ISO) || { echo "ERROR: grub-mkrescue ran but $(KERNEL_ISO) was not produced."; exit 1; }
endif

clean:
	rm -rf $(BUILD_DIR)
	find . -name "*.o" -delete
	find . -name "*.bin" -delete

.PHONY: all clean iso
