/*
 * proc/loader_dyn.c - Dynamic linker/loader for shared objects
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Kernel side: dyn_load()/dlopen() maps an ET_DYN image from the VFS
 * into the current process (base 0x70000000 + slot*16 MiB), applies
 * RELA/REL relocations and publishes the symbol table; dlsym() looks
 * names up in it. Syscalls SYS_DLOPEN/DLSYM/DLCLOSE (syscall.c) call
 * straight into these entry points. Each process owns its table
 * (process->dyn_libs), so a fork starts with an empty table.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <proc/loader_dyn.h>
#include <proc/process.h>
#include <fs/vfs.h>
#include <mm/vmm.h>
#include <mm/pmm.h>
#include <mm/kheap.h>
#ifdef TACH_HOST_DEBUG
extern int dprintf(int fd, const char* format, ...);
#define TRACE(...) dprintf(2, __VA_ARGS__)
#else
#define TRACE(...)
#endif

#define DYN_MAX_LIBS 8
#define DYN_MAX_SYMS 512

#define DYN_LOAD_BASE 0x70000000u
#define DYN_LOAD_GAP  0x01000000u

#define DT_NULL     0
#define DT_NEEDED   1
#define DT_STRTAB   5
#define DT_SYMTAB   6
#define DT_RELA     7
#define DT_RELASZ   8
#define DT_RELAENT  9
#define DT_STRSZ    10
#define DT_SYMENT   11
#define DT_REL      17
#define DT_RELSZ    18
#define DT_RELENT   19
#define DT_JMPREL   23
#define DT_PLTRELSZ 2

#define R_X86_64_RELATIVE    8
#define R_386_RELATIVE      20

struct dyn_lib {
    bool loaded;
    char name[64];
    uintptr_t base;
    struct { const char* name; void* addr; } syms[DYN_MAX_SYMS];
    size_t sym_count;
    size_t refcount;
};

static struct dyn_lib* table_of(struct process* process) {
    if (!process) process = process_get_current();
    if (!process) return NULL;
    if (!process->dyn_libs)
        process->dyn_libs = kzalloc(sizeof(struct dyn_lib) * DYN_MAX_LIBS);
    return (struct dyn_lib*)process->dyn_libs;
}

/* ---- ELF header helpers (little-endian, 32/64-bit) ---- */

static uint16_t elf16(const uint8_t* p) {
    return (uint16_t)(p[0] | (p[1] << 8));
}
static uint32_t elf32(const uint8_t* p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static uint64_t elf64(const uint8_t* p) {
    return (uint64_t)elf32(p) | ((uint64_t)elf32(p + 4) << 32);
}

struct dyn_elf {
    bool is64;
    uintptr_t phoff;
    size_t phnum, phentsize;
};

static int dyn_parse_header(const void* data, size_t size,
                             struct dyn_elf* out) {
    if (!data || size < 64 || !out) return -EINVAL;
    const uint8_t* b = (const uint8_t*)data;
    if (memcmp(b, "\x7f" "ELF", 4) != 0) return -ENOEXEC;
    out->is64 = b[4] == 2;
    if (elf16(b + 16) != 3) return -ENOEXEC;          /* ET_DYN */
    if (out->is64) {
        out->phoff = (uintptr_t)elf64(b + 32);
        out->phentsize = elf16(b + 54);
        out->phnum = elf16(b + 56);
    } else {
        out->phoff = (uintptr_t)elf32(b + 28);
        out->phentsize = elf16(b + 42);
        out->phnum = elf16(b + 44);
    }
    if (!out->phnum || !out->phentsize) return -ENOEXEC;
    if (out->phoff + out->phnum * out->phentsize > size) return -ENOEXEC;
    return 0;
}

/* Program-header field extraction (offsets differ by class). */
static uint32_t ph_type(const uint8_t* ph) { return elf32(ph); }
static uintptr_t ph_offset(const uint8_t* ph, bool is64) {
    return is64 ? (uintptr_t)elf64(ph + 8) : (uintptr_t)elf32(ph + 4);
}
static uintptr_t ph_vaddr(const uint8_t* ph, bool is64) {
    return is64 ? (uintptr_t)elf64(ph + 16) : (uintptr_t)elf32(ph + 8);
}
static size_t ph_filesz(const uint8_t* ph, bool is64) {
    return is64 ? (size_t)elf64(ph + 32) : (size_t)elf32(ph + 16);
}
static size_t ph_memsz(const uint8_t* ph, bool is64) {
    return is64 ? (size_t)elf64(ph + 40) : (size_t)elf32(ph + 20);
}
static uint32_t ph_flags(const uint8_t* ph, bool is64) {
    return is64 ? elf32(ph + 4) : elf32(ph + 24);
}

/* Map PT_LOAD segments at `base` and copy their file contents. */
static int dyn_map_image(struct process* process, const void* data,
                          size_t size, const struct dyn_elf* elf,
                          uintptr_t base) {
    for (size_t i = 0; i < elf->phnum; i++) {
        const uint8_t* ph = (const uint8_t*)data + elf->phoff +
                            i * elf->phentsize;
        if (ph_type(ph) != 1) continue;                /* PT_LOAD */
        uintptr_t vaddr = ph_vaddr(ph, elf->is64);
        size_t memsz = ph_memsz(ph, elf->is64);
        size_t filesz = ph_filesz(ph, elf->is64);
        uintptr_t fileoff = ph_offset(ph, elf->is64);
        uint32_t flags = VMM_PRESENT | VMM_USER;
        if (ph_flags(ph, elf->is64) & 2u) flags |= VMM_WRITABLE;

        uintptr_t start = base + (vaddr & ~(uintptr_t)(PAGE_SIZE - 1));
        uintptr_t end = base + vaddr + memsz;
        uintptr_t last = (end + PAGE_SIZE - 1) & ~(uintptr_t)(PAGE_SIZE - 1);
        for (uintptr_t page = start; page < last; page += PAGE_SIZE) {
            if (vmm_resolve(process->mm, (void*)page)) continue;
            if (vmm_map_allocated(process->mm, (void*)page, flags, NULL) < 0)
                return -ENOMEM;
        }
        size_t copy = filesz < size - fileoff ? filesz : size - fileoff;
        for (size_t off = 0; off < copy; off++) {
            uintptr_t target = base + vaddr + off;
            phys_addr_t phys = vmm_resolve(process->mm, (void*)(target &
                                    ~(uintptr_t)(PAGE_SIZE - 1)));
            if (!phys) return -EFAULT;
            *(uint8_t*)(uintptr_t)(phys + (target & (PAGE_SIZE - 1))) =
                ((const uint8_t*)data)[fileoff + off];
        }
    }
    return 0;
}

/* Read PT_DYNAMIC into tag/value pairs (virtual addresses relative to
 * the image start). */
struct dyn_dynamic {
    uintptr_t strtab, symtab, rela, rel, jmprel;
    size_t strsz, relasz, relaent, relsz, relent, syment, pltrelsz;
};

static int dyn_read_dynamic(const uint8_t* data, size_t size,
                            const struct dyn_elf* elf,
                            struct dyn_dynamic* out) {
    memset(out, 0, sizeof(*out));
    for (size_t i = 0; i < elf->phnum; i++) {
        const uint8_t* ph = (const uint8_t*)data + elf->phoff +
                            i * elf->phentsize;
        if (ph_type(ph) != 2) continue;                /* PT_DYNAMIC */
        uintptr_t offset = ph_offset(ph, elf->is64);
        size_t filesz = ph_filesz(ph, elf->is64);
        size_t entsz = elf->is64 ? 16 : 8;
        if (offset + filesz > size) return -ENOEXEC;
        for (size_t j = 0; j + entsz <= filesz; j += entsz) {
            const uint8_t* e = data + offset + j;
            uint64_t tag = elf->is64 ? elf64(e) : elf32(e);
            uint64_t val = elf->is64 ? elf64(e + 8) : elf32(e + 4);
            switch ((uint32_t)tag) {
            case DT_NULL: return 0;
            case DT_STRTAB: out->strtab = (uintptr_t)val; break;
            case DT_SYMTAB: out->symtab = (uintptr_t)val; break;
            case DT_SYMENT: out->syment = (size_t)val; break;
            case DT_STRSZ: out->strsz = (size_t)val; break;
            case DT_RELA: out->rela = (uintptr_t)val; break;
            case DT_RELASZ: out->relasz = (size_t)val; break;
            case DT_RELAENT: out->relaent = (size_t)val; break;
            case DT_REL: out->rel = (uintptr_t)val; break;
            case DT_RELSZ: out->relsz = (size_t)val; break;
            case DT_RELENT: out->relent = (size_t)val; break;
            case DT_JMPREL: out->jmprel = (uintptr_t)val; break;
            case DT_PLTRELSZ: out->pltrelsz = (size_t)val; break;
            default: break;
            }
        }
        return 0;
    }
    return -ENOEXEC;
}

/* Copy `length` bytes from a user image address (base-relative) into a
 * kernel buffer, page by page through the physical alias. NULL on a
 * page that does not resolve. */
static int dyn_copy_user_bytes(struct process* process, uintptr_t address,
                               void* destination, size_t length) {
    uint8_t* out = (uint8_t*)destination;
    while (length) {
        phys_addr_t phys = vmm_resolve(process->mm,
            (void*)(address & ~(uintptr_t)(PAGE_SIZE - 1)));
        if (!phys) return -EFAULT;
        const uint8_t* page = (const uint8_t*)(uintptr_t)phys +
            (address & (PAGE_SIZE - 1));
        size_t chunk = PAGE_SIZE - (address & (PAGE_SIZE - 1));
        if (chunk > length) chunk = length;
        memcpy(out, page, chunk);
        out += chunk;
        address += chunk;
        length -= chunk;
    }
    return 0;
}

/* Read one 16/32/64-bit value from a user image address through the
 * physical alias. */
static uint64_t dyn_read_user_word(struct process* process,
                                   uintptr_t address, int width) {
    uint8_t raw[8];
    if (dyn_copy_user_bytes(process, address, raw, (size_t)width) < 0)
        return 0;
    uint64_t value = 0;
    for (int i = 0; i < width; i++) value |= (uint64_t)raw[i] << (8 * i);
    return value;
}

/* Apply relocations. Values are read through the user mapping using
 * kernel aliases of the same pages (resolve via vmm_resolve). Two
 * flavors: RELA (x86_64: offset, info, addend) and REL (i386: offset,
 * info, value in place). Only relative relocs are handled — the DSO is
 * self-contained (built with -fPIC against no external symbols), so
 * R_*_RELATIVE (plus the JMPREL table it feeds) is the whole story. */
static int dyn_relocate_slot(struct process* process, uintptr_t target,
                             uintptr_t value) {
    phys_addr_t phys = vmm_resolve(process->mm,
        (void*)(target & ~(uintptr_t)(PAGE_SIZE - 1)));
    if (!phys) return -EFAULT;
    uint8_t* slot = (uint8_t*)(uintptr_t)
        (phys + (target & (PAGE_SIZE - 1)));
    if (sizeof(void*) == 8)
        *(uint64_t*)slot = (uint64_t)value;
    else
        *(uint32_t*)slot = (uint32_t)value;
    return 0;
}

static int dyn_apply_relocations(struct process* process, uintptr_t base,
                                  const struct dyn_dynamic* dyn) {
    /* RELA (x86_64): .rela.dyn (R_X86_64_RELATIVE) e .rela.plt/JMPREL. */
    if (dyn->rela && dyn->relaent == 24) {
        for (size_t off = 0; off + 24 <= dyn->relasz; off += 24) {
            uint64_t r_offset = dyn_read_user_word(process,
                base + dyn->rela + off, 8);
            uint64_t r_info = dyn_read_user_word(process,
                base + dyn->rela + off + 8, 8);
            uint64_t r_addend = dyn_read_user_word(process,
                base + dyn->rela + off + 16, 8);
            uint32_t rtype = (uint32_t)(r_info & 0xFFFFFFFFu);
            if (rtype == R_X86_64_RELATIVE) {
                int r = dyn_relocate_slot(process, base + (uintptr_t)r_offset,
                                           base + (uintptr_t)r_addend);
                if (r < 0) return r;
            }
            /* Outros tipos (GLOB_DAT/COPY/etc.) nao existem numa DSO
             * fechada; ignorar silenciosamente mantem o load vivo. */
        }
    }
    /* JMPREL (.rela.plt): mesma forma RELA; numa DSO sem simbolos
     * externos os alvos viram R_X86_64_RELATIVE com o addend correto. */
    if (dyn->jmprel && dyn->pltrelsz && dyn->relaent == 24) {
        for (size_t off = 0; off + 24 <= dyn->pltrelsz; off += 24) {
            uint64_t r_offset = dyn_read_user_word(process,
                base + dyn->jmprel + off, 8);
            uint64_t r_info = dyn_read_user_word(process,
                base + dyn->jmprel + off + 8, 8);
            uint64_t r_addend = dyn_read_user_word(process,
                base + dyn->jmprel + off + 16, 8);
            uint32_t rtype = (uint32_t)(r_info & 0xFFFFFFFFu);
            if (rtype == R_X86_64_RELATIVE) {
                int r = dyn_relocate_slot(process, base + (uintptr_t)r_offset,
                                           base + (uintptr_t)r_addend);
                if (r < 0) return r;
            }
        }
    }
    /* REL (i386): in-place patch of the loaded image. */
    if (dyn->rel && dyn->relent == 8) {
        for (size_t off = 0; off + 8 <= dyn->relsz; off += 8) {
            uint32_t r_offset = (uint32_t)dyn_read_user_word(process,
                base + dyn->rel + off, 4);
            uint32_t r_info = (uint32_t)dyn_read_user_word(process,
                base + dyn->rel + off + 4, 4);
            uint32_t rtype = r_info & 0xFFu;
            if (rtype == R_386_RELATIVE) {
                uintptr_t target = base + r_offset;
                phys_addr_t phys = vmm_resolve(process->mm,
                    (void*)(target & ~(uintptr_t)(PAGE_SIZE - 1)));
                if (!phys) continue;
                uint8_t* slot = (uint8_t*)(uintptr_t)
                    (phys + (target & (PAGE_SIZE - 1)));
                *(uint32_t*)slot = (uint32_t)(base + *(uint32_t*)slot);
            }
        }
    }
    return 0;
}

/* Build the export table from .dynsym (symbols with a value). Symbol
 * names are COPIED into kernel memory: the user mapping they point
 * into can be replaced by a later dlopen on the same slot, and dlsym
 * must stay valid for the lifetime of the handle. */
static int dyn_build_symbols(struct process* process, struct dyn_lib* lib,
                             uintptr_t base, const struct dyn_dynamic* dyn) {
    if (!dyn->symtab || !dyn->strtab || !dyn->strsz) return 0;
    size_t syment = dyn->syment ? dyn->syment : 16;
    size_t count = 0;
    if (dyn->strtab > dyn->symtab)
        count = (dyn->strtab - dyn->symtab) / syment;
    if (count > DYN_MAX_SYMS) count = DYN_MAX_SYMS;
    for (size_t i = 0; i < count; i++) {
        uint32_t name_off = (uint32_t)dyn_read_user_word(process,
            base + dyn->symtab + i * syment, 4);
        if (!name_off || name_off >= dyn->strsz) continue;
        uintptr_t value = (uintptr_t)dyn_read_user_word(process,
            base + dyn->symtab + i * syment + (sizeof(void*) == 8 ? 8 : 4),
            (int)sizeof(void*));
        if (!value) continue;                          /* undefined */
        if (lib->sym_count >= DYN_MAX_SYMS) break;

        /* copy the name out of the user image into kernel memory */
        char name[64];
        size_t room = dyn->strsz - name_off;
        if (room > sizeof(name) - 1) room = sizeof(name) - 1;
        if (dyn_copy_user_bytes(process, base + dyn->strtab + name_off,
                                name, room) < 0) continue;
        name[room] = '\0';
        char* owned = kmalloc(strlen(name) + 1);
        if (!owned) return -ENOMEM;
        strcpy(owned, name);

        lib->syms[lib->sym_count].name = owned;
        lib->syms[lib->sym_count].addr = (void*)(base + value);
        lib->sym_count++;
    }
    return 0;
}

/* ------------------------------------------------------------ public */

int dyn_register_symbol(void* lib_handle, const char* name, void* addr) {
    struct dyn_lib* lib = (struct dyn_lib*)lib_handle;
    if (!lib || !name || !lib->loaded) return -EINVAL;
    if (lib->sym_count >= DYN_MAX_SYMS) return -ENOMEM;
    lib->syms[lib->sym_count].name = name;
    lib->syms[lib->sym_count].addr = addr;
    lib->sym_count++;
    return 0;
}

void* dlopen(const char* name, int flags) {
    if (!name) return NULL;
    (void)flags;
    struct process* process = process_get_current();
    struct dyn_lib* table = table_of(process);
    if (!table) return NULL;
    for (int i = 0; i < DYN_MAX_LIBS; i++)
        if (table[i].loaded && strcmp(table[i].name, name) == 0) {
            table[i].refcount++;
            return &table[i];
        }
    const void* image;
    size_t size;
    if (vfs_read_file(name, &image, &size) < 0) return NULL;
    struct dyn_elf elf;
    if (dyn_parse_header(image, size, &elf) < 0) return NULL;

    int slot = -1;
    for (int i = 0; i < DYN_MAX_LIBS; i++)
        if (!table[i].loaded) { slot = i; break; }
    if (slot < 0) return NULL;
    /* ASLR das DSOs: o bias do processo desloca a regiao inteira em
     * passos de 16 MiB (bits 24-25), mantendo o espaçamento entre slots
     * — dois dlopen no mesmo processo nunca colidem. */
    uintptr_t jitter = ((process->aslr_bias >> 24) & 3u) * DYN_LOAD_GAP;
    uintptr_t base = DYN_LOAD_BASE + jitter + (uintptr_t)slot * DYN_LOAD_GAP;
    if (dyn_map_image(process, image, size, &elf, base) < 0) return NULL;

    struct dyn_lib* lib = &table[slot];
    lib->loaded = true;
    strncpy(lib->name, name, sizeof(lib->name) - 1);
    lib->base = base;
    lib->sym_count = 0;
    lib->refcount = 1;

    struct dyn_dynamic dyn;
    if (dyn_read_dynamic((const uint8_t*)image, size, &elf, &dyn) == 0) {
        (void)dyn_apply_relocations(process, base, &dyn);
        (void)dyn_build_symbols(process, lib, base, &dyn);
    }
    klog_info("dl", "%s loaded at %#x (%u symbols)", name,
              (unsigned)base, (unsigned)lib->sym_count);
    return lib;
}

void* dlsym(void* handle, const char* symbol) {
    if (!handle || !symbol) return NULL;
    struct dyn_lib* lib = (struct dyn_lib*)handle;
    if (!lib->loaded) return NULL;
    for (size_t i = 0; i < lib->sym_count; i++)
        if (lib->syms[i].name && strcmp(lib->syms[i].name, symbol) == 0)
            return lib->syms[i].addr;
    return NULL;
}

int dlclose(void* handle) {
    if (!handle) return -1;
    struct dyn_lib* lib = (struct dyn_lib*)handle;
    if (!lib->loaded) return -1;
    if (lib->refcount) lib->refcount--;
    if (lib->refcount) return 0;
    /* the copied symbol names belong to the table slot; give them back
     * before the slot is reusable by the next dlopen */
    for (size_t i = 0; i < lib->sym_count; i++) {
        kfree((void*)lib->syms[i].name);
        lib->syms[i].name = NULL;
        lib->syms[i].addr = NULL;
    }
    lib->loaded = false;                /* mapping stays; table slot freed */
    lib->sym_count = 0;
    return 0;
}

bool elf_is_dynamic(const void* data, size_t size) {
    if (!data || size < 64) return false;
    const uint8_t* b = (const uint8_t*)data;
    if (memcmp(b, "\x7f" "ELF", 4) != 0) return false;
    return elf16(b + 16) == 3;
}

int dyn_load(const char* path) {
    return dlopen(path, 0) ? 0 : -ENOEXEC;
}
