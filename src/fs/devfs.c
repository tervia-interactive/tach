/*
 * fs/devfs.c - Device filesystem (/dev)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * A small registry of device vnodes. The VFS asks devfs_lookup() before
 * falling back to disks, tmpfs, procfs or initrd files, and the /dev
 * directory listing is derived from the same registry.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/spinlock.h>
#include <fs/devfs.h>

#define DEVFS_MAX_DEVICES 32
#define DEVFS_PREFIX "/dev/"
#define DEVFS_PREFIX_LENGTH 5

struct devfs_entry {
    struct vnode vnode;
    bool used;
};

static struct devfs_entry g_devices[DEVFS_MAX_DEVICES];
static size_t g_device_count;
static spinlock_t g_devfs_lock;
static bool g_devfs_initialized;

void devfs_init(void) {
    /* Idempotent: a second call must not wipe the device nodes registered by
     * the VFS (that removed /dev/console and left userspace without stdio). */
    if (g_devfs_initialized) return;
    g_devfs_initialized = true;
    spinlock_init(&g_devfs_lock);
    memset(g_devices, 0, sizeof(g_devices));
    g_device_count = 0;
}

static struct devfs_entry* devfs_alloc_locked(const char* name) {
    if (!name || !*name) return NULL;
    size_t length = strlen(name);
    if (length + DEVFS_PREFIX_LENGTH >= sizeof(g_devices[0].vnode.path))
        return NULL;
    for (size_t i = 0; i < g_device_count; i++) {
        if (strcmp(g_devices[i].vnode.name, name) == 0)
            return &g_devices[i];
    }
    if (g_device_count >= DEVFS_MAX_DEVICES) return NULL;
    struct devfs_entry* entry = &g_devices[g_device_count++];
    memset(entry, 0, sizeof(*entry));
    entry->used = true;
    memcpy(entry->vnode.path, DEVFS_PREFIX, DEVFS_PREFIX_LENGTH);
    memcpy(entry->vnode.path + DEVFS_PREFIX_LENGTH, name, length + 1);
    entry->vnode.name = entry->vnode.path + DEVFS_PREFIX_LENGTH;
    entry->vnode.refcount = 1;
    return entry;
}

struct vnode* devfs_create_device(const char* name, int type, void* data) {
    spinlock_lock(&g_devfs_lock);
    struct devfs_entry* entry = devfs_alloc_locked(name);
    if (entry) {
        entry->vnode.type = type;
        entry->vnode.data = data;
    }
    spinlock_unlock(&g_devfs_lock);
    return entry ? &entry->vnode : NULL;
}

int devfs_register_device(const char* name, struct vnode_ops* ops) {
    spinlock_lock(&g_devfs_lock);
    struct devfs_entry* entry = devfs_alloc_locked(name);
    if (entry) {
        entry->vnode.type = VNODE_CHAR;
        entry->vnode.ops = ops;
    }
    spinlock_unlock(&g_devfs_lock);
    return entry ? 0 : -ENOSPC;
}

struct vnode* devfs_lookup(const char* path) {
    if (!path || strncmp(path, DEVFS_PREFIX, DEVFS_PREFIX_LENGTH) != 0)
        return NULL;
    const char* name = path + DEVFS_PREFIX_LENGTH;
    if (!*name) return NULL; /* nested names like input/event0 are allowed */
    spinlock_lock(&g_devfs_lock);
    struct vnode* result = NULL;
    for (size_t i = 0; i < g_device_count; i++) {
        if (!g_devices[i].used) continue;
        if (strcmp(g_devices[i].vnode.name, name) != 0) continue;
        result = &g_devices[i].vnode;
        break;
    }
    spinlock_unlock(&g_devfs_lock);
    return result;
}

size_t devfs_count(void) {
    spinlock_lock(&g_devfs_lock);
    size_t count = g_device_count;
    spinlock_unlock(&g_devfs_lock);
    return count;
}

const char* devfs_path(size_t index) {
    spinlock_lock(&g_devfs_lock);
    const char* path = NULL;
    if (index < g_device_count && g_devices[index].used)
        path = g_devices[index].vnode.path;
    spinlock_unlock(&g_devfs_lock);
    return path;
}
