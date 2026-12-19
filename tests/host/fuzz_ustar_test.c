/*
 * tests/host/fuzz_ustar_test.c
 * Deterministic fuzzing of the USTAR initrd importer.
 *
 * initrd_parse() walks untrusted archive headers: name/prefix lengths,
 * octal sizes, padding and the final zero block. A malformed archive must
 * return an error, never overrun the buffer or loop forever.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <fs/initrd.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#include <mm/pmm.h>

/* The initrd importer copies payloads into the kernel heap. */
static uint8_t g_arena[512 * 1024] __attribute__((aligned(16)));
void* pmm_alloc_pages(size_t count) { (void)count; return NULL; }
void pmm_free_pages(void* pages, size_t count) { (void)pages; (void)count; }

static uint64_t g_rng = 0x243f6a8885a308d3ULL;

static uint32_t random_value(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

static void write_octal(char* field, size_t length, size_t value) {
    memset(field, '0', length);
    field[length - 1] = '\0';
    size_t position = length - 2;
    while (value && position < length) {
        field[position--] = (char)('0' + (value & 7u));
        value >>= 3;
    }
}

static size_t build_valid_archive(uint8_t* archive, size_t capacity) {
    memset(archive, 0, capacity);
    const char* name = "bin/hello";
    const char* payload = "hello fuzz";
    size_t payload_size = strlen(payload);
    memcpy(archive, name, strlen(name));
    write_octal((char*)archive + 100, 8, 0644);
    write_octal((char*)archive + 108, 8, 0);
    write_octal((char*)archive + 116, 8, 0);
    write_octal((char*)archive + 124, 12, payload_size);
    write_octal((char*)archive + 136, 12, 0);
    memset(archive + 148, ' ', 8);
    archive[156] = '0';
    memcpy(archive + 257, "ustar", 5);
    memcpy(archive + 263, "00", 2);
    memcpy(archive + 512, payload, payload_size);
    return 512 + ((payload_size + 511) & ~(size_t)511) + 512;
}

int main(void) {
    uint8_t base[2048];
    size_t base_size = build_valid_archive(base, sizeof(base));
    uint8_t archive[2048];

    for (int iteration = 0; iteration < 4000; iteration++) {
        memcpy(archive, base, base_size);
        unsigned mutations = 1 + random_value() % 10;
        for (unsigned i = 0; i < mutations; i++)
            archive[random_value() % base_size] ^= (uint8_t)(1 + random_value() % 255);
        size_t size = random_value() % 4 ? base_size :
                      (size_t)(random_value() % (base_size + 1));

        kheap_init(g_arena, sizeof(g_arena));
        vfs_init();
        int result = initrd_parse(archive, size);
        if (result < 0 && result != -EINVAL && result != -ENOEXEC &&
            result != -ENAMETOOLONG && result != -ENOSPC && result != -EEXIST)
            return __LINE__;
    }

    for (int iteration = 0; iteration < 2000; iteration++) {
        size_t size = (size_t)(random_value() % sizeof(archive));
        for (size_t i = 0; i < size; i++)
            archive[i] = (uint8_t)random_value();
        kheap_init(g_arena, sizeof(g_arena));
        vfs_init();
        int result = initrd_parse(archive, size);
        if (result < 0 && result != -EINVAL && result != -ENOEXEC &&
            result != -ENAMETOOLONG && result != -ENOSPC && result != -EEXIST)
            return __LINE__;
    }
    return 0;
}
