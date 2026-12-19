/*
 * tests/host/tachfs_tools.c
 * Host mkfs/fsck for tachfs images.
 *
 *   tachfs-tools mkfs <image> <blocks>
 *   tachfs-tools fsck <image>
 */
#include <fs/tachfs.h>
#include <kernel/string.h>
#include <kernel/types.h>
#include <stdarg.h>

/* Host libc types conflict with kernel/types.h (uid_t, time_t, ...), so
 * the C library declarations used here are written by hand. */
typedef struct _IO_FILE FILE;
extern FILE* fopen(const char*, const char*);
extern int fclose(FILE*);
extern int fseek(FILE*, long, int);
extern size_t fread(void*, size_t, size_t, FILE*);
extern size_t fwrite(const void*, size_t, size_t, FILE*);
extern int printf(const char*, ...);
extern int atoi(const char*);

#define SEEK_SET 0

struct file_io {
    FILE* file;
};

static int file_read(void* context, uint64_t block, void* buffer) {
    FILE* file = ((struct file_io*)context)->file;
    if (fseek(file, (long)(block * TACHFS_BLOCK_SIZE), SEEK_SET) != 0)
        return -1;
    return fread(buffer, 1, TACHFS_BLOCK_SIZE, file) == TACHFS_BLOCK_SIZE
        ? 0 : -1;
}

static int file_write(void* context, uint64_t block, const void* buffer) {
    FILE* file = ((struct file_io*)context)->file;
    if (fseek(file, (long)(block * TACHFS_BLOCK_SIZE), SEEK_SET) != 0)
        return -1;
    return fwrite(buffer, 1, TACHFS_BLOCK_SIZE, file) == TACHFS_BLOCK_SIZE
        ? 0 : -1;
}

int main(int argc, char** argv) {
    if (argc < 3) {
        printf("usage: tachfs-tools mkfs <image> <blocks> | fsck <image>\n");
        return 2;
    }
    FILE* file = fopen(argv[2], "r+b");
    if (!file) file = fopen(argv[2], "w+b");
    if (!file) {
        printf("tachfs-tools: cannot open %s\n", argv[2]);
        return 2;
    }
    struct file_io context = {file};
    struct tachfs_io io = {&context, file_read, file_write};
    int result;
    if (strcmp(argv[1], "mkfs") == 0) {
        if (argc < 4) {
            fclose(file);
            printf("tachfs-tools: mkfs needs a block count\n");
            return 2;
        }
        result = tachfs_mkfs(&io, (uint32_t)atoi(argv[3]));
    } else if (strcmp(argv[1], "fsck") == 0) {
        result = tachfs_fsck(&io, 0);
    } else {
        fclose(file);
        printf("tachfs-tools: unknown command %s\n", argv[1]);
        return 2;
    }
    fclose(file);
    printf("tachfs-tools %s: %s (%d)\n", argv[1],
           result == 0 ? "ok" : "failed", result);
    return result == 0 ? 0 : 1;
}
