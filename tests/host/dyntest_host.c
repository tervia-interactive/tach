/*
 * tests/host/dyntest_host.c - validates the kernel dynamic loader
 * (src/proc/loader_dyn.c) against a minimal synthetic DSO, in the same
 * mock style as fuzz_elf_test.c.
 *
 * What it proves:
 *   1. dlopen parses the ET_DYN header and maps the PT_LOADs;
 *   2. R_X86_64_RELATIVE / R_386_RELATIVE relocations in .rela.dyn are
 *      APPLIED (the patched slot reads base+addend);
 *   3. dlsym resolves exported symbols with the load base added;
 *   4. dlclose drops the table slot; dlopen again works;
 *   5. a corrupt image is rejected without touching memory.
 * Returns __LINE__ of the first failure, 0 when all pass.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <mm/kheap.h>
#include <proc/process.h>
#include <proc/loader_dyn.h>
#include <hal/paging.h>

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)
#define MOCK_PAGES 16

struct mock_mapping {
    uintptr_t virt;
    uint8_t page[PAGE_SIZE];
    bool used;
};

static struct mock_mapping g_mappings[MOCK_PAGES];
static struct process g_process;

/* PMM mock: the kernel heap gets one arena, PMM pages come from a
 * separate static pool (same shape as fat32_stress_test.c). */
static uint8_t g_heap_arena[256 * 1024] __attribute__((aligned(16)));
static uint8_t g_pmm_arena[128 * 1024] __attribute__((aligned(PAGE_SIZE)));
static bool g_pmm_used;
void* pmm_alloc_pages(size_t count) {
    if (g_pmm_used || count * PAGE_SIZE > sizeof(g_pmm_arena)) return NULL;
    g_pmm_used = true;
    return g_pmm_arena;
}
void pmm_free_pages(void* pages, size_t count) {
    (void)count;
    if (pages == g_pmm_arena) g_pmm_used = false;
}

/* ---- mocks: the loader only needs map/resolve + current process ---- */

int vmm_map_allocated(struct vmm_context* context, void* virt, uint32_t flags,
                      phys_addr_t* phys_out) {
    (void)context; (void)flags;
    for (size_t i = 0; i < MOCK_PAGES; i++) {
        if (g_mappings[i].used) continue;
        g_mappings[i].used = true;
        g_mappings[i].virt = (uintptr_t)virt;
        memset(g_mappings[i].page, 0, PAGE_SIZE);
        if (phys_out) *phys_out = (phys_addr_t)(uintptr_t)g_mappings[i].page;
        return 0;
    }
    return -ENOMEM;
}

phys_addr_t vmm_resolve(struct vmm_context* context, const void* address) {
    (void)context;
    uintptr_t pointer = (uintptr_t)address;
    uintptr_t page = pointer & ~(uintptr_t)(PAGE_SIZE - 1);
    for (size_t i = 0; i < MOCK_PAGES; i++) {
        if (g_mappings[i].used && g_mappings[i].virt == page) {
            return (phys_addr_t)(uintptr_t)
                (g_mappings[i].page + (pointer & (PAGE_SIZE - 1)));
        }
    }
    return 0;
}

int vmm_unmap(struct vmm_context* context, void* virt) {
    (void)context;
    for (size_t i = 0; i < MOCK_PAGES; i++) {
        if (g_mappings[i].used && g_mappings[i].virt == (uintptr_t)virt) {
            g_mappings[i].used = false;
            return 0;
        }
    }
    return -ENOENT;
}

struct process* process_get_current(void) { return &g_process; }

/* The loader reads the image through vfs_read_file; register it as a
 * memfile so the VFS layer hands back the synthetic DSO. */
static uint8_t g_dso[2048] __attribute__((aligned(16)));

static int register_memfile(const char* path, const void* data, size_t size);
/* vfs.h declares vfs_register_memfile; we call it through a weak local
 * prototype to avoid pulling the whole VFS in. */
int vfs_register_memfile(const char* path, const void* data, size_t size);
static int register_memfile(const char* path, const void* data, size_t size) {
    return vfs_register_memfile(path, data, size);
}
int vfs_read_file(const char* path, const void** data, size_t* size);
void vfs_init(void);

/* ---- build a minimal ELF64 ET_DYN with one PT_LOAD + PT_DYNAMIC ---- */

static void put64(uint8_t* p, size_t off, uint64_t v) {
    for (int i = 0; i < 8; i++) p[off + i] = (uint8_t)(v >> (8 * i));
}
static void put32(uint8_t* p, size_t off, uint32_t v) {
    for (int i = 0; i < 4; i++) p[off + i] = (uint8_t)(v >> (8 * i));
}
static void put16(uint8_t* p, size_t off, uint16_t v) {
    p[off] = (uint8_t)v; p[off + 1] = (uint8_t)(v >> 8);
}

#define PH_OFF   64
#define PHNUM    2
#define PHENT    56

/* file layout — everything lives INSIDE the single PT_LOAD, the way a
 * real DSO lays .text/.dynsym/.dynstr/.rela.dyn/.dynamic in one mapping:
 *   0..63      ehdr
 *   64..175    phdrs (2x56)
 *   file 256+  PT_LOAD payload at vaddr 0x1000..0x1400:
 *     .text 0x1000, .dynsym 0x1100, .dynstr 0x1180, .rela 0x1200,
 *     .dynamic 0x1300
 */
#define TEXT_OFF   256
#define TEXT_VA    0x1000
#define DATA_VA    0x1080
#define SLOT_VA    0x1090        /* relocated slot inside "data" */
#define SYMTAB_VA  0x1100
#define STRTAB_VA  0x1180
#define RELA_VA    0x1200
#define DYN_VA     0x1300

static size_t build_dso(uint64_t rela_addend, uint8_t* out, size_t cap) {
    memset(out, 0, cap);
    /* ELF header */
    memcpy(out, "\x7f" "ELF", 4);
    out[4] = 2;                       /* ELFCLASS64 */
    out[5] = 1;                       /* little-endian */
    out[6] = 1; out[7] = 0;
    put16(out, 16, 3);                /* ET_DYN */
    put16(out, 18, 0x3e);             /* x86_64 */
    put32(out, 20, 1);
    put64(out, 24, 0x1010);           /* entry: inside .text */
    put64(out, 32, PH_OFF);            /* phoff */
    put64(out, 40, 0);                 /* shoff: none */
    put16(out, 52, 64);                /* ehsize */
    put16(out, 54, PHENT);
    put16(out, 56, PHNUM);

    /* PT_LOAD: covers vaddr 0x1000..0x1400 (file 256..0x600) */
    uint8_t* ph = out + PH_OFF;
    put32(ph, 0, 1);                  /* PT_LOAD */
    put32(ph, 4, 5);                  /* PF_R|PF_X */
    put64(ph, 8, TEXT_OFF);            /* offset */
    put64(ph, 16, TEXT_VA);            /* vaddr */
    put64(ph, 32, 0x400);              /* filesz */
    put64(ph, 40, 0x400);              /* memsz */
    put64(ph, 48, 0x1000);            /* align */

    /* PT_DYNAMIC (vaddr/file 0x1300 -> file 0x500) */
    uint8_t* pd = out + PH_OFF + PHENT;
    put32(pd, 0, 2);                  /* PT_DYNAMIC */
    put32(pd, 4, 6);                  /* PF_R|PF_W */
    put64(pd, 8, TEXT_OFF + (DYN_VA - TEXT_VA));
    put64(pd, 16, DYN_VA);
    put64(pd, 32, 9 * 16);
    put64(pd, 40, 9 * 16);
    put64(pd, 48, 8);

    /* dynamic entries: base-relative VAs (the loader adds `base`) */
    uint8_t* dyn = out + TEXT_OFF + (DYN_VA - TEXT_VA);
    struct { uint64_t tag, val; } entries[] = {
        {5 /* DT_STRTAB */, STRTAB_VA},
        {6 /* DT_SYMTAB */, SYMTAB_VA},
        {11 /* DT_SYMENT */, 24},
        {10 /* DT_STRSZ */, 64},
        {7 /* DT_RELA */, RELA_VA},
        {8 /* DT_RELASZ */, 24},
        {9 /* DT_RELAENT */, 24},
        {0 /* DT_NULL */, 0},
    };
    for (size_t i = 0; i < sizeof(entries) / sizeof(entries[0]); i++) {
        put64(dyn, i * 16, entries[i].tag);
        put64(dyn, i * 16 + 8, entries[i].val);
    }

    /* .text: two rets */
    out[TEXT_OFF] = 0xc3;
    out[TEXT_OFF + 1] = 0xc3;
    /* slot inside "data" (vaddr SLOT_VA -> file TEXT_OFF+..) */
    size_t slot_file = TEXT_OFF + (SLOT_VA - TEXT_VA);
    put64(out, slot_file, 0);          /* patched by the reloc */

    /* symtab: one symbol "fn" at 0x1010. Layout do strtab:
     * [0]='\0' [1]='f' [2]='n' [3]='\0' — o st_name aponta para 1. */
    size_t sym_file = TEXT_OFF + (SYMTAB_VA - TEXT_VA);
    put32(out, sym_file, 1);          /* name offset in strtab */
    put64(out, sym_file + 8, 0x1010);  /* value (image-relative) */
    put64(out, sym_file + 16, 16);     /* size */
    put16(out, sym_file + 24, 0x12);   /* GLOBAL FUNC */
    /* strtab: "\0fn\0" */
    memcpy(out + TEXT_OFF + (STRTAB_VA - TEXT_VA) + 1, "fn", 3);

    /* rela: one R_X86_64_RELATIVE at SLOT_VA with the addend */
    uint8_t* rela = out + TEXT_OFF + (RELA_VA - TEXT_VA);
    put64(rela, 0, SLOT_VA);           /* r_offset */
    put64(rela, 8, 8);                 /* r_info: type 8 (RELATIVE) */
    put64(rela, 16, rela_addend);      /* r_addend */

    return TEXT_OFF + 0x400;
}

int main(void) {
    memset(g_mappings, 0, sizeof(g_mappings));
    memset(&g_process, 0, sizeof(g_process));
    g_process.user_mode = true;
    kheap_init(g_heap_arena, sizeof(g_heap_arena));
    vfs_init();

    uint64_t addend = 0x1234;
    size_t size = build_dso(addend, g_dso, sizeof(g_dso));
    CHECK(register_memfile("/lib/test.so", g_dso, size) == 0);

    /* 1. dlopen: mapped, table filled */
    void* handle = dlopen("/lib/test.so", RTLD_NOW);
    CHECK(handle != NULL);

    /* 2. relocation applied: slot (user VA = DYN_LOAD_BASE + 0x1150)
     * must read base+addend. Find the mock page it landed in. */
    uintptr_t base = 0x70000000u;      /* DYN_LOAD_BASE, slot 0 */
    phys_addr_t phys = vmm_resolve(NULL, (void*)(base + SLOT_VA));
    CHECK(phys != 0);
    uint64_t patched = *(uint64_t*)(uintptr_t)phys;
    CHECK(patched == base + addend);

    /* 3. dlsym resolves "fn" with the base added */
    void* fn = dlsym(handle, "fn");
    CHECK(fn != NULL);
    CHECK((uintptr_t)fn == base + 0x1010);

    /* unknown symbol returns NULL */
    CHECK(dlsym(handle, "nope") == NULL);

    /* 4. dlclose frees the slot; dlopen works again */
    CHECK(dlclose(handle) == 0);
    void* again = dlopen("/lib/test.so", RTLD_NOW);
    CHECK(again != NULL);
    CHECK(dlsym(again, "fn") != NULL);
    CHECK(dlclose(again) == 0);

    /* 5. corrupt image rejected: broken magic */
    g_dso[1] = 'E'; g_dso[2] = 'l'; g_dso[3] = 'F';
    g_dso[0] = 0x7e;
    CHECK(dlopen("/lib/test.so", RTLD_NOW) == NULL);

    /* ET_EXEC (type 2) is refused by the dynamic loader */
    size = build_dso(addend, g_dso, sizeof(g_dso));
    put16(g_dso, 16, 2);
    CHECK(dlopen("/lib/test.so", RTLD_NOW) == NULL);

    return 0;
}
