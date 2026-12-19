/*
 * tests/host/fuzz_syscall_test.c
 * Deterministic fuzzing of syscall_dispatch() argument handling.
 *
 * Every registered syscall must treat its six raw arguments as untrusted:
 * adversarial pointers (NULL, kernel range, boundary, wrapping) must produce
 * an errno instead of a crash. Blocking/lifecycle syscalls are excluded so
 * the fuzzer itself cannot hang or kill its own process.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/userptr.h>
#include <proc/syscall.h>
#include <proc/process.h>
#include <fs/vfs.h>
#include <mm/pmm.h>

void* pmm_alloc_pages(size_t count) { (void)count; return NULL; }
void pmm_free_pages(void* pages, size_t count) { (void)pages; (void)count; }

static uint64_t g_rng = 0x13198a2e03707344ULL;

static uint32_t random_value(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 7;
    g_rng ^= g_rng << 17;
    return (uint32_t)(g_rng >> 16);
}

static uint64_t adversarial_argument(void) {
    static const uint64_t values[] = {
        0, 1, 2, 3, 5, 7, 255, 256, 0x1000, 0x3fffff, 0x400000, 0x401000,
        0x7ffff000, 0x7fffffff, USER_SPACE_END - 1, USER_SPACE_END,
        USER_SPACE_END + 1, 0xffffffffULL, 0xffffffff80000000ULL,
        0xffffffffffffffffULL,
    };
    if (random_value() % 4 == 0) return (uint64_t)random_value();
    return values[random_value() % (sizeof(values) / sizeof(values[0]))];
}

/* Syscalls that cannot block, destroy the caller, spawn work or touch disks. */
static const int g_fuzzable[] = {
    SYS_OPEN, SYS_CLOSE, SYS_UNLINK, SYS_GETPID, SYS_GETPPID, SYS_GETUID,
    SYS_LSEEK, SYS_DUP, SYS_DUP2, SYS_PIPE, SYS_STAT, SYS_FSTAT,
    SYS_GETDENTS, SYS_CHDIR, SYS_GETCWD, SYS_MKDIR, SYS_RMDIR, SYS_RENAME,
    SYS_SIGACTION, SYS_BRK, SYS_MMAP, SYS_MUNMAP, SYS_SYNC,
};

int main(void) {
    vfs_init();
    process_init();
    struct process* process = process_create("fuzz");
    if (!process) return __LINE__;
    process->user_mode = true;
    process_set_current(process);
    syscall_init();

    for (int iteration = 0; iteration < 30000; iteration++) {
        int number = g_fuzzable[random_value() %
            (sizeof(g_fuzzable) / sizeof(g_fuzzable[0]))];
        long result = syscall_dispatch(number, adversarial_argument(),
                                       adversarial_argument(),
                                       adversarial_argument(),
                                       adversarial_argument(),
                                       adversarial_argument(),
                                       adversarial_argument());
        (void)result;
    }
    return 0;
}
