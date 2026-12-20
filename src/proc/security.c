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
    if (!current || current->euid == 0) return 1;
    int shift;
    /* Identidade efetiva: um binario setuid-root (su/sudo) age como root
     * mesmo chamado por um usuario comum (o uid real fica para o 'id'). */
    if (current->euid == file_uid) shift = 6;
    else if (current->egid == file_gid) shift = 3;
    else shift = 0;
    return ((mode >> shift) & (uint32_t)want) == (uint32_t)want;
}

int security_chmod(const char* path, uint16_t mode) {
    (void)mode;                     /* o vfs aplica o modo; aqui so autoriza */
    if (!path) return -EINVAL;
    struct process* current = process_get_current();
    struct tach_stat st;
    if (vfs_stat(path, &st) < 0) return -ENOENT;
    if (current && current->euid != 0 &&
        current->euid != (uid_t)st.st_uid && current->uid != (uid_t)st.st_uid)
        return -EPERM;
    return 0;
}

int security_chown(const char* path, uid_t uid, gid_t gid) {
    if (!path) return -EINVAL;
    struct process* current = process_get_current();
    if (!current || current->euid != 0) return -EPERM;
    (void)uid; (void)gid;
    return 0;
}

int security_setuid(uid_t uid) {
    struct process* current = process_get_current();
    if (!current) return -ESRCH;
    /* uid EFETIVO root (login, ou binario setuid-root): adota qualquer
     * identidade — e' assim que su/sudo viram root depois da senha. */
    if (current->euid == 0) {
        current->uid = uid;
        current->euid = uid;
        return 0;
    }
    /* processo comum: so pode devolver o euid ao proprio uid real. */
    if (uid == current->uid) {
        current->euid = uid;
        return 0;
    }
    return -EPERM;
}

int security_setgid(gid_t gid) {
    struct process* current = process_get_current();
    if (!current) return -ESRCH;
    /* espelho de security_setuid com gid/egid. */
    if (current->euid == 0) {
        current->gid = gid;
        current->egid = gid;
        return 0;
    }
    if (gid == current->gid || gid == current->egid) {
        current->egid = gid;
        return 0;
    }
    return -EPERM;
}

uintptr_t security_aslr_base(uintptr_t original) {
    extern uint64_t hal_timer_get_ticks(void);
    uint64_t tick = hal_timer_get_ticks();
    /* Mistura simples (xorshift nos bits do timer) e' suficiente para
     * um hobby-OS sem RNG de hardware: 14 bits de entropia, alinhados
     * a pagina, dao ate 64 MiB de deslocamento. */
    uint32_t entropy = (uint32_t)(tick ^ (tick >> 17));
    entropy ^= entropy >> 7;
    entropy ^= entropy << 3;
    return original + ((uintptr_t)(entropy & 0x3FFFu) << 12);
}

int security_validate_user_ptr(const void* ptr, size_t size, int write) {
    (void)write;
    if (!ptr) return -EFAULT;
    uintptr_t addr = (uintptr_t)ptr;
    if (addr < 0x1000) return -EFAULT;
    if (addr + size > 0x0000800000000000ULL) return -EFAULT;
    return 0;
}
