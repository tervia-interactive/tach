/*
 * fs/devfs.h - Device filesystem (/dev)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _FS_DEVFS_H
#define _FS_DEVFS_H

#include <fs/vfs.h>

void devfs_init(void);
/* Create (or update) a device node. Returns NULL when the registry is full
 * or the name is invalid/too long. */
struct vnode* devfs_create_device(const char* name, int type, void* data);
/* Register a character device backed by `ops`. 0 or -ENOSPC. */
int devfs_register_device(const char* name, struct vnode_ops* ops);
/* "/dev/<name>" -> vnode, or NULL if it is not a registered device. */
struct vnode* devfs_lookup(const char* path);
/* Registry listing, used by the VFS to derive the /dev directory. */
size_t devfs_count(void);
const char* devfs_path(size_t index);

#endif /* _FS_DEVFS_H */
