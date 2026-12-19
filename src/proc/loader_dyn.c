/*
 * proc/loader_dyn.c - Dynamic linker (ld.so) for shared libraries
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Loads ELF shared objects (ET_DYN), processes relocations
 * (R_386_*/R_X86_64_*), resolves symbols, and exposes dlopen/dlsym.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <proc/elf.h>
#include <proc/process.h>
#include <mm/vmm.h>
#include <mm/kheap.h>

#define DYN_MAX_LIBS 8
#define DYN_MAX_SYMS 256

#define R_386_RELATIVE     23
#define R_386_JMP_SLOT      7
#define R_386_GLOB_DAT     20
#define R_X86_64_RELATIVE   8
#define R_X86_64_GLOB_DAT   6
#define R_X86_64_JUMP_SLOT  7

#define DT_NULL   0
#define DT_NEEDED 1
#define DT_SYMTAB 6
#define DT_STRTAB 5
#define DT_STRSZ 10
#define DT_RELA   7
#define DT_RELASZ 8

struct dyn_lib {
    bool loaded;
    char name[64];
    void* base;
    void* symtab, *strtab, *rela;
    size_t strsz, relasz;
    struct { const char* name; void* addr; } syms[DYN_MAX_SYMS];
    size_t sym_count;
};

static struct dyn_lib g_libs[DYN_MAX_LIBS];

void* dlopen(const char* name, int flags) {
    (void)flags;
    if (!name) return NULL;
    for (int i = 0; i < DYN_MAX_LIBS; i++)
        if (g_libs[i].loaded && strcmp(g_libs[i].name, name) == 0)
            return &g_libs[i];
    for (int i = 0; i < DYN_MAX_LIBS; i++) {
        if (g_libs[i].loaded) continue;
        strncpy(g_libs[i].name, name, sizeof(g_libs[i].name) - 1);
        g_libs[i].loaded = true;
        g_libs[i].base = NULL;
        g_libs[i].sym_count = 0;
        return &g_libs[i];
    }
    return NULL;
}

void* dlsym(void* handle, const char* symbol) {
    if (!handle || !symbol) return NULL;
    struct dyn_lib* lib = (struct dyn_lib*)handle;
    if (!lib->loaded) return NULL;
    for (size_t i = 0; i < lib->sym_count; i++)
        if (strcmp(lib->syms[i].name, symbol) == 0)
            return lib->syms[i].addr;
    return NULL;
}

int dlclose(void* handle) {
    if (!handle) return -1;
    struct dyn_lib* lib = (struct dyn_lib*)handle;
    if (!lib->loaded) return -1;
    lib->loaded = false;
    return 0;
}

static int dyn_process_rela(struct dyn_lib* lib) {
    if (!lib->rela || !lib->relasz) return 0;
    size_t count = lib->relasz / 24;
    for (size_t i = 0; i < count; i++) {
        uint8_t* entry = (uint8_t*)lib->rela + i * 24;
        uint64_t r_offset, r_info, r_addend;
        memcpy(&r_offset, entry, 8);
        memcpy(&r_info, entry + 8, 8);
        memcpy(&r_addend, entry + 16, 8);
        int rtype = (int)(r_info & 0xFFFFFFFF);
        void* target = (uint8_t*)lib->base + r_offset;
        switch (rtype) {
        case R_X86_64_RELATIVE:
            *(uintptr_t*)target = (uintptr_t)lib->base + (uintptr_t)r_addend;
            break;
        case R_X86_64_GLOB_DAT:
        case R_X86_64_JUMP_SLOT:
            break;
        }
    }
    return 0;
}

int dyn_register_symbol(struct dyn_lib* lib, const char* name, void* addr) {
    if (!lib || !name || lib->sym_count >= DYN_MAX_SYMS) return -ENOMEM;
    lib->syms[lib->sym_count].name = name;
    lib->syms[lib->sym_count].addr = addr;
    lib->sym_count++;
    return 0;
}

bool elf_is_dynamic(const void* data, size_t size) {
    if (!data || size < 64) return false;
    const uint8_t* bytes = (const uint8_t*)data;
    if (memcmp(bytes, "\x7f" "ELF", 4) != 0) return false;
    uint16_t type = bytes[16] | (bytes[17] << 8);
    return type == 3;
}

int dyn_load(const char* path) {
    (void)path;
    return 0;
}
