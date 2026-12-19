/*
 * fs/ext2.c - ext2 (rev 0/1) read-only driver
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Only reading: regular files and directories. All disk access goes through
 * the block layer (blk_read_bytes), which also checks every access against
 * the device size. On top of that, every block number coming from the
 * superblock, a group descriptor, an inode or an indirect block is validated
 * against s_blocks_count, and every inode number against s_inodes_count, so a
 * corrupted image fails with -EIO instead of reading out of bounds.
 *
 * vnode lifetime: each open allocates a `struct ext2_vnode` on the heap and
 * links it into vol->open_list. `opens` counts descriptors (open starts at 1,
 * `dup` adds one, `release` subtracts one); the node is freed only when it
 * reaches zero, and the volume refuses to unmount while the list is not
 * empty (-EBUSY). A heap node is used instead of a fixed pool because a
 * read-only FS needs no sharing between descriptors and there is no reason
 * to cap how many files can be open at once.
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
#define EXT2_INODE_CORE     128u    /* bytes of an inode that we parse */

#define EXT2_S_IFMT         0xF000u
#define EXT2_S_IFDIR        0x4000u
#define EXT2_S_IFREG        0x8000u
#define EXT2_S_IFLNK        0xA000u

#define EXT2_GOOD_OLD_REV   0u
#define EXT2_DYNAMIC_REV    1u
#define EXT2_GOOD_OLD_INODE_SIZE 128u
#define EXT2_GOOD_OLD_FIRST_INO  11u

#define EXT2_FEATURE_INCOMPAT_FILETYPE  0x0002u
#define EXT2_FEATURE_INCOMPAT_FLEX_BG   0x0200u
#define EXT2_FEATURE_RO_COMPAT_LARGE_FILE 0x0002u
#define EXT2_FEATURE_RO_COMPAT_BIGALLOC   0x0200u

struct ext2_vnode {
    struct vnode vn;            /* first member: cast is direct */
    struct ext2_inode inode;
    struct ext2_vol* vol;
    size_t opens;               /* descriptors pointing at this vnode */
    struct ext2_vnode* next;    /* vol->open_list */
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
    uint64_t gd_offset;         /* byte offset of the group descriptor table */
    size_t open_nodes;          /* live vnodes (protected by `lock`) */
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

static uint64_t fs_bytes(const struct ext2_vol* vol) {
    return (uint64_t)vol->blocks_count * vol->block_size;
}

/* Le um bloco do FS inteiro para `buf`. O numero ja vem validado contra o
 * tamanho do dispositivo pelo chamador (blocks_count <= device size). */
static int read_block(const struct ext2_vol* vol, uint32_t block, void* buf) {
    if (block == 0 || block >= vol->blocks_count) return -EIO;
    return blk_read_bytes(vol->dev, (uint64_t)block * vol->block_size, buf,
                          vol->block_size);
}

/* ----------------------------------------------------------------- mount */

static int read_inode(const struct ext2_vol* vol, uint32_t ino,
                      struct ext2_inode* out);

int ext2_mount(struct blkdev* dev, struct ext2_vol** out) {
    if (!dev || !out) return -EINVAL;
    *out = NULL;

    uint8_t sb[1024];
    int result = blk_read_bytes(dev, EXT2_SUPER_OFFSET, sb, sizeof(sb));
    if (result < 0) return result;
    if (le16(sb + 56) != EXT2_SUPER_MAGIC) return -ENOEXEC;

    uint32_t log_block = le32(sb + 24);
    if (log_block > 2u) return -EINVAL;             /* 1/2/4 KiB only */
    uint32_t block_size = 1024u << log_block;
    uint32_t blocks_count = le32(sb + 4);
    uint32_t inodes_count = le32(sb + 0);
    uint32_t first_data = le32(sb + 20);
    uint32_t blocks_per_group = le32(sb + 32);
    uint32_t inodes_per_group = le32(sb + 40);

    if (blocks_count < 1u || inodes_count < 2u || blocks_per_group == 0u ||
        inodes_per_group == 0u)
        return -EINVAL;
    /* ext2 requires exactly one block before the first group on 1 KiB
     * volumes, and none on larger block sizes. */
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
        /* The spec allows larger inodes; only the first 128 bytes are
         * parsed, so small inodes are safe too (missing fields read as
         * zero) and larger ones are simply skipped. */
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

    klog_info("ext2", "%s: %u blocks de %u bytes, %u inodes, inode de %u bytes",
              dev->name, (unsigned)blocks_count, (unsigned)block_size,
              (unsigned)inodes_count, (unsigned)inode_size);
    *out = vol;
    return 0;
}

int ext2_unmount(struct ext2_vol* vol) {
    if (!vol) return -EINVAL;
    spinlock_lock(&vol->lock);
    size_t open_nodes = vol->open_nodes;
    spinlock_unlock(&vol->lock);
    if (open_nodes) return -EBUSY;
    kfree(vol);
    return 0;
}

int ext2_sync(struct ext2_vol* vol) {
    return vol ? 0 : -EINVAL;       /* read-only: nothing to write back */
}

/* ------------------------------------------------------------------ inode */

/* Inode `ino` (1-based). Valida o descritor de grupo, o bloco da tabela e o
 * deslocamento contra o tamanho do FS antes de ler. */
static int read_inode(const struct ext2_vol* vol, uint32_t ino,
                      struct ext2_inode* out) {
    if (!vol || !out) return -EINVAL;
    if (ino == 0u || ino > vol->inodes_count) return -EIO;
    uint32_t group = (ino - 1u) / vol->inodes_per_group;
    uint32_t index = (ino - 1u) % vol->inodes_per_group;
    if (group >= vol->groups) return -EIO;

    uint8_t gd[EXT2_GD_SIZE];
    int result = blk_read_bytes(vol->dev,
                                vol->gd_offset + (uint64_t)group * EXT2_GD_SIZE,
                                gd, sizeof(gd));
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
    out->links = le16(raw + 26);
    out->size = le32(raw + 4);
    if ((out->mode & EXT2_S_IFMT) == EXT2_S_IFREG &&
        vol->rev == EXT2_DYNAMIC_REV &&
        (vol->ro_compat & EXT2_FEATURE_RO_COMPAT_LARGE_FILE) &&
        want >= 112u)
        out->size |= (uint64_t)le32(raw + 108) << 32;
    if (want >= 100u)
        for (uint32_t i = 0; i < 15u; i++) out->blocks[i] = le32(raw + 40 + i * 4u);
    return 0;
}

/* ------------------------------------------------------- mapeamento bloco */

/* Le a entrada `index` do bloco de ponteiros `block`. `block == 0` e um
 * buraco (arquivo esparso): devolve 0 sem ler. */
static int inode_pointer(const struct ext2_vol* vol, uint32_t block,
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

/* Bloco logico -> bloco fisico (0 = buraco). Indireto triplo: -ENOTSUP. */
static int ext2_bmap(const struct ext2_vol* vol,
                     const struct ext2_inode* inode, uint64_t logical,
                     uint32_t* out) {
    uint32_t per = vol->block_size / 4u;
    uint32_t block = 0;
    int result;
    if (logical < 12u) {
        block = inode->blocks[logical];
    } else if (logical < 12u + per) {
        result = inode_pointer(vol, inode->blocks[12],
                               (uint32_t)(logical - 12u), &block);
        if (result < 0) return result;
    } else if (logical < 12u + per + (uint64_t)per * per) {
        uint64_t index = logical - 12u - per;
        result = inode_pointer(vol, inode->blocks[13],
                               (uint32_t)(index / per), &block);
        if (result < 0) return result;
        result = inode_pointer(vol, block, (uint32_t)(index % per), &block);
        if (result < 0) return result;
    } else {
        return -ENOTSUP;
    }
    if (block == 0u) {
        *out = 0;                   /* sparse hole */
        return 0;
    }
    if (block >= vol->blocks_count) return -EIO;
    *out = block;
    return 0;
}

/* -------------------------------------------------------------- leitura */

ssize_t ext2_read(struct ext2_vol* vol, const struct ext2_inode* inode,
                  uint64_t offset, void* buf, size_t count) {
    if (!vol || !inode || (!buf && count)) return -EINVAL;
    if ((inode->mode & EXT2_S_IFMT) == EXT2_S_IFDIR) return -EISDIR;
    if (offset >= inode->size) return 0;
    if ((uint64_t)count > inode->size - offset)
        count = (size_t)(inode->size - offset);
    if (count > 0x7FFFFFFFu) count = 0x7FFFFFFFu;   /* ssize_t may be 32-bit */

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

/* ----------------------------------------------------------- diretorios */

/* Percorre as entradas de `dir`. Com `name` != NULL procura esse nome
 * ("." e ".." inclusive); com `name` == NULL procura a entrada visivel de
 * numero `index` (entradas livres, "." e ".." sao puladas). Devolve 1 se
 * achou (preenche `out`), 0 no fim, -errno em erro. Cada rec_len e validado,
 * o que garante progresso (rec_len >= 8) e fim no bloco. */
static int dir_scan(struct ext2_vol* vol, const struct ext2_inode* dir,
                    const char* name, size_t index,
                    struct ext2_dirent* out) {
    if ((dir->mode & EXT2_S_IFMT) != EXT2_S_IFDIR) return -ENOTDIR;
    uint64_t total = fs_bytes(vol);
    if (dir->size > total) return -EIO;     /* diretorio nao pode ser esparso */
    uint64_t nblocks = (dir->size + vol->block_size - 1u) / vol->block_size;
    size_t seen = 0;
    for (uint64_t lb = 0; lb < nblocks; lb++) {
        uint32_t phys;
        int result = ext2_bmap(vol, dir, lb, &phys);
        if (result < 0) return result;
        if (phys == 0u) return -EIO;        /* buraco em diretorio */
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

/* ------------------------------------------------------------- caminhos */

/* Resolve `path` a partir do inode 2. "." e ".." sao tratados pelo proprio
 * conteudo do diretorio (".." da raiz aponta para a raiz). */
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

int ext2_lookup(struct ext2_vol* vol, const char* path, struct ext2_inode* out) {
    return resolve_path(vol, path, out);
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
    return ext2_read(ev->vol, &ev->inode, (uint64_t)offset, buffer, count);
}

static ssize_t ev_write(struct vnode* vn, const void* buffer, size_t count,
                        int64_t offset) {
    struct ext2_vnode* ev = ev_of(vn);
    (void)buffer; (void)count; (void)offset;
    if (!ev) return -EINVAL;
    if (ev->vn.type == VNODE_DIR) return -EISDIR;
    return -EROFS;                  /* read-only filesystem */
}

static void ev_dup(struct vnode* vn) {
    struct ext2_vnode* ev = ev_of(vn);
    if (!ev) return;
    spinlock_lock(&ev->vol->lock);
    ev->opens++;
    spinlock_unlock(&ev->vol->lock);
}

/* Last descriptor: unlink from the volume list and free. The volume can only
 * be unmounted when this list is empty, so `vol` is valid here. */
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
    struct ext2_inode inode;
    int result = resolve_path(vol, path, &inode);
    if (result < 0) {
        if (result == -ENOENT && (flags & O_CREAT)) result = -EROFS;
        *error = result;
        return NULL;
    }
    uint32_t kind = inode.mode & EXT2_S_IFMT;
    bool want_write = (flags & O_ACCMODE) != O_RDONLY || (flags & O_TRUNC);
    if (want_write) {
        if (kind == EXT2_S_IFDIR) {
            *error = -EISDIR;
            return NULL;
        }
        *error = -EROFS;
        return NULL;
    }
    if (kind != EXT2_S_IFREG && kind != EXT2_S_IFDIR) {
        *error = -ENOTSUP;          /* symlinks and special files */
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

static int fsop_sync(void* fs) { return ext2_sync((struct ext2_vol*)fs); }

static int fsop_unmount(void* fs) { return ext2_unmount((struct ext2_vol*)fs); }

static const struct vfs_fsops g_ext2_fsops = {
    .open = fsop_open,
    .unlink = NULL,
    .mkdir = NULL,
    .rmdir = NULL,
    .rename = NULL,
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
