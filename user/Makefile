ARCH ?= x86_64
BUILD ?= ../src/build/$(ARCH)/user
ROOTFS ?= ../src/build/$(ARCH)/rootfs
CC ?= gcc
LD ?= ld

# -mgeneral-regs-only: funcoes variadicas (printf) nao tocam em registradores
# SSE, entao nao dependem do kernel habilitar SSE nem do alinhamento da pilha.
ifeq ($(ARCH),x86_64)
ARCH_CFLAGS := -m64 -mno-red-zone -mcmodel=small -mgeneral-regs-only
LD_EMULATION := elf_x86_64
else ifeq ($(ARCH),i686)
ARCH_CFLAGS := -m32 -mno-mmx -mno-sse
LD_EMULATION := elf_i386
else
$(error Userspace isolation is currently supported only on x86_64 and i686)
endif
# libgcc da toolchain (divisoes 64-bit no i386, etc). Vazio se o CC nao
# achar (builds sem cross-gcc completo nao ganham, mas tambem nao quebram).
LIBGCC := $(shell $(CC) $(ARCH_CFLAGS) -print-libgcc-file-name 2>/dev/null)

CFLAGS := -ffreestanding -fno-stack-protector -fno-builtin -fno-pic -fno-pie \
	-Wall -Wextra -Werror -nostdlib -Iinclude $(ARCH_CFLAGS) -O2 \
	-DTACH_HAVE_KQUEUE
CRT := crt/$(ARCH).S

# Utilitarios externos (user/bin/<nome>.c -> /bin/<nome>). Para nomes que o
# shell tambem tem como builtin (cat, echo), o builtin vence na linha de
# comando; a versao externa serve para pipelines, xargs e execucao direta.
FULL_USERLAND ?= 1
FULL_BINS := head tail wc cp mv grep hexdump tee seq basename dirname stat nl rev \
	sort uniq cut tr tac find du free xargs cat echo \
	mkdir rmdir sync mount umount rm touch cmp ls comm paste ps forktest \
	bootstrapd tachd svc ifconfig ping fbtest tcptest compositor wdemo \
	nslookup wget play dyntest login su sudo
ifeq ($(FULL_USERLAND),1)
BINS := $(FULL_BINS)
else
# core: the shell and its builtins are enough; no disk utilities.
BINS :=
endif

LIBOBJS := $(BUILD)/crt.o $(BUILD)/libc.o $(BUILD)/ext.o $(BUILD)/tachcore.o \
	$(BUILD)/dl.o $(BUILD)/passwd.o
DLOBJS := $(BUILD)/libc.so.o $(BUILD)/ext.so.o $(BUILD)/tachcore.so.o \
	$(BUILD)/dl.so.o $(BUILD)/dlstart.so.o
HDRS := include/tach.h include/tachc.h include/tachservice.h
TACHCORE_HDRS := $(wildcard include/TachCore/*.h)

.PHONY: all clean
all: $(BUILD)/initrd.tar

$(BUILD)/libc.o: libc/libc.c include/tach.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/dl.o: libc/dl.c include/tach.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/passwd.o: libc/passwd.c include/tach.h
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/ext.o: libc/ext.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/tachcore.o: libc/tachcore.c $(HDRS) $(TACHCORE_HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/crt.o: $(CRT)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/%.o: %.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/bin_%.o: bin/%.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(CFLAGS) -c $< -o $@

$(BUILD)/init: $(BUILD)/crt.o $(BUILD)/libc.o $(BUILD)/ext.o $(BUILD)/init.o user.ld
	$(LD) -m $(LD_EMULATION) -T user.ld -o $@ $(BUILD)/crt.o $(BUILD)/libc.o $(BUILD)/ext.o $(BUILD)/init.o $(LIBGCC)

$(BUILD)/sh: $(BUILD)/crt.o $(BUILD)/libc.o $(BUILD)/sh.o user.ld
	$(LD) -m $(LD_EMULATION) -T user.ld -o $@ $(BUILD)/crt.o $(BUILD)/libc.o $(BUILD)/sh.o $(LIBGCC)

$(BUILD)/bin_%: $(BUILD)/bin_%.o $(LIBOBJS) user.ld
	$(LD) -m $(LD_EMULATION) -T user.ld -o $@ $(LIBOBJS) $< $(LIBGCC)

.SECONDARY: $(patsubst %,$(BUILD)/bin_%.o,$(BINS))

# ---- libc.so: biblioteca compartilhada carregavel pelo loader do kernel ----
# Compilada como PIC; o user.ld descarta .got/.plt (o loader do kernel aplica
# apenas relocs R_*_RELATIVE e resolve via .dynsym), entao usamos um script
# proprio que PRESERVA .dynsym/.dynstr/.rel[a] e exporta os simbolos da libc.
# ld.so, o "program interpreter", nao existe como binario separado: o kernel
# (loader_dyn.c) e o interpreter - dlopen/dlsym sao syscalls.
SO_CFLAGS := $(CFLAGS) -fPIC -fvisibility=default

$(BUILD)/%.so.o: libc/%.c $(HDRS)
	@mkdir -p $(BUILD)
	$(CC) $(SO_CFLAGS) -c $< -o $@

$(BUILD)/libc.so: $(DLOBJS) libc/libc_so.ld
	# -Bsymbolic: liga as referencias internas em tempo de link — sem PLT/GOT
	# pendentes (o loader do kernel so aplica R_*_RELATIVE; JMP_SLOT/GLOB_DAT
	# internos ficariam apontando para os stubs lazy e travariam no primeiro call).
	$(LD) -m $(LD_EMULATION) -T libc/libc_so.ld -shared -Bsymbolic -o $@ $(DLOBJS) $(LIBGCC)

$(BUILD)/initrd.tar: $(BUILD)/init $(BUILD)/sh $(BUILD)/libc.so $(patsubst %,$(BUILD)/bin_%,$(BINS))
	@mkdir -p $(ROOTFS)/sbin $(ROOTFS)/bin $(ROOTFS)/lib $(ROOTFS)/etc
	cp $(BUILD)/init $(ROOTFS)/sbin/init
	cp $(BUILD)/sh $(ROOTFS)/bin/sh
	cp $(BUILD)/libc.so $(ROOTFS)/lib/libc.so
	cp etc/services.conf $(ROOTFS)/etc/services.conf
	cp etc/passwd $(ROOTFS)/etc/passwd
	for b in $(BINS); do cp $(BUILD)/bin_$$b $(ROOTFS)/bin/$$b || exit 1; done
	# su/sudo: setuid-root (4755) — o execve do kernel honra o bit
	# (TACH_S_ISUID) e a elevacao vira a senha + bit, nao confianca cega.
	# Guardado: no perfil core esses binarios nao existem.
	@if [ -e $(ROOTFS)/bin/su ]; then chmod 4755 $(ROOTFS)/bin/su; fi
	@if [ -e $(ROOTFS)/bin/sudo ]; then chmod 4755 $(ROOTFS)/bin/sudo; fi
	@if [ -e $(ROOTFS)/bin/login ]; then chmod 755 $(ROOTFS)/bin/login; fi
	# tudo pertence ao root (uid/gid 0) — o tar guarda dono e modo no
	# cabecalho ustar e o initrd os repassa ao VFS
	tar --format=ustar --owner=0 --group=0 --numeric-owner -cf $@ -C $(ROOTFS) sbin bin lib etc

clean:
	rm -rf $(BUILD) $(ROOTFS)
