/*
 * tests/host/fuzz_elf_test.c
 * Deterministic mutation fuzzing of the ELF validator/loader.
 *
 * elf_validate() and elf_load() consume untrusted executable images, so a
 * malformed header, segment or offset must return an error instead of
 * reading out of bounds, overflowing or hanging. The mocks below are the
 * same shape used by mm_elf_test.c.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <hal/mm.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <proc/elf.h>

#define MOCK_PAGES 8

struct mock_mapping {
    uintptr_t virt;
    uint8_t page[PAGE_SIZE];
    bool used;
};

static struct mock_mapping g_mappings[MOCK_PAGES];

int vmm_map_allocated(struct vmm_context* context, void* virt, uint32_t flags,
                      phys_addr_t* phys_out) {
    (void)context;
    (void)flags;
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

static uint64_t g_rng = 0x9e3779b97f4a7c15ULL;

static uint32_t random_value(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

static uint16_t native_machine(void) {
#if defined(__x86_64__)
    return ELF_MACHINE_X86_64;
#else
    return ELF_MACHINE_X86;
#endif
}

static size_t build_valid_image(uint8_t* image, size_t capacity) {
    memset(image, 0, capacity);
#if defined(__x86_64__)
    struct elf64_header* header = (struct elf64_header*)image;
    memcpy(header->ident, ELF_MAGIC, 4);
    header->ident[4] = ELF_CLASS_64;
    header->ident[5] = ELF_DATA_LSB;
    header->ident[6] = ELF_VERSION_CURRENT;
    header->type = ELF_TYPE_EXEC;
    header->machine = native_machine();
    header->version = ELF_VERSION_CURRENT;
    header->entry = 0x400000;
    header->phoff = sizeof(*header);
    header->ehsize = sizeof(*header);
    header->phentsize = sizeof(struct elf64_program_header);
    header->phnum = 1;
    struct elf64_program_header* program =
        (struct elf64_program_header*)(image + header->phoff);
    program->type = ELF_PT_LOAD;
    program->flags = ELF_PF_R | ELF_PF_X;
    program->offset = 256;
    program->vaddr = 0x400000;
    program->filesz = 3;
    program->memsz = PAGE_SIZE + 8;
    program->align = PAGE_SIZE;
    memcpy(image + 256, "ELF", 3);
    return 512;
#else
    struct elf32_header* header = (struct elf32_header*)image;
    memcpy(header->ident, ELF_MAGIC, 4);
    header->ident[4] = ELF_CLASS_32;
    header->ident[5] = ELF_DATA_LSB;
    header->ident[6] = ELF_VERSION_CURRENT;
    header->type = ELF_TYPE_EXEC;
    header->machine = native_machine();
    header->version = ELF_VERSION_CURRENT;
    header->entry = 0x400000;
    header->phoff = sizeof(*header);
    header->ehsize = sizeof(*header);
    header->phentsize = sizeof(struct elf32_program_header);
    header->phnum = 1;
    struct elf32_program_header* program =
        (struct elf32_program_header*)(image + header->phoff);
    program->type = ELF_PT_LOAD;
    program->flags = ELF_PF_R | ELF_PF_X;
    program->offset = 256;
    program->vaddr = 0x400000;
    program->filesz = 3;
    program->memsz = PAGE_SIZE + 8;
    program->align = PAGE_SIZE;
    memcpy(image + 256, "ELF", 3);
    return 512;
#endif
}

static void reset_state(void) {
    memset(g_mappings, 0, sizeof(g_mappings));
}

int main(void) {
    uint8_t base[512];
    size_t base_size = build_valid_image(base, sizeof(base));
    uint8_t image[512];
    struct vmm_context context;
    memset(&context, 0, sizeof(context));
    struct process process;
    memset(&process, 0, sizeof(process));
    process.mm = &context;

    for (int iteration = 0; iteration < 4000; iteration++) {
        memcpy(image, base, base_size);
        unsigned mutations = 1 + random_value() % 8;
        for (unsigned i = 0; i < mutations; i++)
            image[random_value() % base_size] ^= (uint8_t)(1 + random_value() % 255);
        size_t size = random_value() % 4 ? base_size :
                      (size_t)(random_value() % (base_size + 1));

        reset_state();
        int validated = elf_validate(image, size);
        if (validated < 0 && validated != -ENOEXEC && validated != -EINVAL &&
            validated != -E2BIG && validated != -EOVERFLOW &&
            validated != -ENOTSUP && validated != -EFAULT)
            return __LINE__;
        if (validated != 0) continue;

        memset(&process, 0, sizeof(process));
        process.mm = &context;
        int loaded = elf_load(image, size, &process);
        if (loaded < 0 && loaded != -ENOEXEC && loaded != -EINVAL &&
            loaded != -E2BIG && loaded != -EOVERFLOW &&
            loaded != -ENOTSUP && loaded != -EFAULT && loaded != -ENOMEM)
            return __LINE__;
    }

    /* Purely random buffers exercise the magic/header length checks too. */
    for (int iteration = 0; iteration < 2000; iteration++) {
        size_t size = (size_t)(random_value() % sizeof(image));
        for (size_t i = 0; i < size; i++)
            image[i] = (uint8_t)random_value();
        reset_state();
        int validated = elf_validate(image, size);
        if (validated < 0 && validated != -ENOEXEC && validated != -EINVAL &&
            validated != -E2BIG && validated != -EOVERFLOW &&
            validated != -ENOTSUP && validated != -EFAULT)
            return __LINE__;
    }
    return 0;
}
