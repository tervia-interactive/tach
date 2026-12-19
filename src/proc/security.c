/*
 * proc/security.c - Users, permissions, and security
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <proc/process.h>
#include <fs/vfs.h>

#define PERM_READ     4
#define PERM_WRITE    2
#define PERM_EXEC     1

int security_check_permission(uint32_t mode, uid_t file_uid, gid_t file_gid,
                              int want) {
    struct process* current = process_get_current();
    if (!current || current->uid == 0) return 1;
    int shift;
    if (current->uid == file_uid) shift = 6;
    else if (current->gid == file_gid) shift = 3;
    else shift = 0;
    return ((mode >> shift) & want) == want;
}

int security_chmod(const char* path, uint16_t mode) {
    if (!path) return -EINVAL;
    struct process* current = process_get_current();
    struct tach_stat st;
    if (vfs_stat(path, &st) < 0) return -ENOENT;
    if (current && current->uid != 0 && current->uid != (uid_t)st.st_uid)
        return -EPERM;
    return 0;
}

int security_chown(const char* path, uid_t uid, gid_t gid) {
    if (!path) return -EINVAL;
    struct process* current = process_get_current();
    if (!current || current->uid != 0) return -EPERM;
    (void)uid; (void)gid;
    return 0;
}

int security_setuid(uid_t uid) {
    struct process* current = process_get_current();
    if (!current) return -ESRCH;
    if (current->uid == 0) {
        current->uid = uid;
        return 0;
    }
    if (uid != current->uid) return -EPERM;
    return 0;
}

int security_setgid(gid_t gid) {
    struct process* current = process_get_current();
    if (!current) return -ESRCH;
    if (current->uid == 0 || gid == current->gid) {
        current->gid = gid;
        return 0;
    }
    return -EPERM;
}

uintptr_t security_aslr_base(uintptr_t original) {
    extern uint64_t hal_timer_get_ticks(void);
    uint64_t tick = hal_timer_get_ticks();
    uint32_t entropy = (uint32_t)(tick ^ (tick >> 32));
    entropy = (entropy & 0xFFF) << 12;
    return original + entropy;
}

int security_validate_user_ptr(const void* ptr, size_t size, int write) {
    (void)write;
    if (!ptr) return -EFAULT;
    uintptr_t addr = (uintptr_t)ptr;
    if (addr < 0x1000) return -EFAULT;
    if (addr + size > 0x0000800000000000ULL) return -EFAULT;
    return 0;
}
