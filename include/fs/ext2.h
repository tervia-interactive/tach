/*
 * fs/ext2.h - ext2 (rev 0/1) read-only driver
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Camadas:
 *   1. Volume/inodes/diretorios sobre um `struct blkdev` (ext2_mount,
 *      ext2_lookup, ext2_read, ext2_readdir). Nao depende do VFS.
 *   2. Adaptador para `struct vnode` (ext2_vnode_open). A integracao com a
 *      tabela de montagem do VFS fica em ext2_vfs_mount.
 *
 * Somente leitura: arquivos regulares e diretorios. Escrita devolve -EROFS.
 * Sem links simbolicos (ext2_vnode_open devolve -ENOTSUP).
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
 * duplo e 1 triplo. */
struct ext2_inode {
    uint32_t ino;
    uint16_t mode;
    uint16_t links;
    uint64_t size;
    uint32_t blocks[15];
};

/* Entrada de diretorio. `mode` e o modo do inode apontado (necessario para
 * saber o tipo: em rev 0 a entrada nao guarda o tipo). */
struct ext2_dirent {
    uint32_t ino;
    uint16_t mode;
    char name[EXT2_NAME_MAX + 1];
};

/* ------------------------------------------------------------- volume */
/* Valida o superbloco (offset 1024), os descritores de grupo e o inode
 * raiz. -ENOEXEC se nao for ext2, -EINVAL para geometria invalida,
 * -ENOTSUP para recursos nao suportados, -EIO para estruturas corrompidas. */
int ext2_mount(struct blkdev* dev, struct ext2_vol** out);
/* -EBUSY enquanto houver vnodes abertos; senao libera o volume. */
int ext2_unmount(struct ext2_vol* vol);
/* Somente leitura: nada a gravar. 0 ou -EINVAL. */
int ext2_sync(struct ext2_vol* vol);

/* ------------------------------------------------- arquivos/diretorios */
/* `path` e relativo a raiz do volume ("a/b" ou "/a/b"); "" e "/" = raiz.
 * "." e ".." sao aceitos. -ENOENT, -ENOTDIR, -ENAMETOOLONG, -EIO (corrompido)
 * ou erro de bloco. */
int ext2_lookup(struct ext2_vol* vol, const char* path, struct ext2_inode* out);
/* Le ate `count` bytes a partir de `offset`. Devolve bytes lidos (0 no fim do
 * arquivo) ou -errno; leitura parcial devolve a contagem parcial. */
ssize_t ext2_read(struct ext2_vol* vol, const struct ext2_inode* inode,
                  uint64_t offset, void* buf, size_t count);
/* Entrada `index` (0,1,...) de um diretorio; "." e ".." nao sao listados.
 * 1 = preenchida, 0 = fim, -errno em erro. */
int ext2_readdir(struct ext2_vol* vol, const struct ext2_inode* dir,
                 size_t index, struct ext2_dirent* out);

/* ---------------------------------------------------- adaptador vnode */
/* Abre `path` (relativo a raiz do volume). Escrita/O_TRUNC/O_CREAT de arquivo
 * inexistente devolvem -EROFS (diretorio com escrita: -EISDIR). O vnode e
 * alocado no heap e liberado pelo hook `release` quando o contador de
 * descritores chega a zero (open conta 1; `dup` soma; `release` subtrai). */
struct vnode* ext2_vnode_open(struct ext2_vol* vol, const char* path,
                              int flags, int* error);

/* Monta `dev` (ext2) em `mount_path` na tabela de montagem do VFS. */
int ext2_vfs_mount(struct blkdev* dev, const char* mount_path);

#endif /* _FS_EXT2_H */
