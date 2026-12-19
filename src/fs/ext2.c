/*
 * fs/ext2.c - ext2 (rev 0/1) driver, read and write
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Leitura: como antes (validacao agressiva de blocos/inodes contra o
 * tamanho do FS). Escrita: bitmaps de blocos e inodes com round-robin entre
 * grupos (preferindo o grupo do inode), contadores do superbloco e dos
 * descritores de grupo, i_blocks em setores de 512 bytes, dtime na liberacao
 * de inodes, entradas de diretorio com split/coalesce de rec_len e
 * FILETYPE quando o FS tem o recurso.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/spinlock.h>
#include <kernel/klog.h>
#include <mm/kheap.h>
#include <fs/ext2.h>

#define EXT2_ROOT_INO       2u
#define EXT2_SUPER_MAGIC    0xEF53u
#define EXT2_SUPER_OFFSET   1024u
#define EXT2_GD_SIZE        32u
#define EXT2_INODE_CORE     128u

#define EXT2_S_IFMT         0xF000u
#define EXT2_S_IFDIR        0x4000u
#define EXT2_S_IFREG        0x8000u
#define EXT2_S_IFLNK        0xA000u
#define EXT2_S_IFCHR        0x2000u

#define EXT2_GOOD_OLD_REV   0u
#define EXT2_DYNAMIC_REV    1u
#define EXT2_GOOD_OLD_INODE_SIZE 128u
#define EXT2_GOOD_OLD_FIRST_INO  11u

#define EXT2_FEATURE_INCOMPAT_FILETYPE  0x0002u
#define EXT2_FEATURE_INCOMPAT_FLEX_BG   0x0200u
#define EXT2_FEATURE_RO_COMPAT_LARGE_FILE 0x0002u
#define EXT2_FEATURE_RO_COMPAT_BIGALLOC   0x0200u

#define EXT2_DIRENT_MIN     8u

struct ext2_vnode {
    struct vnode vn;
    struct ext2_inode inode;
    struct ext2_vol* vol;
    size_t opens;
    struct ext2_vnode* next;
};

struct ext2_vol {
    struct blkdev* dev;
    uint32_t block_size;
    uint32_t blocks_count;
    uint32_t inodes_count;
    uint32_t blocks_per_group;
    uint32_t inodes_per_group;
    uint32_t first_data_block;
    uint32_t groups;
    uint32_t inode_size;
    uint32_t first_ino;
    uint32_t rev;
    uint32_t incompat;
    uint32_t ro_compat;
    uint64_t gd_offset;
    uint32_t alloc_group;        /* round-robin hint (protected by lock) */
    size_t open_nodes;
    struct ext2_vnode* open_list;
    spinlock_t lock;
};

/* --------------------------------------------------------------- helpers */

static uint16_t le16(const uint8_t* p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8));
}

static uint32_t le32(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static void put16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static uint64_t fs_bytes(const struct ext2_vol* vol) {
    return (uint64_t)vol->blocks_count * vol->block_size;
}

static int read_block(const struct ext2_vol* vol, uint32_t block, void* buf) {
    if (block == 0 || block >= vol->blocks_count) return -EIO;
    return blk_read_bytes(vol->dev, (uint64_t)block * vol->block_size, buf,
                          vol->block_size);
}

static int write_block(const struct ext2_vol* vol, uint32_t block,
                       const void* buf) {
    if (block == 0 || block >= vol->blocks_count) return -EIO;
    return blk_write_bytes(vol->dev, (uint64_t)block * vol->block_size, buf,
                           vol->block_size);
}

/* ----------------------------------------------------------------- mount */

static int read_inode(const struct ext2_vol* vol, uint32_t ino,
                      struct ext2_inode* out);
static int write_inode(const struct ext2_vol* vol,
                       const struct ext2_inode* inode);

int ext2_mount(struct blkdev* dev, struct ext2_vol** out) {
    if (!dev || !out) return -EINVAL;
    *out = NULL;

    uint8_t sb[1024];
    int result = blk_read_bytes(dev, EXT2_SUPER_OFFSET, sb, sizeof(sb));
    if (result < 0) return result;
    if (le16(sb + 56) != EXT2_SUPER_MAGIC) return -ENOEXEC;

    uint32_t log_block = le32(sb + 24);
    if (log_block > 2u) return -EINVAL;
    uint32_t block_size = 1024u << log_block;
    uint32_t blocks_count = le32(sb + 4);
    uint32_t inodes_count = le32(sb + 0);
    uint32_t first_data = le32(sb + 20);
    uint32_t blocks_per_group = le32(sb + 32);
    uint32_t inodes_per_group = le32(sb + 40);

    if (blocks_count < 1u || inodes_count < 2u || blocks_per_group == 0u ||
        inodes_per_group == 0u)
        return -EINVAL;
    if (first_data != (block_size == 1024u ? 1u : 0u)) return -EINVAL;
    if (first_data >= blocks_count) return -EINVAL;
    uint64_t device_bytes = (uint64_t)dev->sectors * BLK_SECTOR_SIZE;
    if ((uint64_t)blocks_count * block_size > device_bytes) return -EINVAL;

    uint32_t incompat = le32(sb + 96);
    uint32_t ro_compat = le32(sb + 100);
    if (incompat & ~(EXT2_FEATURE_INCOMPAT_FILETYPE |
                     EXT2_FEATURE_INCOMPAT_FLEX_BG))
        return -ENOTSUP;
    if (ro_compat & EXT2_FEATURE_RO_COMPAT_BIGALLOC) return -ENOTSUP;

    uint32_t rev = le32(sb + 76);
    uint32_t inode_size;
    uint32_t first_ino;
    if (rev == EXT2_GOOD_OLD_REV) {
        inode_size = EXT2_GOOD_OLD_INODE_SIZE;
        first_ino = EXT2_GOOD_OLD_FIRST_INO;
    } else if (rev == EXT2_DYNAMIC_REV) {
        inode_size = le16(sb + 88);
        first_ino = le32(sb + 84);
        if (inode_size < 32u || inode_size > block_size || (inode_size & 3u))
            return -EINVAL;
        if (first_ino == 0u || first_ino > inodes_count) return -EINVAL;
    } else {
        return -ENOTSUP;
    }

    uint64_t span = (uint64_t)blocks_count - first_data;
    uint32_t groups = (uint32_t)((span + blocks_per_group - 1u) /
                                blocks_per_group);
    if (groups == 0u) return -EINVAL;
    if ((uint64_t)inodes_count > (uint64_t)groups * inodes_per_group)
        return -EINVAL;

    uint64_t gd_offset = ((uint64_t)first_data + 1u) * block_size;
    uint64_t gd_bytes = (uint64_t)groups * EXT2_GD_SIZE;
    if (gd_offset > device_bytes || gd_bytes > device_bytes - gd_offset)
        return -EINVAL;

    struct ext2_vol* vol = kzalloc(sizeof(*vol));
    if (!vol) return -ENOMEM;
    vol->dev = dev;
    vol->block_size = block_size;
    vol->blocks_count = blocks_count;
    vol->inodes_count = inodes_count;
    vol->blocks_per_group = blocks_per_group;
    vol->inodes_per_group = inodes_per_group;
    vol->first_data_block = first_data;
    vol->groups = groups;
    vol->inode_size = inode_size;
    vol->first_ino = first_ino;
    vol->rev = rev;
    vol->incompat = incompat;
    vol->ro_compat = ro_compat;
    vol->gd_offset = gd_offset;
    spinlock_init(&vol->lock);

    struct ext2_inode root;
    result = read_inode(vol, EXT2_ROOT_INO, &root);
    if (result < 0) {
        kfree(vol);
        return result;
    }
    if ((root.mode & EXT2_S_IFMT) != EXT2_S_IFDIR) {
        kfree(vol);
        return -EINVAL;
    }

    klog_info("ext2", "%s: %u blocks de %u bytes, %u inodes, inode de %u bytes%s",
              dev->name, (unsigned)blocks_count, (unsigned)block_size,
              (unsigned)inodes_count, (unsigned)inode_size,
              dev->readonly ? " (ro)" : " (rw)");
    *out = vol;
    return 0;
}

int ext2_unmount(struct ext2_vol* vol) {
    if (!vol) return -EINVAL;
    spinlock_lock(&vol->lock);
    size_t open_nodes = vol->open_nodes;
    spinlock_unlock(&vol->lock);
    if (open_nodes) return -EBUSY;
    (void)ext2_sync(vol);
    kfree(vol);
    return 0;
}

int ext2_sync(struct ext2_vol* vol) {
    return vol ? blk_flush(vol->dev) : -EINVAL;
}

/* ------------------------------------------------------ superbloco/grupos */

static int sb_update(const struct ext2_vol* vol, uint32_t offset,
                     uint32_t delta, bool add) {
    uint8_t sb[1024];
    int result = blk_read_bytes(vol->dev, EXT2_SUPER_OFFSET, sb, sizeof(sb));
    if (result < 0) return result;
    uint32_t value = le32(sb + offset);
    value = add ? value + delta : (value >= delta ? value - delta : 0u);
    put32(sb + offset, value);
    return blk_write_bytes(vol->dev, EXT2_SUPER_OFFSET, sb, sizeof(sb));
}

static int gd_read(const struct ext2_vol* vol, uint32_t group, uint8_t* gd) {
    return blk_read_bytes(vol->dev,
                          vol->gd_offset + (uint64_t)group * EXT2_GD_SIZE,
                          gd, EXT2_GD_SIZE);
}

static int gd_write(const struct ext2_vol* vol, uint32_t group,
                    const uint8_t* gd) {
    return blk_write_bytes(vol->dev,
                           vol->gd_offset + (uint64_t)group * EXT2_GD_SIZE,
                           gd, EXT2_GD_SIZE);
}

/* group do bloco: em volumes de 1 KiB o grupo 0 comeca em first_data. */
static uint32_t group_start_of(const struct ext2_vol* vol, uint32_t group) {
    return vol->first_data_block + group * vol->blocks_per_group;
}

static int gd_adjust(const struct ext2_vol* vol, uint32_t group,
                     uint32_t offset16, int delta) {
    uint8_t gd[EXT2_GD_SIZE];
    int result = gd_read(vol, group, gd);
    if (result < 0) return result;
    uint16_t value = le16(gd + offset16);
    if (delta < 0) value = (uint16_t)(value >= (uint16_t)(-delta)
                                      ? value + delta : 0u);
    else value = (uint16_t)(value + (uint32_t)delta);
    put16(gd + offset16, value);
    return gd_write(vol, group, gd);
}

/* ------------------------------------------------------------------ inode */

static int read_inode(const struct ext2_vol* vol, uint32_t ino,
                      struct ext2_inode* out) {
    if (!vol || !out) return -EINVAL;
    if (ino == 0u || ino > vol->inodes_count) return -EIO;
    uint32_t group = (ino - 1u) / vol->inodes_per_group;
    uint32_t index = (ino - 1u) % vol->inodes_per_group;
    if (group >= vol->groups) return -EIO;

    uint8_t gd[EXT2_GD_SIZE];
    int result = gd_read(vol, group, gd);
    if (result < 0) return result;
    uint32_t table = le32(gd + 8);
    if (table == 0u || table >= vol->blocks_count) return -EIO;

    uint64_t total = fs_bytes(vol);
    uint64_t offset = (uint64_t)table * vol->block_size +
                      (uint64_t)index * vol->inode_size;
    uint32_t want = vol->inode_size < EXT2_INODE_CORE ? vol->inode_size
                                                     : EXT2_INODE_CORE;
    if (offset > total || want > total - offset) return -EIO;

    uint8_t raw[EXT2_INODE_CORE];
    memset(raw, 0, sizeof(raw));
    result = blk_read_bytes(vol->dev, offset, raw, want);
    if (result < 0) return result;

    memset(out, 0, sizeof(*out));
    out->ino = ino;
    out->mode = le16(raw + 0);
    out->uid = le16(raw + 2);
    out->links = le16(raw + 26);
    out->gid = le16(raw + 24);
    out->sectors512 = le32(raw + 28);
    out->size = le32(raw + 4);
    if ((out->mode & EXT2_S_IFMT) == EXT2_S_IFREG &&
        vol->rev == EXT2_DYNAMIC_REV &&
        (vol->ro_compat & EXT2_FEATURE_RO_COMPAT_LARGE_FILE) &&
        want >= 112u)
        out->size |= (uint64_t)le32(raw + 108) << 32;
    if (want >= 100u)
        for (uint32_t i = 0; i < 15u; i++)
            out->blocks[i] = le32(raw + 40 + i * 4u);
    return 0;
}

static int write_inode(const struct ext2_vol* vol,
                       const struct ext2_inode* inode) {
    if (!vol || !inode) return -EINVAL;
    if (inode->ino == 0u || inode->ino > vol->inodes_count) return -EIO;
    uint32_t group = (inode->ino - 1u) / vol->inodes_per_group;
    uint32_t index = (inode->ino - 1u) % vol->inodes_per_group;
    if (group >= vol->groups) return -EIO;

    uint8_t gd[EXT2_GD_SIZE];
    int result = gd_read(vol, group, gd);
    if (result < 0) return result;
    uint32_t table = le32(gd + 8);
    if (table == 0u || table >= vol->blocks_count) return -EIO;

    uint64_t offset = (uint64_t)table * vol->block_size +
                      (uint64_t)index * vol->inode_size;
    uint8_t raw[EXT2_INODE_CORE];
    memset(raw, 0, sizeof(raw));
    uint32_t want = vol->inode_size < EXT2_INODE_CORE ? vol->inode_size
                                                     : EXT2_INODE_CORE;
    /* Preserva bytes que nao gerenciamos (timestamps, flags, acl...). */
    result = blk_read_bytes(vol->dev, offset, raw, want);
    if (result < 0) return result;

    put16(raw + 0, inode->mode);
    put16(raw + 2, inode->uid);
    put32(raw + 4, (uint32_t)inode->size);
    put16(raw + 24, inode->gid);
    put16(raw + 26, inode->links);
    put32(raw + 28, inode->sectors512);
    if (want >= 112u && (inode->mode & EXT2_S_IFMT) == EXT2_S_IFREG)
        put32(raw + 108, (uint32_t)(inode->size >> 32));
    if (want >= 100u)
        for (uint32_t i = 0; i < 15u; i++)
            put32(raw + 40 + i * 4u, inode->blocks[i]);
    return blk_write_bytes(vol->dev, offset, raw, want);
}

/* ----------------------------------------------------------- bitmaps */

static int bitmap_op(const struct ext2_vol* vol, uint32_t bitmap_block,
                     uint32_t bit, int op /* 0 test, 1 set, 2 clear */) {
    uint8_t* data = kmalloc(vol->block_size);
    if (!data) return -ENOMEM;
    int result = read_block(vol, bitmap_block, data);
    if (result < 0) {
        kfree(data);
        return result;
    }
    uint32_t byte = bit / 8u;
    uint8_t mask = (uint8_t)(1u << (bit % 8u));
    int value = (data[byte] & mask) != 0;
    if (op == 1 && !value) data[byte] |= mask;
    if (op == 2 && value) data[byte] &= (uint8_t)~mask;
    if (op != 0) result = write_block(vol, bitmap_block, data);
    kfree(data);
    if (result < 0) return result;
    return value;
}

/* Aloca um bloco, preferindo `prefer_group`. Atualiza bitmaps e contadores.
 * Chamar com vol->lock tomado (serializa o round-robin). */
static int alloc_block(struct ext2_vol* vol, uint32_t prefer_group,
                       uint32_t* out) {
    for (uint32_t attempt = 0; attempt < vol->groups; attempt++) {
        uint32_t group = (prefer_group + attempt) % vol->groups;
        uint8_t gd[EXT2_GD_SIZE];
        int result = gd_read(vol, group, gd);
        if (result < 0) return result;
        uint32_t bitmap = le32(gd + 0);
        if (bitmap == 0u || bitmap >= vol->blocks_count) return -EIO;
        if (le16(gd + 12) == 0u) continue;   /* grupo cheio */

        uint32_t start = group_start_of(vol, group);
        uint32_t span = vol->blocks_count - start;
        if (span > vol->blocks_per_group) span = vol->blocks_per_group;

        uint8_t* data = kmalloc(vol->block_size);
        if (!data) return -ENOMEM;
        result = read_block(vol, bitmap, data);
        if (result < 0) {
            kfree(data);
            return result;
        }
        uint32_t found = UINT32_MAX;
        for (uint32_t bit = 0; bit < span; bit++) {
            if (!(data[bit / 8u] & (1u << (bit % 8u)))) {
                found = bit;
                break;
            }
        }
        if (found == UINT32_MAX) {
            kfree(data);
            continue;    /* contador mentiu; tenta o proximo grupo */
        }
        data[found / 8u] |= (uint8_t)(1u << (found % 8u));
        result = write_block(vol, bitmap, data);
        kfree(data);
        if (result < 0) return result;

        result = gd_adjust(vol, group, 12, -1);
        if (result < 0) return result;
        result = sb_update(vol, 12, 1, false);
        if (result < 0) return result;
        vol->alloc_group = group;
        *out = start + found;
        return 0;
    }
    return -ENOSPC;
}

static int free_block(struct ext2_vol* vol, uint32_t block) {
    if (block == 0u || block >= vol->blocks_count) return -EIO;
    uint32_t group = (block - vol->first_data_block) / vol->blocks_per_group;
    if (group >= vol->groups) return -EIO;
    uint32_t bit = block - group_start_of(vol, group);
    uint8_t gd[EXT2_GD_SIZE];
    int result = gd_read(vol, group, gd);
    if (result < 0) return result;
    uint32_t bitmap = le32(gd + 0);
    if (bitmap == 0u || bitmap >= vol->blocks_count) return -EIO;
    result = bitmap_op(vol, bitmap, bit, 2);
    if (result < 0) return result;
    if (result == 0) {                    /* ja estava livre: FS corrompido */
        klog_error("ext2", "bloco %u liberado duas vezes", block);
        return -EIO;
    }
    result = gd_adjust(vol, group, 12, 1);
    if (result < 0) return result;
    return sb_update(vol, 12, 1, true);
}

static int alloc_inode(struct ext2_vol* vol, uint32_t* out,
                       uint16_t* out_group) {
    for (uint32_t group = 0; group < vol->groups; group++) {
        uint8_t gd[EXT2_GD_SIZE];
        int result = gd_read(vol, group, gd);
        if (result < 0) return result;
        uint32_t bitmap = le32(gd + 4);
        if (bitmap == 0u || bitmap >= vol->blocks_count) return -EIO;
        uint32_t first = group == 0u ? vol->first_ino : 1u;
        for (uint32_t bit = first - 1u; bit < vol->inodes_per_group; bit++) {
            int used = bitmap_op(vol, bitmap, bit, 0);
            if (used < 0) return used;
            if (used) continue;
            result = bitmap_op(vol, bitmap, bit, 1);
            if (result < 0) return result;
            result = gd_adjust(vol, group, 14, -1);
            if (result < 0) return result;
            result = sb_update(vol, 16, 1, false);
            if (result < 0) return result;
            *out = group * vol->inodes_per_group + bit + 1u;
            *out_group = (uint16_t)group;
            return 0;
        }
    }
    return -ENOSPC;
}

static int free_inode(struct ext2_vol* vol, uint32_t ino) {
    if (ino == 0u || ino > vol->inodes_count) return -EIO;
    uint32_t group = (ino - 1u) / vol->inodes_per_group;
    uint32_t bit = (ino - 1u) % vol->inodes_per_group;
    uint8_t gd[EXT2_GD_SIZE];
    int result = gd_read(vol, group, gd);
    if (result < 0) return result;
    uint32_t bitmap = le32(gd + 4);
    if (bitmap == 0u || bitmap >= vol->blocks_count) return -EIO;
    result = bitmap_op(vol, bitmap, bit, 2);
    if (result < 0) return result;
    result = gd_adjust(vol, group, 14, 1);
    if (result < 0) return result;
    return sb_update(vol, 16, 1, true);
}

/* -------------------------------------------------- mapeamento de blocos */

static int inode_pointer_read(const struct ext2_vol* vol, uint32_t block,
                              uint32_t index, uint32_t* out) {
    if (block == 0u) {
        *out = 0;
        return 0;
    }
    uint8_t* data = kmalloc(vol->block_size);
    if (!data) return -ENOMEM;
    int result = read_block(vol, block, data);
    if (result == 0) *out = le32(data + index * 4u);
    kfree(data);
    return result;
}

/* Grava `value` na entrada `index` de um bloco de ponteiros (alocado se
 * ainda nao existir, quando alloc != 0). */
static int inode_pointer_write(struct ext2_vol* vol, uint32_t* block,
                               uint32_t index, uint32_t value, int alloc) {
    uint8_t* data = NULL;
    int result = 0;
    if (*block == 0u) {
        if (!alloc) return -EIO;
        spinlock_lock(&vol->lock);
        result = alloc_block(vol, vol->alloc_group, block);
        spinlock_unlock(&vol->lock);
        if (result < 0) return result;
        data = kmalloc(vol->block_size);
        if (!data) return -ENOMEM;
        memset(data, 0, vol->block_size);
    } else {
        data = kmalloc(vol->block_size);
        if (!data) return -ENOMEM;
        result = read_block(vol, *block, data);
        if (result < 0) {
            kfree(data);
            return result;
        }
    }
    put32(data + index * 4u, value);
    result = write_block(vol, *block, data);
    kfree(data);
    return result;
}

static void inode_add_sectors(struct ext2_inode* inode, uint32_t block_size,
                              int blocks) {
    uint32_t per = block_size / 512u;
    if (blocks > 0) inode->sectors512 += per * (uint32_t)blocks;
    else if (blocks < 0) {
        uint32_t drop = per * (uint32_t)(-blocks);
        inode->sectors512 = inode->sectors512 >= drop
            ? inode->sectors512 - drop : 0u;
    }
}

/* Bloco logico -> bloco fisico. Com alloc != 0, buracos e blocos indiretos
 * ausentes sao criados. Indirecao dupla e tripla inclusas. */
static int ext2_bmap_alloc(struct ext2_vol* vol, struct ext2_inode* inode,
                           uint64_t logical, int alloc, uint32_t* out) {
    uint32_t per = vol->block_size / 4u;
    int result;
    uint32_t block = 0;

    if (logical < 12u) {
        if (inode->blocks[logical] == 0u && alloc) {
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &block);
            spinlock_unlock(&vol->lock);
            if (result < 0) return result;
            inode->blocks[logical] = block;
            inode_add_sectors(inode, vol->block_size, 1);
        } else {
            block = inode->blocks[logical];
        }
    } else if (logical < 12u + per) {
        result = inode_pointer_write(vol, &inode->blocks[12],
                                     (uint32_t)(logical - 12u), 0, 0);
        if (result < 0) return result;
        /* recupera o valor atual p/ saber se ha que alocar o de dados */
        uint32_t current = 0;
        result = inode_pointer_read(vol, inode->blocks[12],
                                    (uint32_t)(logical - 12u), &current);
        if (result < 0) return result;
        if (current == 0u && alloc) {
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &block);
            spinlock_unlock(&vol->lock);
            if (result < 0) return result;
            inode_add_sectors(inode, vol->block_size, 1);
        } else {
            block = current;
        }
        /* grava (alocando o bloco indireto se preciso) */
        if (alloc) {
            bool indirect_new = false;
            if (inode->blocks[12] == 0u) {
                indirect_new = true;
                result = inode_pointer_write(vol, &inode->blocks[12],
                                             (uint32_t)(logical - 12u), block,
                                             1);
                if (result == 0 && indirect_new)
                    inode_add_sectors(inode, vol->block_size, 1);
            } else {
                result = inode_pointer_write(vol, &inode->blocks[12],
                                             (uint32_t)(logical - 12u), block,
                                             0);
            }
            if (result < 0) return result;
        }
    } else if (logical < 12u + per + (uint64_t)per * per) {
        uint64_t index = logical - 12u - per;
        uint32_t l1 = (uint32_t)(index / per);
        uint32_t l2 = (uint32_t)(index % per);
        uint32_t mid = inode->blocks[13];
        uint32_t leaf = 0;
        result = inode_pointer_read(vol, mid, l1, &leaf);
        if (result < 0) return result;
        if (leaf == 0u) {
            if (!alloc) {
                *out = 0;
                return 0;
            }
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &leaf);
            spinlock_unlock(&vol->lock);
            if (result < 0) return result;
            inode_add_sectors(inode, vol->block_size, 1);
            uint32_t before = mid;
            result = inode_pointer_write(vol, &inode->blocks[13], l1, leaf, 1);
            if (result < 0) return result;
            if (before == 0u) inode_add_sectors(inode, vol->block_size, 1);
            mid = inode->blocks[13];
        }
        uint32_t current = 0;
        result = inode_pointer_read(vol, leaf, l2, &current);
        if (result < 0) return result;
        if (current == 0u && alloc) {
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &block);
            spinlock_unlock(&vol->lock);
            if (result < 0) return result;
            inode_add_sectors(inode, vol->block_size, 1);
            result = inode_pointer_write(vol, &leaf, l2, block, 0);
            if (result < 0) return result;
            /* regravar l1 caso o leaf tenha mudado acima */
            result = inode_pointer_write(vol, &inode->blocks[13], l1, leaf, 0);
            if (result < 0) return result;
        } else {
            block = current;
        }
    } else {
        /* indirecao tripla */
        uint64_t index = logical - 12u - per - (uint64_t)per * per;
        if (index >= (uint64_t)per * per * per) return -EFBIG;
        uint32_t l1 = (uint32_t)(index / ((uint64_t)per * per));
        uint64_t rest = index % ((uint64_t)per * per);
        uint32_t l2 = (uint32_t)(rest / per);
        uint32_t l3 = (uint32_t)(rest % per);

        uint32_t top = inode->blocks[14];
        uint32_t mid = 0;
        result = inode_pointer_read(vol, top, l1, &mid);
        if (result < 0) return result;
        if (mid == 0u) {
            if (!alloc) {
                *out = 0;
                return 0;
            }
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &mid);
            spinlock_unlock(&vol->lock);
            if (result < 0) return result;
            inode_add_sectors(inode, vol->block_size, 1);
            uint32_t before = top;
            result = inode_pointer_write(vol, &inode->blocks[14], l1, mid, 1);
            if (result < 0) return result;
            if (before == 0u) inode_add_sectors(inode, vol->block_size, 1);
            top = inode->blocks[14];
        }
        uint32_t leaf = 0;
        result = inode_pointer_read(vol, mid, l2, &leaf);
        if (result < 0) return result;
        if (leaf == 0u) {
            if (!alloc) {
                *out = 0;
                return 0;
            }
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &leaf);
            spinlock_unlock(&vol->lock);
            if (result < 0) return result;
            inode_add_sectors(inode, vol->block_size, 1);
            result = inode_pointer_write(vol, &mid, l2, leaf, 0);
            if (result < 0) return result;
            result = inode_pointer_write(vol, &inode->blocks[14], l1, mid, 0);
            if (result < 0) return result;
        }
        uint32_t current = 0;
        result = inode_pointer_read(vol, leaf, l3, &current);
        if (result < 0) return result;
        if (current == 0u && alloc) {
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &block);
            spinlock_unlock(&vol->lock);
            if (result < 0) return result;
            inode_add_sectors(inode, vol->block_size, 1);
            result = inode_pointer_write(vol, &leaf, l3, block, 0);
            if (result < 0) return result;
            result = inode_pointer_write(vol, &mid, l2, leaf, 0);
            if (result < 0) return result;
            result = inode_pointer_write(vol, &inode->blocks[14], l1, mid, 0);
            if (result < 0) return result;
        } else {
            block = current;
        }
    }
    if (block >= vol->blocks_count) return -EIO;
    *out = block;
    return 0;
}

/* Versao somente-leitura usada pelo caminho de leitura. */
static int ext2_bmap(const struct ext2_vol* vol,
                     const struct ext2_inode* inode, uint64_t logical,
                     uint32_t* out) {
    return ext2_bmap_alloc((struct ext2_vol*)vol, (struct ext2_inode*)inode,
                           logical, 0, out);
}

/* -------------------------------------------------------------- leitura */

ssize_t ext2_read(struct ext2_vol* vol, const struct ext2_inode* inode,
                  uint64_t offset, void* buf, size_t count) {
    if (!vol || !inode || (!buf && count)) return -EINVAL;
    if ((inode->mode & EXT2_S_IFMT) == EXT2_S_IFDIR) return -EISDIR;
    if (offset >= inode->size) return 0;
    if ((uint64_t)count > inode->size - offset)
        count = (size_t)(inode->size - offset);
    if (count > 0x7FFFFFFFu) count = 0x7FFFFFFFu;

    uint8_t* out = buf;
    size_t done = 0;
    while (done < count) {
        uint64_t at = offset + done;
        uint64_t logical = at / vol->block_size;
        uint32_t within = (uint32_t)(at % vol->block_size);
        size_t chunk = vol->block_size - within;
        if (chunk > count - done) chunk = count - done;
        uint32_t block;
        int result = ext2_bmap(vol, inode, logical, &block);
        if (result < 0) return done ? (ssize_t)done : result;
        if (block == 0u) {
            memset(out + done, 0, chunk);
        } else {
            result = blk_read_bytes(vol->dev,
                                    (uint64_t)block * vol->block_size + within,
                                    out + done, chunk);
            if (result < 0) return done ? (ssize_t)done : result;
        }
        done += chunk;
    }
    return (ssize_t)done;
}

/* -------------------------------------------------------------- escrita */

ssize_t ext2_write(struct ext2_vol* vol, struct ext2_inode* inode,
                   uint64_t offset, const void* buf, size_t count) {
    if (!vol || !inode || (!buf && count)) return -EINVAL;
    if (vol->dev->readonly) return -EROFS;
    uint32_t kind = inode->mode & EXT2_S_IFMT;
    if (kind == EXT2_S_IFDIR) return -EISDIR;
    if (kind != EXT2_S_IFREG) return -EINVAL;
    if (count > 0x7FFFFFFFu) count = 0x7FFFFFFFu;
    if (offset + count > 0xFFFFFFFFull &&
        !(vol->rev == EXT2_DYNAMIC_REV &&
          (vol->ro_compat & EXT2_FEATURE_RO_COMPAT_LARGE_FILE)))
        return -EFBIG;

    const uint8_t* in = buf;
    size_t done = 0;
    while (done < count) {
        uint64_t at = offset + done;
        uint64_t logical = at / vol->block_size;
        uint32_t within = (uint32_t)(at % vol->block_size);
        size_t chunk = vol->block_size - within;
        if (chunk > count - done) chunk = count - done;

        uint32_t block = 0;
        int result = ext2_bmap_alloc(vol, inode, logical, 1, &block);
        if (result < 0) return done ? (ssize_t)done : result;
        result = blk_write_bytes(vol->dev,
                                 (uint64_t)block * vol->block_size + within,
                                 in + done, chunk);
        if (result < 0) return done ? (ssize_t)done : result;
        done += chunk;
    }

    if (offset + count > inode->size) inode->size = offset + count;
    result = write_inode(vol, inode);
    if (result < 0) return done ? (ssize_t)done : result;
    return (ssize_t)done;
}

/* Percorre os blocos de um inode a partir do bloco logico `from`, chamando
 * `visit` (nao-NULL) e liberando quando `free_them`. */
static int walk_blocks(struct ext2_vol* vol, struct ext2_inode* inode,
                       uint64_t from, uint64_t to, bool free_them) {
    uint32_t per = vol->block_size / 4u;
    for (uint64_t logical = from; logical < to; logical++) {
        uint32_t block = 0;
        int result = ext2_bmap(vol, inode, logical, &block);
        if (result < 0) return result;
        if (block != 0u) {
            result = free_block(vol, block);
            if (result < 0) return result;
            inode_add_sectors(inode, vol->block_size, -1);
        }
        /* zera o ponteiro correspondente */
        if (logical < 12u) {
            inode->blocks[logical] = 0u;
        } else if (logical < 12u + per) {
            (void)inode_pointer_write(vol, &inode->blocks[12],
                                      (uint32_t)(logical - 12u), 0, 0);
        } else if (logical < 12u + per + (uint64_t)per * per) {
            uint64_t index = logical - 12u - per;
            uint32_t l1 = (uint32_t)(index / per);
            uint32_t l2 = (uint32_t)(index % per);
            uint32_t mid = inode->blocks[13];
            uint32_t leaf = 0;
            result = inode_pointer_read(vol, mid, l1, &leaf);
            if (result < 0) return result;
            (void)inode_pointer_write(vol, &leaf, l2, 0, 0);
            (void)inode_pointer_write(vol, &inode->blocks[13], l1, leaf, 0);
        } else {
            uint64_t index = logical - 12u - per - (uint64_t)per * per;
            uint32_t l1 = (uint32_t)(index / ((uint64_t)per * per));
            uint64_t rest = index % ((uint64_t)per * per);
            uint32_t l2 = (uint32_t)(rest / per);
            uint32_t l3 = (uint32_t)(rest % per);
            uint32_t top = inode->blocks[14];
            uint32_t mid = 0, leaf = 0;
            (void)inode_pointer_read(vol, top, l1, &mid);
            (void)inode_pointer_read(vol, mid, l2, &leaf);
            (void)inode_pointer_write(vol, &leaf, l3, 0, 0);
            (void)inode_pointer_write(vol, &mid, l2, leaf, 0);
            (void)inode_pointer_write(vol, &inode->blocks[14], l1, mid, 0);
        }
    }
    return 0;
}

/* Libera os blocos indiretos que ficaram inteiramente zerados. */
static int free_indirect_tiers(struct ext2_vol* vol, struct ext2_inode* inode) {
    uint32_t per = vol->block_size / 4u;
    static const uint32_t slots[3] = {12u, 13u, 14u};
    for (int tier = 0; tier < 3; tier++) {
        uint32_t top = inode->blocks[slots[tier]];
        if (top == 0u) continue;
        uint8_t* data = kmalloc(vol->block_size);
        if (!data) return -ENOMEM;
        int result = read_block(vol, top, data);
        if (result < 0) {
            kfree(data);
            return result;
        }
        bool empty = true;
        for (uint32_t i = 0; i < per; i++) {
            if (le32(data + i * 4u) != 0u) {
                empty = false;
                break;
            }
        }
        kfree(data);
        if (!empty) continue;
        result = free_block(vol, top);
        if (result < 0) return result;
        inode->blocks[slots[tier]] = 0u;
        inode_add_sectors(inode, vol->block_size, -1);
    }
    return 0;
}

int ext2_truncate(struct ext2_vol* vol, struct ext2_inode* inode,
                  uint64_t new_size) {
    if (!vol || !inode) return -EINVAL;
    if (vol->dev->readonly) return -EROFS;
    if ((inode->mode & EXT2_S_IFMT) != EXT2_S_IFREG) return -EINVAL;
    if (new_size > 0xFFFFFFFFull) return -EFBIG;

    uint64_t old_blocks = (inode->size + vol->block_size - 1u) / vol->block_size;
    uint64_t new_blocks = (new_size + vol->block_size - 1u) / vol->block_size;
    if (new_blocks < old_blocks) {
        int result = walk_blocks(vol, inode, new_blocks, old_blocks, true);
        if (result < 0) return result;
        result = free_indirect_tiers(vol, inode);
        if (result < 0) return result;
    }
    inode->size = new_size;
    return write_inode(vol, inode);
}

/* ----------------------------------------------------------- diretorios */

static int dir_scan(struct ext2_vol* vol, const struct ext2_inode* dir,
                    const char* name, size_t index,
                    struct ext2_dirent* out) {
    if ((dir->mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return -ENOTDIR;
    uint64_t total = fs_bytes(vol);
    if (dir->size > total) return -EIO;
    uint64_t nblocks = (dir->size + vol->block_size - 1u) / vol->block_size;
    size_t seen = 0;
    for (uint64_t lb = 0; lb < nblocks; lb++) {
        uint32_t phys;
        int result = ext2_bmap(vol, dir, lb, &phys);
        if (result < 0) return result;
        if (phys == 0u) return -EIO;
        uint8_t* block = kmalloc(vol->block_size);
        if (!block) return -ENOMEM;
        result = read_block(vol, phys, block);
        if (result < 0) {
            kfree(block);
            return result;
        }
        uint32_t pos = 0;
        while (pos < vol->block_size) {
            if (pos + 8u > vol->block_size) {
                kfree(block);
                return -EIO;
            }
            uint32_t ino = le32(block + pos);
            uint32_t rec = le16(block + pos + 4);
            uint32_t nlen = block[pos + 6];
            if (!(vol->incompat & EXT2_FEATURE_INCOMPAT_FILETYPE))
                nlen |= (uint32_t)block[pos + 7] << 8;
            if (rec < 8u || (rec & 3u) || pos + rec > vol->block_size ||
                nlen > rec - 8u || nlen > EXT2_NAME_MAX) {
                kfree(block);
                return -EIO;
            }
            bool dot = nlen == 1u && block[pos + 8] == '.';
            bool dotdot = nlen == 2u && block[pos + 8] == '.' &&
                          block[pos + 9] == '.';
            if (ino != 0u && (name || (!dot && !dotdot))) {
                bool match;
                if (name) {
                    size_t want = strlen(name);
                    match = want == nlen &&
                            memcmp(block + pos + 8, name, nlen) == 0;
                } else {
                    match = seen == index;
                }
                if (match) {
                    if (out) {
                        memcpy(out->name, block + pos + 8, nlen);
                        out->name[nlen] = '\0';
                        out->ino = ino;
                        out->mode = 0;
                    }
                    kfree(block);
                    return 1;
                }
                if (!name) seen++;
            }
            pos += rec;
        }
        kfree(block);
    }
    return 0;
}

int ext2_readdir(struct ext2_vol* vol, const struct ext2_inode* dir,
                 size_t index, struct ext2_dirent* out) {
    if (!vol || !dir || !out) return -EINVAL;
    int result = dir_scan(vol, dir, NULL, index, out);
    if (result <= 0) return result;
    struct ext2_inode child;
    result = read_inode(vol, out->ino, &child);
    if (result < 0) return result;
    out->mode = child.mode;
    return 1;
}

/* Divide a entrada em `pos` para abrir espaco para uma de `needed` bytes.
 * `block` ja esta lido. Devolve 1 se abriu espaco, 0 se nao coube. */
static int dir_split(uint8_t* block, uint32_t pos, uint32_t needed) {
    uint32_t ino = le32(block + pos);
    uint32_t rec = le16(block + pos + 4);
    uint32_t nlen = block[pos + 6];
    if (ino == 0u) return rec >= needed ? 1 : 0;
    uint32_t used = (8u + nlen + 3u) & ~3u;
    if (rec - used >= needed) {
        put16(block + pos + 4, (uint16_t)used);
        return 1;
    }
    return 0;
}

static int dirent_type(const struct ext2_vol* vol, uint16_t mode) {
    if (!(vol->incompat & EXT2_FEATURE_INCOMPAT_FILETYPE)) return 0;
    switch (mode & EXT2_S_IFMT) {
        case EXT2_S_IFREG: return 1;
        case EXT2_S_IFDIR: return 2;
        case EXT2_S_IFCHR: return 3;
        case EXT2_S_IFLNK: return 7;
        default: return 0;
    }
}

/* Insere (ino, name) em `dir`. -ENOSPC quando nao ha espaco nem blocos. */
static int dir_insert(struct ext2_vol* vol, struct ext2_inode* dir,
                      const char* name, uint32_t ino, uint16_t mode) {
    size_t nlen = strlen(name);
    if (nlen == 0u || nlen > EXT2_NAME_MAX) return -EINVAL;
    uint32_t needed = (uint32_t)((8u + nlen + 3u) & ~3u);

    uint64_t nblocks = (dir->size + vol->block_size - 1u) / vol->block_size;
    uint8_t* block = kmalloc(vol->block_size);
    if (!block) return -ENOMEM;

    for (uint64_t lb = 0; lb <= nblocks; lb++) {
        uint32_t phys = 0;
        int result;
        bool fresh = false;
        if (lb < nblocks) {
            result = ext2_bmap(vol, dir, lb, &phys);
            if (result < 0) {
                kfree(block);
                return result;
            }
            result = read_block(vol, phys, block);
        } else {
            spinlock_lock(&vol->lock);
            result = alloc_block(vol, vol->alloc_group, &phys);
            spinlock_unlock(&vol->lock);
            if (result < 0) {
                kfree(block);
                return result;
            }
            memset(block, 0, vol->block_size);
            fresh = true;
            dir->size += vol->block_size;
            inode_add_sectors(dir, vol->block_size, 1);
        }
        if (result < 0) {
            kfree(block);
            return result;
        }

        uint32_t pos = 0;
        while (pos < vol->block_size) {
            uint32_t rec = le16(block + pos + 4);
            if (rec < 8u || pos + rec > vol->block_size) {
                kfree(block);
                return -EIO;
            }
            if (dir_split(block, pos, needed)) {
                uint32_t rec_now = le16(block + pos + 4);
                uint32_t at = pos + rec_now;
                put32(block + at, ino);
                put16(block + at + 4, (uint16_t)(rec - rec_now));
                block[at + 6] = (uint8_t)nlen;
                block[at + 7] = (uint8_t)dirent_type(vol, mode);
                memcpy(block + at + 8, name, nlen);
                result = write_block(vol, phys, block);
                kfree(block);
                if (result < 0) return result;
                return write_inode(vol, dir);
            }
            pos += rec;
        }
        if (fresh) {
            /* bloco novo sem espaco (needed > block_size): nao deveria
             * acontecer com nomes <= 255 */
            break;
        }
    }
    kfree(block);
    return -ENOSPC;
}

/* Remove `name` de `dir`; devolve o inodo da entrada removida. */
static int dir_remove(struct ext2_vol* vol, struct ext2_inode* dir,
                      const char* name, uint32_t* ino_out) {
    uint64_t nblocks = (dir->size + vol->block_size - 1u) / vol->block_size;
    uint8_t* block = kmalloc(vol->block_size);
    if (!block) return -ENOMEM;

    for (uint64_t lb = 0; lb < nblocks; lb++) {
        uint32_t phys;
        int result = ext2_bmap(vol, dir, lb, &phys);
        if (result < 0) {
            kfree(block);
            return result;
        }
        if (phys == 0u) continue;
        result = read_block(vol, phys, block);
        if (result < 0) {
            kfree(block);
            return result;
        }
        uint32_t pos = 0;
        uint32_t prev = 0;
        while (pos < vol->block_size) {
            uint32_t rec = le16(block + pos + 4);
            uint32_t entry_ino = le32(block + pos);
            uint32_t nlen = block[pos + 6];
            if (rec < 8u) {
                kfree(block);
                return -EIO;
            }
            if (entry_ino != 0u && nlen == strlen(name) &&
                memcmp(block + pos + 8, name, nlen) == 0) {
                *ino_out = entry_ino;
                put32(block + pos, 0u);
                /* coalesce com a seguinte se tambem livre */
                uint32_t next = pos + rec;
                if (next < vol->block_size && le32(block + next) == 0u) {
                    uint32_t next_rec = le16(block + next + 4);
                    put16(block + pos + 4,
                          (uint16_t)(rec + next_rec));
                }
                /* coalesce com a anterior se livre */
                if (prev != pos && le32(block + prev) == 0u) {
                    uint32_t prev_rec = le16(block + prev + 4);
                    uint32_t now_rec = le16(block + pos + 4);
                    put16(block + prev + 4, (uint16_t)(prev_rec + now_rec));
                }
                result = write_block(vol, phys, block);
                kfree(block);
                return result < 0 ? result : 0;
            }
            prev = pos;
            pos += rec;
        }
    }
    kfree(block);
    return -ENOENT;
}

/* Diretorio so com "." e ".." (entradas livres nao contam)? */
static int dir_empty(struct ext2_vol* vol, const struct ext2_inode* dir,
                     bool* out) {
    uint64_t nblocks = (dir->size + vol->block_size - 1u) / vol->block_size;
    uint8_t* block = kmalloc(vol->block_size);
    if (!block) return -ENOMEM;
    *out = true;
    for (uint64_t lb = 0; lb < nblocks && *out; lb++) {
        uint32_t phys;
        int result = ext2_bmap(vol, dir, lb, &phys);
        if (result < 0) {
            kfree(block);
            return result;
        }
        if (phys == 0u) continue;
        result = read_block(vol, phys, block);
        if (result < 0) {
            kfree(block);
            return result;
        }
        uint32_t pos = 0;
        while (pos < vol->block_size) {
            uint32_t rec = le16(block + pos + 4);
            uint32_t ino = le32(block + pos);
            uint32_t nlen = block[pos + 6];
            if (rec < 8u) {
                kfree(block);
                return -EIO;
            }
            if (ino != 0u) {
                bool dot = nlen == 1u && block[pos + 8] == '.';
                bool dotdot = nlen == 2u && block[pos + 8] == '.' &&
                              block[pos + 9] == '.';
                if (!dot && !dotdot) {
                    *out = false;
                    break;
                }
            }
            pos += rec;
        }
    }
    kfree(block);
    return 0;
}

/* Reescreve a entrada ".." do primeiro bloco de `dir` para `parent`. */
static int dir_set_dotdot(struct ext2_vol* vol, struct ext2_inode* dir,
                          uint32_t parent) {
    uint32_t phys;
    int result = ext2_bmap(vol, dir, 0, &phys);
    if (result < 0) return result;
    if (phys == 0u) return -EIO;
    uint8_t* block = kmalloc(vol->block_size);
    if (!block) return -ENOMEM;
    result = read_block(vol, phys, block);
    if (result < 0) {
        kfree(block);
        return result;
    }
    uint32_t pos = 0;
    while (pos + 8u <= vol->block_size) {
        uint32_t rec = le16(block + pos + 4);
        if (rec < 8u) break;
        uint32_t nlen = block[pos + 6];
        if (nlen == 2u && block[pos + 8] == '.' && block[pos + 9] == '.') {
            put32(block + pos, parent);
            result = write_block(vol, phys, block);
            kfree(block);
            return result;
        }
        pos += rec;
    }
    kfree(block);
    return -EIO;
}

/* ------------------------------------------------------------- caminhos */

/* Divide `path` em (diretorio pai, ultimo componente). */
static int split_path(const char* path, char* dir_buf, size_t dir_cap,
                      const char** base) {
    const char* slash = NULL;
    for (const char* c = path; *c; c++)
        if (*c == '/') slash = c;
    if (!slash) {
        if (dir_cap < 2u) return -ENAMETOOLONG;
        dir_buf[0] = '\0';
        *base = path;
        return 0;
    }
    size_t length = (size_t)(slash - path);
    if (length >= dir_cap) return -ENAMETOOLONG;
    if (length == 0) {
        dir_buf[0] = '/';
        dir_buf[1] = '\0';
    } else {
        memcpy(dir_buf, path, length);
        dir_buf[length] = '\0';
    }
    *base = slash + 1;
    if (!**base) return -EINVAL;
    return 0;
}

static int resolve_parent(struct ext2_vol* vol, const char* path,
                          char* dir_buf, size_t dir_cap, const char** base,
                          struct ext2_inode* parent_out) {
    int result = split_path(path, dir_buf, dir_cap, base);
    if (result < 0) return result;
    result = resolve_parent_path(vol, dir_buf, parent_out);
    return result;
}

static int resolve_path(struct ext2_vol* vol, const char* path,
                        struct ext2_inode* out) {
    if (!vol || !path || !out) return -EINVAL;
    uint32_t current = EXT2_ROOT_INO;
    struct ext2_inode inode;
    int result = read_inode(vol, current, &inode);
    if (result < 0) return result;
    if ((inode.mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return -EINVAL;

    const char* cursor = path;
    while (*cursor) {
        while (*cursor == '/') cursor++;
        if (!*cursor) break;
        const char* start = cursor;
        while (*cursor && *cursor != '/') cursor++;
        size_t length = (size_t)(cursor - start);
        if (length > EXT2_NAME_MAX) return -ENAMETOOLONG;
        char name[EXT2_NAME_MAX + 1];
        memcpy(name, start, length);
        name[length] = '\0';

        if (strcmp(name, ".") == 0) continue;
        if (strcmp(name, "..") == 0 && current == EXT2_ROOT_INO) continue;
        if ((inode.mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return -ENOTDIR;

        struct ext2_dirent entry;
        result = dir_scan(vol, &inode, name, 0, &entry);
        if (result < 0) return result;
        if (result == 0) return -ENOENT;
        current = entry.ino;
        result = read_inode(vol, current, &inode);
        if (result < 0) return result;
    }
    *out = inode;
    return 0;
}

/* Resolve `path` como diretorio ("" e "/" = raiz). */
static int resolve_dir(struct ext2_vol* vol, const char* path,
                       struct ext2_inode* out) {
    int result = resolve_path(vol, path, out);
    if (result < 0) return result;
    if ((out->mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return -ENOTDIR;
    return 0;
}

static int resolve_parent_path(struct ext2_vol* vol, const char* path,
                               struct ext2_inode* out) {
    return resolve_dir(vol, path, out);
}

int ext2_lookup(struct ext2_vol* vol, const char* path,
                struct ext2_inode* out) {
    return resolve_path(vol, path, out);
}

/* -------------------------------------------------- criacao/remocao */

static int make_inode(struct ext2_vol* vol, const char* path, uint16_t mode,
                      struct ext2_inode* out) {
    char dir_buf[256];
    const char* base = NULL;
    struct ext2_inode parent;
    int result = resolve_parent(vol, path, dir_buf, sizeof(dir_buf), &base,
                                &parent);
    if (result < 0) return result;
    if (strlen(base) > EXT2_NAME_MAX) return -ENAMETOOLONG;

    struct ext2_dirent existing;
    result = dir_scan(vol, &parent, base, 0, &existing);
    if (result < 0) return result;
    if (result > 0) return -EEXIST;

    uint32_t ino = 0;
    uint16_t group = 0;
    result = alloc_inode(vol, &ino, &group);
    if (result < 0) return result;

    struct ext2_inode inode;
    memset(&inode, 0, sizeof(inode));
    inode.ino = ino;
    inode.mode = mode;
    inode.links = 1;
    inode.size = 0;
    inode.uid = 0;
    inode.gid = 0;
    result = write_inode(vol, &inode);
    if (result < 0) return result;

    result = dir_insert(vol, &parent, base, ino, mode);
    if (result < 0) {
        (void)free_inode(vol, ino);
        return result;
    }
    if (out) *out = inode;
    return 0;
}

int ext2_create(struct ext2_vol* vol, const char* path,
                struct ext2_inode* out) {
    if (vol->dev->readonly) return -EROFS;
    return make_inode(vol, path, 0100644u, out);
}

int ext2_symlink(struct ext2_vol* vol, const char* path, const char* target) {
    if (vol->dev->readonly) return -EROFS;
    size_t length = strlen(target);
    if (length > EXT2_NAME_MAX) return -ENAMETOOLONG;

    struct ext2_inode inode;
    int result = make_inode(vol, path, 0120777u, &inode);
    if (result < 0) return result;

    if (length < 60u) {
        /* symlink rapido: alvo inline nos 60 bytes de i_block */
        uint8_t raw[EXT2_INODE_CORE];
        memset(raw, 0, sizeof(raw));
        uint32_t group = (inode.ino - 1u) / vol->inodes_per_group;
        uint32_t index = (inode.ino - 1u) % vol->inodes_per_group;
        uint8_t gd[EXT2_GD_SIZE];
        (void)gd_read(vol, group, gd);
        uint64_t offset = (uint64_t)le32(gd + 8) * vol->block_size +
                          (uint64_t)index * vol->inode_size;
        (void)blk_read_bytes(vol->dev, offset, raw, sizeof(raw));
        memcpy(raw + 40, target, length);
        put32(raw + 28, 0u);            /* i_blocks = 0 */
        (void)blk_write_bytes(vol->dev, offset, raw, sizeof(raw));
        return 0;
    }

    /* symlink lento: um bloco de dados com o alvo */
    struct ext2_inode fresh;
    int r = read_inode(vol, inode.ino, &fresh);
    if (r < 0) return r;
    r = ext2_write(vol, &fresh, 0, target, length);
    if (r < 0) return r;
    return 0;
}

int ext2_readlink(struct ext2_vol* vol, const char* path, char* buf,
                  size_t size) {
    struct ext2_inode inode;
    int result = resolve_path(vol, path, &inode);
    if (result < 0) return result;
    if ((inode.mode & EXT2_S_IFMT) != EXT2_S_IFLNK) return -EINVAL;
    if (inode.size < 60u && inode.sectors512 == 0u) {
        /* rapido: le o inline do disco */
        uint32_t group = (inode.ino - 1u) / vol->inodes_per_group;
        uint32_t index = (inode.ino - 1u) % vol->inodes_per_group;
        uint8_t gd[EXT2_GD_SIZE];
        (void)gd_read(vol, group, gd);
        uint64_t offset = (uint64_t)le32(gd + 8) * vol->block_size +
                          (uint64_t)index * vol->inode_size;
        uint8_t raw[EXT2_INODE_CORE];
        memset(raw, 0, sizeof(raw));
        (void)blk_read_bytes(vol->dev, offset, raw, sizeof(raw));
        size_t length = inode.size < size ? inode.size : size - 1u;
        memcpy(buf, raw + 40, length);
        buf[length] = '\0';
        return (int)length;
    }
    if (inode.size >= size) return -ENAMETOOLONG;
    result = ext2_read(vol, &inode, 0, buf, inode.size);
    if (result < 0) return result;
    buf[result] = '\0';
    return result;
}

int ext2_mkdir(struct ext2_vol* vol, const char* path) {
    if (vol->dev->readonly) return -EROFS;
    char dir_buf[256];
    const char* base = NULL;
    struct ext2_inode parent;
    int result = resolve_parent(vol, path, dir_buf, sizeof(dir_buf), &base,
                                &parent);
    if (result < 0) return result;

    struct ext2_dirent existing;
    result = dir_scan(vol, &parent, base, 0, &existing);
    if (result < 0) return result;
    if (result > 0) return -EEXIST;

    struct ext2_inode inode;
    result = make_inode(vol, path, 0040755u, &inode);
    if (result < 0) return result;

    /* bloco do diretorio com "." e ".." */
    spinlock_lock(&vol->lock);
    uint32_t block = 0;
    result = alloc_block(vol, vol->alloc_group, &block);
    spinlock_unlock(&vol->lock);
    if (result < 0) return result;

    uint8_t* data = kmalloc(vol->block_size);
    if (!data) return -ENOMEM;
    memset(data, 0, vol->block_size);
    put32(data + 0, inode.ino);
    put16(data + 4, 12u);
    data[6] = 1;
    data[7] = (uint8_t)dirent_type(vol, 0040755u);
    data[8] = '.';
    put32(data + 12, parent.ino);
    put16(data + 16, (uint16_t)(vol->block_size - 12u));
    data[18] = 2;
    data[19] = (uint8_t)dirent_type(vol, 0040755u);
    data[20] = '.';
    data[21] = '.';
    result = write_block(vol, block, data);
    kfree(data);
    if (result < 0) return result;

    inode.blocks[0] = block;
    inode.size = vol->block_size;
    inode.links = 2;
    inode_add_sectors(&inode, vol->block_size, 1);
    result = write_inode(vol, &inode);
    if (result < 0) return result;

    parent.links++;
    if ((parent.mode & EXT2_S_IFMT) == EXT2_S_IFDIR) {
        /* used_dirs_count do grupo do novo diretorio */
        uint32_t group = (inode.ino - 1u) / vol->inodes_per_group;
        (void)gd_adjust(vol, group, 16, 1);
    }
    return write_inode(vol, &parent);
}

int ext2_rmdir(struct ext2_vol* vol, const char* path) {
    if (vol->dev->readonly) return -EROFS;
    struct ext2_inode dir;
    int result = resolve_path(vol, path, &dir);
    if (result < 0) return result;
    if ((dir.mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return -ENOTDIR;
    if (dir.ino == EXT2_ROOT_INO) return -EBUSY;

    bool empty = false;
    result = dir_empty(vol, &dir, &empty);
    if (result < 0) return result;
    if (!empty) return -ENOTEMPTY;

    char dir_buf[256];
    const char* base = NULL;
    struct ext2_inode parent;
    result = resolve_parent(vol, path, dir_buf, sizeof(dir_buf), &base,
                            &parent);
    if (result < 0) return result;

    uint32_t removed = 0;
    result = dir_remove(vol, &parent, base, &removed);
    if (result < 0) return result;

    /* libera o bloco de dados */
    result = walk_blocks(vol, &dir, 0, 1, true);
    if (result < 0) return result;

    dir.links = 0;
    dir.size = 0;
    result = write_inode(vol, &dir);
    if (result < 0) return result;
    result = free_inode(vol, dir.ino);
    if (result < 0) return result;

    parent.links--;
    uint32_t group = (dir.ino - 1u) / vol->inodes_per_group;
    (void)gd_adjust(vol, group, 16, -1);
    return write_inode(vol, &parent);
}

int ext2_unlink(struct ext2_vol* vol, const char* path) {
    if (vol->dev->readonly) return -EROFS;
    struct ext2_inode inode;
    int result = resolve_path(vol, path, &inode);
    if (result < 0) return result;
    if ((inode.mode & EXT2_S_IFMT) == EXT2_S_IFDIR) return -EISDIR;

    char dir_buf[256];
    const char* base = NULL;
    struct ext2_inode parent;
    result = resolve_parent(vol, path, dir_buf, sizeof(dir_buf), &base,
                            &parent);
    if (result < 0) return result;

    uint32_t removed = 0;
    result = dir_remove(vol, &parent, base, &removed);
    if (result < 0) return result;

    if (inode.links > 1) {
        inode.links--;
        return write_inode(vol, &inode);
    }
    /* ultima referencia: libera blocos e inode */
    result = walk_blocks(vol, &inode, 0,
                         (inode.size + vol->block_size - 1u) / vol->block_size,
                         true);
    if (result < 0) return result;
    inode.links = 0;
    inode.size = 0;
    (void)write_inode(vol, &inode);
    return free_inode(vol, inode.ino);
}

int ext2_rename(struct ext2_vol* vol, const char* old_path,
                const char* new_path) {
    if (vol->dev->readonly) return -EROFS;
    struct ext2_inode inode;
    int result = resolve_path(vol, old_path, &inode);
    if (result < 0) return result;

    char old_dir[256], new_dir[256];
    const char* old_base = NULL, *new_base = NULL;
    struct ext2_inode old_parent, new_parent;
    result = resolve_parent(vol, old_path, old_dir, sizeof(old_dir),
                            &old_base, &old_parent);
    if (result < 0) return result;
    result = resolve_parent(vol, new_path, new_dir, sizeof(new_dir),
                            &new_base, &new_parent);
    if (result < 0) return result;
    if (strlen(new_base) > EXT2_NAME_MAX) return -ENAMETOOLONG;

    bool is_dir = (inode.mode & EXT2_S_IFMT) == EXT2_S_IFDIR;
    if (is_dir && new_parent.ino == inode.ino) return -EINVAL;

    /* destino existente? */
    struct ext2_dirent existing;
    result = dir_scan(vol, &new_parent, new_base, 0, &existing);
    if (result > 0) {
        if (existing.ino == inode.ino) {
            /* mesmo arquivo: renomear in place nao muda nada */
            if (strcmp(old_dir, new_dir) == 0) return 0;
        }
        struct ext2_inode target;
        result = read_inode(vol, existing.ino, &target);
        if (result < 0) return result;
        bool target_dir = (target.mode & EXT2_S_IFMT) == EXT2_S_IFDIR;
        if (target_dir != is_dir) return is_dir ? -ENOTDIR : -EISDIR;
        if (target_dir) {
            bool empty = false;
            result = dir_empty(vol, &target, &empty);
            if (result < 0) return result;
            if (!empty) return -ENOTEMPTY;
        }
        if (target.links <= 1) {
            (void)walk_blocks(vol, &target, 0,
                 (target.size + vol->block_size - 1u) / vol->block_size, true);
            (void)free_inode(vol, target.ino);
        } else {
            target.links--;
            (void)write_inode(vol, &target);
        }
    }

    /* insere no destino e remove da origem */
    result = dir_insert(vol, &new_parent, new_base, inode.ino, inode.mode);
    if (result < 0) return result;

    uint32_t removed = 0;
    result = dir_remove(vol, &old_parent, old_base, &removed);
    if (result < 0) return result;

    if (is_dir && old_parent.ino != new_parent.ino) {
        result = dir_set_dotdot(vol, &inode, new_parent.ino);
        if (result < 0) return result;
        old_parent.links--;
        new_parent.links++;
        (void)write_inode(vol, &old_parent);
        (void)write_inode(vol, &new_parent);
    }
    return 0;
}

/* --------------------------------------------------------- metadados */

int ext2_chmod(struct ext2_vol* vol, const char* path, uint16_t mode) {
    if (vol->dev->readonly) return -EROFS;
    struct ext2_inode inode;
    int result = resolve_path(vol, path, &inode);
    if (result < 0) return result;
    inode.mode = (uint16_t)((inode.mode & EXT2_S_IFMT) | (mode & 07777u));
    return write_inode(vol, &inode);
}

int ext2_chown(struct ext2_vol* vol, const char* path, uint16_t uid,
               uint16_t gid) {
    if (vol->dev->readonly) return -EROFS;
    struct ext2_inode inode;
    int result = resolve_path(vol, path, &inode);
    if (result < 0) return result;
    inode.uid = uid;
    inode.gid = gid;
    return write_inode(vol, &inode);
}

int ext2_permitted(const struct ext2_inode* inode, int want) {
    if (!inode) return 0;
    /* Sem processo (kernel/boot): permite. uid 0: bypass. */
    struct process* current = process_get_current();
    if (!current || current->uid == 0) return 1;
    int shift;
    if (current->uid == inode->uid) shift = 6;
    else if (current->gid == inode->gid) shift = 3;
    else shift = 0;
    return ((inode->mode >> shift) & want) == want;
}

/* ----------------------------------------------------------------- vnode */

static struct vnode_ops g_ext2_ops;

static struct ext2_vnode* ev_of(struct vnode* vn) {
    if (!vn || vn->ops != &g_ext2_ops) return NULL;
    return (struct ext2_vnode*)vn;
}

static ssize_t ev_read(struct vnode* vn, void* buffer, size_t count,
                       int64_t offset) {
    struct ext2_vnode* ev = ev_of(vn);
    if (!ev) return -EINVAL;
    if (offset < 0) return -EINVAL;
    if (ev->vn.type == VNODE_DIR) {
        if (!ext2_permitted(&ev->inode, 4)) return -EACCES;
        return -EISDIR;
    }
    if (!ext2_permitted(&ev->inode, 4)) return -EACCES;
    return ext2_read(ev->vol, &ev->inode, (uint64_t)offset, buffer, count);
}

static ssize_t ev_write(struct vnode* vn, const void* buffer, size_t count,
                        int64_t offset) {
    struct ext2_vnode* ev = ev_of(vn);
    if (!ev) return -EINVAL;
    if (offset < 0) return -EINVAL;
    if (ev->vn.type == VNODE_DIR) return -EISDIR;
    if (!ext2_permitted(&ev->inode, 2)) return -EACCES;
    ssize_t result = ext2_write(ev->vol, &ev->inode, (uint64_t)offset,
                                buffer, count);
    if (result >= 0) {
        ev->vn.size = ev->inode.size > (uint64_t)(size_t)-1
            ? (size_t)-1 : (size_t)ev->inode.size;
    }
    return result;
}

static void ev_dup(struct vnode* vn) {
    struct ext2_vnode* ev = ev_of(vn);
    if (!ev) return;
    spinlock_lock(&ev->vol->lock);
    ev->opens++;
    spinlock_unlock(&ev->vol->lock);
}

static void ev_release(struct vnode* vn) {
    struct ext2_vnode* ev = ev_of(vn);
    if (!ev) return;
    struct ext2_vol* vol = ev->vol;
    bool do_free = false;
    spinlock_lock(&vol->lock);
    if (ev->opens) ev->opens--;
    if (ev->opens == 0) {
        struct ext2_vnode** link = &vol->open_list;
        while (*link && *link != ev) link = &(*link)->next;
        if (*link) *link = ev->next;
        vol->open_nodes--;
        do_free = true;
    }
    spinlock_unlock(&vol->lock);
    if (do_free) kfree(ev);
}

static int ev_readdir_at(struct vnode* vn, size_t index,
                         struct dirent* entry) {
    if (!entry) return -EINVAL;
    struct ext2_vnode* ev = ev_of(vn);
    if (!ev) return -EINVAL;
    if (ev->vn.type != VNODE_DIR) return -ENOTDIR;
    if (!ext2_permitted(&ev->inode, 4)) return -EACCES;
    struct ext2_dirent de;
    int result = ext2_readdir(ev->vol, &ev->inode, index, &de);
    if (result <= 0) return result;
    memset(entry, 0, sizeof(*entry));
    memcpy(entry->d_name, de.name, strlen(de.name) + 1u);
    switch (de.mode & EXT2_S_IFMT) {
        case EXT2_S_IFDIR: entry->d_type = VNODE_DIR; break;
        case EXT2_S_IFLNK: entry->d_type = VNODE_LINK; break;
        default: entry->d_type = VNODE_FILE; break;
    }
    entry->d_ino = de.ino;
    entry->d_off = (uint32_t)(index + 1u);
    entry->d_reclen = (uint16_t)sizeof(*entry);
    return 1;
}

static struct vnode_ops g_ext2_ops = {
    .open = NULL, .close = NULL, .read = ev_read, .write = ev_write,
    .readdir = NULL, .dup = ev_dup, .release = ev_release,
    .readdir_at = ev_readdir_at,
};

struct vnode* ext2_vnode_open(struct ext2_vol* vol, const char* path,
                              int flags, int* error) {
    int ignored;
    if (!error) error = &ignored;
    if (!vol || !path) {
        *error = -EINVAL;
        return NULL;
    }
    if (strlen(path) >= sizeof(((struct vnode*)0)->path)) {
        *error = -ENAMETOOLONG;
        return NULL;
    }

    bool want_write = (flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC);
    struct ext2_inode inode;
    int result = resolve_path(vol, path, &inode);

    if (result < 0 && result != -ENOENT) {
        *error = result;
        return NULL;
    }
    if (result == -ENOENT) {
        if (!(flags & O_CREAT)) {
            *error = -ENOENT;
            return NULL;
        }
        if (vol->dev->readonly) {
            *error = -EROFS;
            return NULL;
        }
        result = ext2_create(vol, path, &inode);
        if (result < 0) {
            *error = result;
            return NULL;
        }
    } else if (flags & O_CREAT) {
        *error = -EEXIST;
        return NULL;
    }

    uint32_t kind = inode.mode & EXT2_S_IFMT;
    if (kind == EXT2_S_IFLNK) {
        /* segue o link (uma vez por componente ja e tratado em resolve_path
         * para caminhos completos; aqui o caminho e o link em si) */
        char target[256];
        int length = ext2_readlink(vol, path, target, sizeof(target));
        if (length < 0) {
            *error = length;
            return NULL;
        }
        return ext2_vnode_open(vol, target, flags, error);
    }
    if (kind != EXT2_S_IFREG && kind != EXT2_S_IFDIR) {
        *error = -ENOTSUP;
        return NULL;
    }
    if (want_write) {
        if (kind == EXT2_S_IFDIR) {
            *error = -EISDIR;
            return NULL;
        }
        if (vol->dev->readonly) {
            *error = -EROFS;
            return NULL;
        }
        if (!ext2_permitted(&inode, 2)) {
            *error = -EACCES;
            return NULL;
        }
        if (flags & O_TRUNC) {
            result = ext2_truncate(vol, &inode, 0);
            if (result < 0) {
                *error = result;
                return NULL;
            }
        }
    } else if (!ext2_permitted(&inode, 4)) {
        *error = -EACCES;
        return NULL;
    }

    struct ext2_vnode* ev = kzalloc(sizeof(*ev));
    if (!ev) {
        *error = -ENOMEM;
        return NULL;
    }
    strcpy(ev->vn.path, path);
    const char* base = ev->vn.path;
    for (const char* c = ev->vn.path; *c; c++)
        if (*c == '/' && c[1]) base = c + 1;
    ev->vn.name = (char*)base;
    ev->vn.type = kind == EXT2_S_IFDIR ? VNODE_DIR : VNODE_FILE;
    ev->vn.ops = &g_ext2_ops;
    ev->vn.data = &ev->inode;
    ev->vn.size = inode.size > (uint64_t)(size_t)-1 ? (size_t)-1
                                                   : (size_t)inode.size;
    ev->inode = inode;
    ev->vol = vol;
    ev->opens = 1;

    spinlock_lock(&vol->lock);
    ev->next = vol->open_list;
    vol->open_list = ev;
    vol->open_nodes++;
    spinlock_unlock(&vol->lock);

    *error = 0;
    return &ev->vn;
}

/* ------------------------------------------------------- cola com o VFS */

static struct vnode* fsop_open(void* fs, const char* rel, int flags, int* err) {
    return ext2_vnode_open((struct ext2_vol*)fs, rel, flags, err);
}

static int fsop_unlink(void* fs, const char* rel) {
    return ext2_unlink((struct ext2_vol*)fs, rel);
}

static int fsop_mkdir(void* fs, const char* rel) {
    return ext2_mkdir((struct ext2_vol*)fs, rel);
}

static int fsop_rmdir(void* fs, const char* rel) {
    return ext2_rmdir((struct ext2_vol*)fs, rel);
}

static int fsop_rename(void* fs, const char* old_rel, const char* new_rel) {
    return ext2_rename((struct ext2_vol*)fs, old_rel, new_rel);
}

static int fsop_sync(void* fs) { return ext2_sync((struct ext2_vol*)fs); }

static int fsop_unmount(void* fs) { return ext2_unmount((struct ext2_vol*)fs); }

static const struct vfs_fsops g_ext2_fsops = {
    .open = fsop_open,
    .unlink = fsop_unlink,
    .mkdir = fsop_mkdir,
    .rmdir = fsop_rmdir,
    .rename = fsop_rename,
    .sync = fsop_sync,
    .unmount = fsop_unmount,
};

int ext2_vfs_mount(struct blkdev* dev, const char* mount_path) {
    if (!mount_path) return -EINVAL;
    struct ext2_vol* vol;
    int result = ext2_mount(dev, &vol);
    if (result < 0) return result;
    result = vfs_mount_fs(mount_path, &g_ext2_fsops, vol);
    if (result < 0) (void)ext2_unmount(vol);
    return result;
}
