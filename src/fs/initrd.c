/* tach - Read-only USTAR initrd importer. */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <fs/initrd.h>
#include <fs/vfs.h>
#ifndef TACH_HOST_TEST
#include <kernel/klog.h>
#endif

struct tar_header {
    char name[100], mode[8], uid[8], gid[8], size[12], mtime[12];
    char checksum[8], type, linkname[100], magic[6], version[2];
    char owner[32], group[32], major[8], minor[8], prefix[155], padding[12];
} __attribute__((packed));

static size_t parse_octal(const char* text, size_t length) {
    size_t value = 0;
    for (size_t i = 0; i < length; i++) {
        if (text[i] == '\0' || text[i] == ' ') break;
        if (text[i] < '0' || text[i] > '7') return 0;
        value = (value << 3) + (size_t)(text[i] - '0');
    }
    return value;
}

static bool zero_block(const uint8_t* block) {
    for (size_t i = 0; i < 512; i++) if (block[i]) return false;
    return true;
}

static size_t bounded_length(const char* text, size_t limit) {
    size_t length = 0;
    while (length < limit && text[length]) length++;
    return length;
}

int initrd_parse(void* address, size_t archive_size) {
    if (!address || archive_size < 512) return -EINVAL;
    uint8_t* cursor = (uint8_t*)address;
    size_t imported = 0;
    for (size_t scanned = 0; scanned + 512 <= archive_size;) {
        if (zero_block(cursor)) break;
        struct tar_header* header = (struct tar_header*)cursor;
        if (memcmp(header->magic, "ustar", 5) != 0) return -ENOEXEC;
        size_t size = parse_octal(header->size, sizeof(header->size));
        char path[128];
        memset(path, 0, sizeof(path));
        size_t position = 0;
        path[position++] = '/';
        if (header->prefix[0]) {
            size_t prefix = bounded_length(header->prefix, sizeof(header->prefix));
            if (position + prefix + 1 >= sizeof(path)) return -ENAMETOOLONG;
            memcpy(path + position, header->prefix, prefix);
            position += prefix;
            path[position++] = '/';
        }
        size_t name = bounded_length(header->name, sizeof(header->name));
        if (position + name >= sizeof(path)) return -ENAMETOOLONG;
        memcpy(path + position, header->name, name);
        /* Validate the whole member (header + padded data) before importing:
         * a truncated archive must not register a memfile that points past
         * the end of the module. */
        size_t advance = 512 + ((size + 511) & ~(size_t)511);
        if (advance < size || advance > archive_size - scanned) {
            return -ENOEXEC;
        }
        if ((header->type == '0' || header->type == '\0') && size) {
#ifndef TACH_HOST_TEST
            /* Every /bin and /sbin payload is an ELF executable. Flag one
             * that is already corrupt at import time (truncated module or
             * overlapping bootloader memory) instead of failing much later
             * in execve with an opaque -ENOEXEC. */
            const uint8_t* bytes = cursor + 512;
            if (size >= 4 &&
                (strncmp(path, "/bin/", 5) == 0 ||
                 strncmp(path, "/sbin/", 6) == 0) &&
                !(bytes[0] == 0x7f && bytes[1] == 'E' &&
                  bytes[2] == 'L' && bytes[3] == 'F')) {
                klog_warn("initrd", "%s is not an ELF file at import (%u bytes)",
                          path, (unsigned)size);
            }
#endif
            /* Copy: the VFS keeps these files for the whole boot, so it must
             * not depend on bootloader-provided memory staying untouched.
             * The header's mode/uid/gid ride along: stat reports them and
             * execve honors the setuid bit (su/sudo depend on it). */
            uint32_t mode = (uint32_t)parse_octal(header->mode,
                                                  sizeof(header->mode));
            uint32_t uid = (uint32_t)parse_octal(header->uid,
                                                 sizeof(header->uid));
            uint32_t gid = (uint32_t)parse_octal(header->gid,
                                                 sizeof(header->gid));
            int result = vfs_register_memfile_meta(path, cursor + 512, size,
                                                   uid, gid, mode);
            if (result < 0) return result;
            imported++;
        }
        cursor += advance;
        scanned += advance;
    }
    return (int)imported;
}
