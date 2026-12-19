/*
 * fs/ext2.h - ext2 (rev 0/1) driver, read and write
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Escrita completa: alocacao de blocos e inodes (bitmaps, round-robin entre
 * grupos), i_blocks em setores de 512 bytes, dtime em inodes deletados,
 * contadores do superbloco e dos descritores de grupo, entradas de
 * diretorio com split/coalesce de rec_len, symlinks rapidos (inline) e
 * lentos, truncate com poda recursiva dos blocos indiretos e permissoes
 * dono/grupo/outros.
 */
#ifndef _FS_EXT2_H
#define _FS_EXT2_H

#include <kernel/types.h>
#include <drivers/block/blk.h>
#include <fs/vfs.h>

#define EXT2_NAME_MAX 255

struct ext2_vol;

struct ext2_inode {
    uint32_t ino;
    uint16_t mode;
    uint16_t links;
    uint64_t size;
    uint32_t blocks[15];
    uint16_t uid;
    uint16_t gid;
    uint32_t sectors512;
};

struct ext2_dirent {
    uint32_t ino;
    uint16_t mode;
    char name[EXT2_NAME_MAX + 1];
};

int ext2_mount(struct blkdev* dev, struct ext2_vol** out);
int ext2_unmount(struct ext2_vol* vol);
int ext2_sync(struct ext2_vol* vol);

int ext2_lookup(struct ext2_vol* vol, const char* path, struct ext2_inode* out);
ssize_t ext2_read(struct ext2_vol* vol, const struct ext2_inode* inode,
                  uint64_t offset, void* buf, size_t count);
ssize_t ext2_write(struct ext2_vol* vol, struct ext2_inode* inode,
                   uint64_t offset, const void* buf, size_t count);
int ext2_truncate(struct ext2_vol* vol, struct ext2_inode* inode,
                  uint64_t new_size);
int ext2_readdir(struct ext2_vol* vol, const struct ext2_inode* dir,
                 size_t index, struct ext2_dirent* out);

int ext2_create(struct ext2_vol* vol, const char* path,
                struct ext2_inode* out);
int ext2_mkdir(struct ext2_vol* vol, const char* path);
int ext2_rmdir(struct ext2_vol* vol, const char* path);
int ext2_unlink(struct ext2_vol* vol, const char* path);
int ext2_rename(struct ext2_vol* vol, const char* old_path,
                const char* new_path);
int ext2_symlink(struct ext2_vol* vol, const char* path, const char* target);
int ext2_readlink(struct ext2_vol* vol, const char* path, char* buf,
                  size_t size);

int ext2_chmod(struct ext2_vol* vol, const char* path, uint16_t mode);
int ext2_chown(struct ext2_vol* vol, const char* path, uint16_t uid,
               uint16_t gid);
int ext2_permitted(const struct ext2_inode* inode, int want);
void ext2_set_identity_provider(void (*fn)(uid_t* uid, gid_t* gid));

struct vnode* ext2_vnode_open(struct ext2_vol* vol, const char* path,
                              int flags, int* error);

int ext2_vfs_mount(struct blkdev* dev, const char* mount_path);

#endif /* _FS_EXT2_H */
