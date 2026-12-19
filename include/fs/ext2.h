/*
 * fs/ext2.h - ext2 (rev 0/1) driver, read and write
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Camadas:
 *   1. Volume/inodes/diretorios sobre um `struct blkdev` (ext2_mount,
 *      ext2_lookup, ext2_read, ext2_readdir). Nao depende do VFS.
 *   2. Adaptador para `struct vnode` (ext2_vnode_open). A integracao com a
 *      tabela de montagem do VFS fica em ext2_vfs_mount.
 *
 * Escrita completa: criacao/remocao de arquivos e diretorios, rename,
 * symlink (rapido e lento), truncate, alocacao de blocos (bitmap, por
 * grupo, com preferencia pelo grupo do inode) e de inodes, indirecao
 * simples/dupla/tripla, contadores do superbloco e dos descritores de
 * grupo, i_blocks em setores de 512 bytes, dtime e permissoes
 * dono/grupo/outros validadas contra o processo corrente.
 */
#ifndef _FS_EXT2_H
#define _FS_EXT2_H

#include <kernel/types.h>
#include <drivers/block/blk.h>
#include <fs/vfs.h>

#define EXT2_NAME_MAX 255

struct ext2_vol;                    /* opaco */

/* Inode em memoria. `size` cobre i_size (e i_size_high em arquivos
 * regulares). `blocks` e i_block[15]: 12 diretos, 1 indireto simples, 1
 * duplo e 1 triplo. `sectors512` espelha i_blocks (setores de 512 bytes) e
 * uid/gid espelham i_uid/i_gid. */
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

/* Entrada de diretorio. `mode` e o modo do inode apontado (necessario para
 * saber o tipo: em rev 0 a entrada nao guarda o tipo). */
struct ext2_dirent {
    uint32_t ino;
    uint16_t mode;
    char name[EXT2_NAME_MAX + 1];
};

/* ------------------------------------------------------------- volume */
int ext2_mount(struct blkdev* dev, struct ext2_vol** out);
int ext2_unmount(struct ext2_vol* vol);
/* Flush do cache de setores do dispositivo. */
int ext2_sync(struct ext2_vol* vol);

/* ------------------------------------------------- arquivos/diretorios */
int ext2_lookup(struct ext2_vol* vol, const char* path, struct ext2_inode* out);
ssize_t ext2_read(struct ext2_vol* vol, const struct ext2_inode* inode,
                  uint64_t offset, void* buf, size_t count);
/* Escreve `count` bytes em `offset`, alocando blocos (diretos e indiretos
 * ate o triplo) conforme necessario; arquivos esparsoos continuam esparsoos
 * (buracos leem zero). Atualiza size e i_blocks. -ENOSPC sem blocos. */
ssize_t ext2_write(struct ext2_vol* vol, struct ext2_inode* inode,
                   uint64_t offset, const void* buf, size_t count);
/* Muda o tamanho: encolher libera blocos de dados e indiretos; crescer so
 * move o EOF (buraco). */
int ext2_truncate(struct ext2_vol* vol, struct ext2_inode* inode,
                  uint64_t new_size);
int ext2_readdir(struct ext2_vol* vol, const struct ext2_inode* dir,
                 size_t index, struct ext2_dirent* out);

/* ------------------------------------------------ operacoes de diretorio */
/* `path` relativo a raiz. Cria arquivo vazio (0644 & ~umask do processo).
 * `out` opcional recebe o inode criado. */
int ext2_create(struct ext2_vol* vol, const char* path,
                struct ext2_inode* out);
int ext2_mkdir(struct ext2_vol* vol, const char* path);   /* 0755 */
int ext2_rmdir(struct ext2_vol* vol, const char* path);   /* -ENOTEMPTY */
int ext2_unlink(struct ext2_vol* vol, const char* path);  /* -EISDIR p/ dir */
/* Rename/move; destino existente e substituido (arquivo por arquivo,
 * diretorio vazio por diretorio). -EINVAL mover dir para dentro de si. */
int ext2_rename(struct ext2_vol* vol, const char* old_path,
                const char* new_path);
/* Cria symlink; alvos <= 60 bytes usam symlink rapido (inline). */
int ext2_symlink(struct ext2_vol* vol, const char* path, const char* target);
/* Le o alvo do symlink para `buf`; devolve o tamanho (sem NUL) ou -errno. */
int ext2_readlink(struct ext2_vol* vol, const char* path, char* buf,
                  size_t size);

/* --------------------------------------------------------- metadados */
int ext2_chmod(struct ext2_vol* vol, const char* path, uint16_t mode);
int ext2_chown(struct ext2_vol* vol, const char* path, uint16_t uid,
               uint16_t gid);
/* Permissao (r=4, w=2, x=1) do processo corrente sobre o inode: 1 permite. */
int ext2_permitted(const struct ext2_inode* inode, int want);

/* ---------------------------------------------------- adaptador vnode */
struct vnode* ext2_vnode_open(struct ext2_vol* vol, const char* path,
                              int flags, int* error);

int ext2_vfs_mount(struct blkdev* dev, const char* mount_path);

#endif /* _FS_EXT2_H */
