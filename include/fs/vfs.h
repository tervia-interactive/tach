/*
 * fs/vfs.h - Virtual File System (inodes, dentries, file ops)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _FS_VFS_H
#define _FS_VFS_H

#include <kernel/types.h>
#include <fs/stat.h>

struct dirent {
    uint32_t d_ino;
    uint32_t d_off;
    uint16_t d_reclen;
    uint8_t d_type;
    char d_name[256];
};

#define VNODE_FILE  1
#define VNODE_DIR   2
#define VNODE_LINK  3
#define VNODE_CHAR  4
#define VNODE_BLOCK 5
#define VNODE_PIPE  6

/* Readiness bits returned by vfs_poll() / the vnode `poll` hook. */
#define VFS_POLLIN  0x01
#define VFS_POLLOUT 0x02
#define VFS_POLLHUP 0x04

#define O_RDONLY 0x0000
#define O_WRONLY 0x0001
#define O_RDWR   0x0002
#define O_ACCMODE 0x0003
#define O_CREAT  0x0200
#define O_TRUNC  0x0400
#define O_APPEND 0x0008

struct vnode {
    int type;
    char* name;
    struct vnode* parent;
    void* data;
    struct vnode_ops* ops;
    size_t refcount;
    size_t size;
    /* Metadados dono/modo (initrd/tar): 0 = usar os defaults do VFS.
     * uid/gid alimentam o setuid-bit do execve (TACH_S_ISUID). */
    uint32_t owner_uid;
    uint32_t owner_gid;
    uint32_t mode_bits;     /* permissões (0777) | TACH_S_ISUID | TACH_S_ISGID */
    char path[128];
};

struct vnode_ops {
    int (*open)(struct vnode* vn, int flags);
    int (*close)(struct vnode* vn);
    ssize_t (*read)(struct vnode* vn, void* buf, size_t count, int64_t offset);
    ssize_t (*write)(struct vnode* vn, const void* buf, size_t count, int64_t offset);
    int (*readdir)(struct vnode* vn, struct dirent* entry);
    /* Optional per-descriptor hooks, called by the fd layer (fd.c): `dup`
     * once for every extra descriptor slot referencing the vnode (dup, dup2,
     * fork) and `release` once for every slot that is dropped (close, exit).
     * Anonymous pipes use them to count open read/write ends. */
    void (*dup)(struct vnode* vn);
    void (*release)(struct vnode* vn);
    /* Opcional: entrada `index` do diretorio (FS montados; vfs_readdir usa
     * isto antes do caminho por strings). 1 = preenchida, 0 = fim, -errno. */
    int (*readdir_at)(struct vnode* vn, size_t index, struct dirent* entry);
    /* Opcional: readiness mask (VFS_POLL*). Used by kqueue. */
    int (*poll)(struct vnode* vn);
};

/* Operacoes de um sistema de arquivos montado em /algum/diretorio. Os
 * caminhos recebidos sao relativos a raiz do FS ("/" = a propria raiz).
 * Ponteiros NULL => -ENOTSUP. (Por montagem, e nao por vnode, porque o VFS
 * ainda e baseado em caminhos.) */
struct vfs_fsops {
    struct vnode* (*open)(void* fs, const char* rel, int flags, int* error);
    int (*unlink)(void* fs, const char* rel);
    int (*mkdir)(void* fs, const char* rel);
    int (*rmdir)(void* fs, const char* rel);
    int (*rename)(void* fs, const char* old_rel, const char* new_rel);
    int (*sync)(void* fs);
    int (*unmount)(void* fs);       /* -EBUSY se houver arquivos abertos */
};

void vfs_init(void);
struct vnode* vfs_root(void);
int vfs_mount(const char* path, struct vnode* root);
struct vnode* vfs_open(const char* path, int flags);
/* Como vfs_open, mas grava em *error o -errno da falha (ENOENT, ENOSPC...). */
struct vnode* vfs_open_err(const char* path, int flags, int* error);
int vfs_unlink(const char* path);

/* Tabela de montagem (8 entradas). `path` absoluto, normalizado, diferente de
 * "/" e com ate 63 bytes. Roteamento por MAIOR PREFIXO com fronteira de
 * componente (/mnt nao casa /mntx), antes de /tmp e /proc. */
int vfs_mount_fs(const char* path, const struct vfs_fsops* ops, void* fs);
/* sync + unmount do FS; -EBUSY se houver arquivo aberto; -EINVAL se `path`
 * nao for exatamente um ponto de montagem. */
int vfs_umount(const char* path);
/* Caminho do index-esimo ponto de montagem em uso; NULL ao fim da lista. */
const char* vfs_mount_path(size_t index);
int vfs_mkdir(const char* path);
int vfs_rmdir(const char* path);
/* -EXDEV entre montagens diferentes. */
int vfs_rename(const char* old_path, const char* new_path);
int vfs_sync(void);             /* sync de todas as montagens */

/* Diretorios: /, /dev, /proc, /proc/self e qualquer prefixo de arquivo do
 * initrd (/bin, /sbin...) existem de verdade; /tmp e tratado pelo tmpfs. */

/* Normaliza IN PLACE um caminho absoluto: colapsa "//", remove "." e a barra
 * final, resolve ".." (a raiz e seu proprio pai). O resultado nunca e maior
 * que a entrada. -EINVAL se `path` nao comecar com '/'. */
int vfs_normalize_path(char* path);

/* Monta em `out` o caminho absoluto e normalizado de `path`, relativo a `cwd`
 * (NULL ou invalido = "/"). `out` nao pode se sobrepor a `path`. -ENOENT para
 * caminho vazio, -ENAMETOOLONG se nao couber em `capacity`. */
int vfs_resolve_path(const char* cwd, const char* path, char* out,
                     size_t capacity);

/* Devolve em *entry a entrada de numero `index` (0, 1, 2...) do diretorio.
 * 1 = entrada preenchida, 0 = fim do diretorio, -errno em erro
 * (-ENOTDIR se `dir` nao for um diretorio). d_type recebe VNODE_*. */
int vfs_readdir(struct vnode* dir, size_t index, struct dirent* entry);

/* Metadados de um vnode ja aberto / de um caminho absoluto normalizado. */
int vfs_stat_vnode(struct vnode* vnode, struct tach_stat* info);
int vfs_stat(const char* path, struct tach_stat* info);

/* Desfaz um vfs_open_err que nao virou descritor (fecha e chama o hook
 * `release`, como close() faz para um descritor). */
void vfs_release(struct vnode* vnode);
int vfs_close(struct vnode* vn);
ssize_t vfs_read(struct vnode* vn, void* buf, size_t count, int64_t offset);
ssize_t vfs_write(struct vnode* vn, const void* buf, size_t count, int64_t offset);
/* Readiness of a vnode as a VFS_POLL* mask (VFS_POLLHUP for NULL). */
int vfs_poll(struct vnode* vnode);
struct vnode* vfs_console(void);
int vfs_register_memfile(const char* path, const void* data, size_t size);
/* Like vfs_register_memfile, but owns a heap copy of `data`: the caller's
 * buffer (bootloader/initrd memory) may be reused afterwards. */
int vfs_register_memfile_copy(const char* path, const void* data, size_t size);
/* Like vfs_register_memfile_copy, but records owner/mode from the archive
 * header: stat reports them and execve honors TACH_S_ISUID/TACH_S_ISGID. */
int vfs_register_memfile_meta(const char* path, const void* data, size_t size,
                              uint32_t uid, uint32_t gid, uint32_t mode);
int vfs_read_file(const char* path, const void** data, size_t* size);

#endif /* _FS_VFS_H */
