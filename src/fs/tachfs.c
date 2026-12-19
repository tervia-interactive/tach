/*
 * fs/tachfs.c - tach native filesystem (extents + metadata journal)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Layout (512-byte blocks):
 *   0                 superblock
 *   1..N              journal (header + up to 8 data blocks)
 *   inode_bitmap      one block
 *   block_bitmap      ceil(total_blocks / 4096) blocks
 *   inode_table       inode_count / 8 blocks
 *   data              extents
 *
 * Every metadata change goes through a write-ahead transaction: the target
 * blocks are copied to the journal, a commit record is written, and only
 * then are they checkpointed to their final locations. A crash before the
 * commit loses the transaction; a crash after it replays it on mount.
 */
#include <fs/tachfs.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#ifdef TACH_HOST_TEST
#else
#include <drivers/block/blk.h>
#include <fs/vfs.h>
#include <mm/kheap.h>
#endif

#define INODES_PER_BLOCK (TACHFS_BLOCK_SIZE / sizeof(struct tachfs_inode))
#define DIRENTS_PER_BLOCK (TACHFS_BLOCK_SIZE / sizeof(struct tachfs_dirent))

struct tachfs_txn {
    bool active;
    uint32_t count;
    uint32_t targets[TACHFS_MAX_TXN_BLOCKS];
    uint8_t data[TACHFS_MAX_TXN_BLOCKS][TACHFS_BLOCK_SIZE];
};

struct tachfs_volume {
    struct tachfs_io io;
    struct tachfs_super super;
    struct tachfs_txn txn;
};

/* ------------------------------------------------------------ primitives */

uint32_t tachfs_checksum(const void* data, size_t length) {
    const uint8_t* bytes = (const uint8_t*)data;
    uint32_t hash = 2166136261u;
    for (size_t i = 0; i < length; i++) {
        hash ^= bytes[i];
        hash *= 16777619u;
    }
    return hash;
}

static int block_read(struct tachfs_volume* volume, uint32_t block,
                      void* buffer) {
    if (block >= volume->super.total_blocks) return -EINVAL;
    return volume->io.read(volume->io.context, block, buffer);
}

static int block_write(struct tachfs_volume* volume, uint32_t block,
                       const void* buffer) {
    if (block >= volume->super.total_blocks) return -EINVAL;
    return volume->io.write(volume->io.context, block, buffer);
}

/* ------------------------------------------------------------- journal */

static int txn_begin(struct tachfs_volume* volume) {
    if (volume->txn.active) return -EBUSY;
    volume->txn.active = true;
    volume->txn.count = 0;
    return 0;
}

static void txn_abort(struct tachfs_volume* volume) {
    volume->txn.active = false;
    volume->txn.count = 0;
}

static int txn_read(struct tachfs_volume* volume, uint32_t block,
                    void* buffer) {
    if (volume->txn.active) {
        for (uint32_t i = 0; i < volume->txn.count; i++)
            if (volume->txn.targets[i] == block) {
                memcpy(buffer, volume->txn.data[i], TACHFS_BLOCK_SIZE);
                return 0;
            }
    }
    return block_read(volume, block, buffer);
}

static int txn_add(struct tachfs_volume* volume, uint32_t block,
                   const void* buffer) {
    if (!volume->txn.active) return -EINVAL;
    for (uint32_t i = 0; i < volume->txn.count; i++)
        if (volume->txn.targets[i] == block) {
            memcpy(volume->txn.data[i], buffer, TACHFS_BLOCK_SIZE);
            return 0;
        }
    if (volume->txn.count >= TACHFS_MAX_TXN_BLOCKS) return -ENOSPC;
    volume->txn.targets[volume->txn.count] = block;
    memcpy(volume->txn.data[volume->txn.count], buffer, TACHFS_BLOCK_SIZE);
    volume->txn.count++;
    return 0;
}

static void super_checksum(struct tachfs_super* super) {
    super->checksum = 0;
    super->checksum = tachfs_checksum(super, sizeof(*super));
}

static int txn_write_super(struct tachfs_volume* volume) {
    super_checksum(&volume->super);
    return txn_add(volume, 0, &volume->super);
}

static int journal_read_header(struct tachfs_volume* volume,
                               struct tachfs_journal_header* header) {
    uint8_t buffer[TACHFS_BLOCK_SIZE];
    int result = block_read(volume, volume->super.journal_start, buffer);
    if (result < 0) return result;
    memcpy(header, buffer, sizeof(*header));
    return 0;
}

static int journal_write_header(struct tachfs_volume* volume,
                                const struct tachfs_journal_header* header) {
    uint8_t buffer[TACHFS_BLOCK_SIZE];
    memset(buffer, 0, sizeof(buffer));
    memcpy(buffer, header, sizeof(*header));
    return block_write(volume, volume->super.journal_start, buffer);
}

static int txn_commit(struct tachfs_volume* volume) {
    struct tachfs_txn* txn = &volume->txn;
    if (!txn->active) return -EINVAL;
    if (!txn->count) {
        txn_abort(volume);
        return 0;
    }
    struct tachfs_journal_header header;
    memset(&header, 0, sizeof(header));
    header.magic = TACHFS_JOURNAL_MAGIC;
    header.sequence = volume->super.generation + 1;
    header.count = txn->count;
    for (uint32_t i = 0; i < txn->count; i++) {
        header.targets[i] = txn->targets[i];
        header.checksums[i] = tachfs_checksum(txn->data[i], TACHFS_BLOCK_SIZE);
    }
    header.header_checksum = tachfs_checksum(&header,
                                            offsetof(struct tachfs_journal_header, header_checksum));
    int result = journal_write_header(volume, &header);
    for (uint32_t i = 0; result == 0 && i < txn->count; i++)
        result = block_write(volume, volume->super.journal_start + 1 + i,
                             txn->data[i]);
    if (result == 0) {
        header.commit = TACHFS_JOURNAL_COMMIT;
        header.header_checksum = tachfs_checksum(&header,
            offsetof(struct tachfs_journal_header, header_checksum));
        result = journal_write_header(volume, &header);
    }
    for (uint32_t i = 0; result == 0 && i < txn->count; i++)
        result = block_write(volume, txn->targets[i], txn->data[i]);
    if (result == 0) {
        header.magic = 0;
        header.commit = 0;
        header.header_checksum = 0;
        result = journal_write_header(volume, &header);
    }
    txn_abort(volume);
    return result;
}

/* Replays a committed transaction, then clears the journal. */
static int journal_recover(struct tachfs_volume* volume) {
    struct tachfs_journal_header header;
    int result = journal_read_header(volume, &header);
    if (result < 0) return result;
    if (header.magic != TACHFS_JOURNAL_MAGIC ||
        header.commit != TACHFS_JOURNAL_COMMIT)
        return 0;
    if (header.count > TACHFS_MAX_TXN_BLOCKS) return -EINVAL;
    uint32_t saved = header.header_checksum;
    header.header_checksum = 0;
    if (tachfs_checksum(&header,
            offsetof(struct tachfs_journal_header, header_checksum)) != saved)
        return -EINVAL;
    for (uint32_t i = 0; i < header.count; i++) {
        uint8_t buffer[TACHFS_BLOCK_SIZE];
        result = block_read(volume, volume->super.journal_start + 1 + i, buffer);
        if (result < 0) return result;
        if (tachfs_checksum(buffer, TACHFS_BLOCK_SIZE) != header.checksums[i])
            return -EINVAL;
        result = block_write(volume, header.targets[i], buffer);
        if (result < 0) return result;
    }
    memset(&header, 0, sizeof(header));
    return journal_write_header(volume, &header);
}

/* ------------------------------------------------------------- super/inode */

static int super_read(struct tachfs_volume* volume) {
    uint8_t buffer[TACHFS_BLOCK_SIZE];
    int result = volume->io.read(volume->io.context, 0, buffer);
    if (result < 0) return result;
    memcpy(&volume->super, buffer, sizeof(volume->super));
    if (volume->super.magic != TACHFS_MAGIC ||
        volume->super.version != TACHFS_VERSION ||
        volume->super.block_size != TACHFS_BLOCK_SIZE)
        return -ENOEXEC;
    uint32_t saved = volume->super.checksum;
    super_checksum(&volume->super);
    if (volume->super.checksum != saved) return -EIO;
    volume->super.checksum = saved;
    return 0;
}

static int inode_location(struct tachfs_volume* volume, uint32_t ino,
                          uint32_t* block, uint32_t* offset) {
    if (ino == 0 || ino > volume->super.inode_count) return -EINVAL;
    uint32_t index = ino - 1;
    *block = volume->super.inode_table + index / INODES_PER_BLOCK;
    *offset = (index % INODES_PER_BLOCK) * sizeof(struct tachfs_inode);
    return 0;
}

static int inode_read(struct tachfs_volume* volume, uint32_t ino,
                      struct tachfs_inode* out) {
    uint32_t block, offset;
    int result = inode_location(volume, ino, &block, &offset);
    if (result < 0) return result;
    uint8_t buffer[TACHFS_BLOCK_SIZE];
    result = txn_read(volume, block, buffer);
    if (result < 0) return result;
    memcpy(out, buffer + offset, sizeof(*out));
    return 0;
}

static int inode_write(struct tachfs_volume* volume, uint32_t ino,
                       struct tachfs_inode* inode) {
    uint32_t block, offset;
    int result = inode_location(volume, ino, &block, &offset);
    if (result < 0) return result;
    inode->checksum = 0;
    inode->checksum = tachfs_checksum(inode, sizeof(*inode));
    uint8_t buffer[TACHFS_BLOCK_SIZE];
    result = txn_read(volume, block, buffer);
    if (result < 0) return result;
    memcpy(buffer + offset, inode, sizeof(*inode));
    return txn_add(volume, block, buffer);
}

/* ---------------------------------------------------------------- bitmaps */

static int bitmap_get(struct tachfs_volume* volume, uint32_t start,
                      uint32_t index, bool* used) {
    uint32_t byte = index / 8;
    uint32_t block = start + byte / TACHFS_BLOCK_SIZE;
    uint32_t offset = byte % TACHFS_BLOCK_SIZE;
    uint8_t buffer[TACHFS_BLOCK_SIZE];
    int result = txn_read(volume, block, buffer);
    if (result < 0) return result;
    *used = (buffer[offset] & (1u << (index % 8))) != 0;
    return 0;
}

static int bitmap_set(struct tachfs_volume* volume, uint32_t start,
                      uint32_t index, bool used) {
    uint32_t byte = index / 8;
    uint32_t block = start + byte / TACHFS_BLOCK_SIZE;
    uint32_t offset = byte % TACHFS_BLOCK_SIZE;
    uint8_t buffer[TACHFS_BLOCK_SIZE];
    int result = txn_read(volume, block, buffer);
    if (result < 0) return result;
    if (used) buffer[offset] |= (uint8_t)(1u << (index % 8));
    else buffer[offset] &= (uint8_t)~(1u << (index % 8));
    return txn_add(volume, block, buffer);
}

static int bitmap_alloc(struct tachfs_volume* volume, uint32_t start,
                        uint32_t limit, uint32_t* out) {
    for (uint32_t index = 0; index < limit; index++) {
        bool used = true;
        int result = bitmap_get(volume, start, index, &used);
        if (result < 0) return result;
        if (used) continue;
        result = bitmap_set(volume, start, index, true);
        if (result < 0) return result;
        *out = index;
        return 0;
    }
    return -ENOSPC;
}

/* ----------------------------------------------------------- block mapping */

static int extent_sum(const struct tachfs_inode* inode) {
    uint32_t total = 0;
    for (int i = 0; i < inode->extent_count && i < TACHFS_MAX_EXTENTS; i++)
        total += inode->extents[i].count;
    return (int)total;
}

static int block_alloc(struct tachfs_volume* volume, uint32_t* out) {
    uint32_t block = 0;
    int result = bitmap_alloc(volume, volume->super.block_bitmap,
                              volume->super.total_blocks, &block);
    if (result < 0) return result;
    if (block < volume->super.data_start) {
        /* Metadata blocks are pre-marked; this is a corrupt bitmap. */
        bitmap_set(volume, volume->super.block_bitmap, block, false);
        return -EIO;
    }
    if (volume->super.free_blocks) volume->super.free_blocks--;
    *out = block;
    return 0;
}

static int block_free(struct tachfs_volume* volume, uint32_t block) {
    if (block < volume->super.data_start || block >= volume->super.total_blocks)
        return -EINVAL;
    bool used = false;
    int result = bitmap_get(volume, volume->super.block_bitmap, block, &used);
    if (result < 0) return result;
    if (!used) return 0;
    result = bitmap_set(volume, volume->super.block_bitmap, block, false);
    if (result < 0) return result;
    volume->super.free_blocks++;
    return 0;
}

/* Maps file-relative block `index`, optionally allocating it. Updates the
 * in-memory inode (the caller must persist it in the same transaction). */
static int inode_block(struct tachfs_volume* volume,
                       struct tachfs_inode* inode, uint32_t index,
                       bool allocate, uint32_t* out) {
    uint32_t remaining = index;
    for (int i = 0; i < inode->extent_count && i < TACHFS_MAX_EXTENTS; i++) {
        if (remaining < inode->extents[i].count) {
            *out = inode->extents[i].start + remaining;
            return 0;
        }
        remaining -= inode->extents[i].count;
    }
    if (!allocate) return -ENOENT;
    uint32_t block = 0;
    int result = block_alloc(volume, &block);
    if (result < 0) return result;
    if (inode->extent_count) {
        struct tachfs_extent* last =
            &inode->extents[inode->extent_count - 1];
        if (last->start + last->count == block) {
            last->count++;
            *out = block;
            return 0;
        }
    }
    if (inode->extent_count >= TACHFS_MAX_EXTENTS) {
        (void)block_free(volume, block);
        return -ENOSPC;
    }
    inode->extents[inode->extent_count].start = block;
    inode->extents[inode->extent_count].count = 1;
    inode->extent_count++;
    *out = block;
    return 0;
}

/* Reads count bytes; returns bytes read or -errno. */
static int file_read_count(struct tachfs_volume* volume, uint32_t ino,
                           uint32_t offset, void* buffer, size_t count) {
    struct tachfs_inode inode;
    int result = inode_read(volume, ino, &inode);
    if (result < 0) return result;
    uint8_t* out = (uint8_t*)buffer;
    size_t done = 0;
    while (done < count && offset + done < inode.size) {
        uint32_t position = offset + (uint32_t)done;
        uint32_t index = position / TACHFS_BLOCK_SIZE;
        uint32_t within = position % TACHFS_BLOCK_SIZE;
        uint32_t block;
        result = inode_block(volume, &inode, index, false, &block);
        if (result < 0) break;
        uint8_t data[TACHFS_BLOCK_SIZE];
        result = txn_read(volume, block, data);
        if (result < 0) return result;
        size_t chunk = TACHFS_BLOCK_SIZE - within;
        if (chunk > count - done) chunk = count - done;
        if (chunk > inode.size - position) chunk = inode.size - position;
        memcpy(out + done, data + within, chunk);
        done += chunk;
    }
    return (int)done;
}

/* Writes count bytes (extending the file); metadata is journaled, data
 * blocks are written directly. Returns bytes written or -errno. */
static int file_write(struct tachfs_volume* volume, uint32_t ino,
                      uint32_t offset, const void* buffer, size_t count) {
    struct tachfs_inode inode;
    int result = inode_read(volume, ino, &inode);
    if (result < 0) return result;
    result = txn_begin(volume);
    if (result < 0) return result;
    const uint8_t* in = (const uint8_t*)buffer;
    size_t done = 0;
    while (done < count) {
        uint32_t position = offset + (uint32_t)done;
        uint32_t index = position / TACHFS_BLOCK_SIZE;
        uint32_t within = position % TACHFS_BLOCK_SIZE;
        uint32_t block;
        result = inode_block(volume, &inode, index, true, &block);
        if (result < 0) { txn_abort(volume); return result; }
        uint8_t data[TACHFS_BLOCK_SIZE];
        result = txn_read(volume, block, data);
        if (result < 0) { txn_abort(volume); return result; }
        size_t chunk = TACHFS_BLOCK_SIZE - within;
        if (chunk > count - done) chunk = count - done;
        memcpy(data + within, in + done, chunk);
        result = block_write(volume, block, data);
        if (result < 0) { txn_abort(volume); return result; }
        done += chunk;
    }
    if (offset + done > inode.size) inode.size = offset + (uint32_t)done;
    inode.blocks = (uint32_t)extent_sum(&inode);
    result = inode_write(volume, ino, &inode);
    if (result == 0) result = txn_write_super(volume);
    if (result < 0) { txn_abort(volume); return result; }
    result = txn_commit(volume);
    return result < 0 ? result : (int)done;
}

static int inode_truncate(struct tachfs_volume* volume, uint32_t ino) {
    struct tachfs_inode inode;
    int result = inode_read(volume, ino, &inode);
    if (result < 0) return result;
    result = txn_begin(volume);
    if (result < 0) return result;
    for (int i = 0; i < inode.extent_count && i < TACHFS_MAX_EXTENTS; i++) {
        for (uint32_t j = 0; j < inode.extents[i].count; j++) {
            result = block_free(volume, inode.extents[i].start + j);
            if (result < 0) { txn_abort(volume); return result; }
        }
    }
    inode.extent_count = 0;
    inode.size = 0;
    inode.blocks = 0;
    memset(inode.extents, 0, sizeof(inode.extents));
    result = inode_write(volume, ino, &inode);
    if (result == 0) result = txn_write_super(volume);
    if (result < 0) { txn_abort(volume); return result; }
    return txn_commit(volume);
}

/* ------------------------------------------------------------- diretorios */

static int dir_lookup(struct tachfs_volume* volume, uint32_t dir_ino,
                      const char* name, uint32_t* out_ino) {
    struct tachfs_inode dir;
    int result = inode_read(volume, dir_ino, &dir);
    if (result < 0) return result;
    if ((dir.mode & TACHFS_TYPE_MASK) != TACHFS_TYPE_DIR) return -ENOTDIR;
    size_t length = strlen(name);
    if (length > TACHFS_NAME_MAX) return -ENAMETOOLONG;
    uint32_t blocks = (dir.size + TACHFS_BLOCK_SIZE - 1) / TACHFS_BLOCK_SIZE;
    for (uint32_t index = 0; index < blocks; index++) {
        uint32_t block;
        result = inode_block(volume, &dir, index, false, &block);
        if (result < 0) break;
        struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
        result = txn_read(volume, block, entries);
        if (result < 0) return result;
        for (size_t i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (!entries[i].inode) continue;
            if (entries[i].name_length != length) continue;
            if (memcmp(entries[i].name, name, length) != 0) continue;
            *out_ino = entries[i].inode;
            return 0;
        }
    }
    return -ENOENT;
}

/* Finds (or creates) a directory slot for `name`. */
static int dir_slot(struct tachfs_volume* volume, uint32_t dir_ino,
                    const char* name, bool create, uint32_t* out_block,
                    uint32_t* out_index) {
    struct tachfs_inode dir;
    int result = inode_read(volume, dir_ino, &dir);
    if (result < 0) return result;
    size_t length = strlen(name);
    if (!length || length > TACHFS_NAME_MAX) return -ENAMETOOLONG;
    uint32_t blocks = dir.size / TACHFS_BLOCK_SIZE;
    for (uint32_t index = 0; index < blocks; index++) {
        uint32_t block;
        result = inode_block(volume, &dir, index, false, &block);
        if (result < 0) break;
        struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
        result = txn_read(volume, block, entries);
        if (result < 0) return result;
        for (size_t i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (entries[i].inode) continue;
            *out_block = block;
            *out_index = (uint32_t)i;
            return 0;
        }
    }
    if (!create) return -ENOSPC;
    /* Append a directory block. The caller already owns a transaction. */
    uint32_t block;
    result = inode_block(volume, &dir, blocks, true, &block);
    if (result < 0) return result;
    uint8_t zero[TACHFS_BLOCK_SIZE];
    memset(zero, 0, sizeof(zero));
    result = block_write(volume, block, zero);
    if (result < 0) return result;
    dir.size += TACHFS_BLOCK_SIZE;
    dir.blocks = (uint32_t)extent_sum(&dir);
    result = inode_write(volume, dir_ino, &dir);
    if (result < 0) return result;
    *out_block = block;
    *out_index = 0;
    return 0;
}

static int dir_add(struct tachfs_volume* volume, uint32_t dir_ino,
                   const char* name, uint32_t ino, uint8_t type) {
    uint32_t block, index;
    int result = dir_slot(volume, dir_ino, name, true, &block, &index);
    if (result < 0) return result;
    struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
    result = txn_read(volume, block, entries);
    if (result < 0) return result;
    entries[index].inode = ino;
    entries[index].name_length = (uint8_t)strlen(name);
    entries[index].type = type;
    memset(entries[index].name, 0, sizeof(entries[index].name));
    memcpy(entries[index].name, name, entries[index].name_length);
    return txn_add(volume, block, entries);
}

static int dir_remove(struct tachfs_volume* volume, uint32_t dir_ino,
                      const char* name, uint32_t* removed_ino) {
    struct tachfs_inode dir;
    int result = inode_read(volume, dir_ino, &dir);
    if (result < 0) return result;
    size_t length = strlen(name);
    uint32_t blocks = dir.size / TACHFS_BLOCK_SIZE;
    for (uint32_t index = 0; index < blocks; index++) {
        uint32_t block;
        result = inode_block(volume, &dir, index, false, &block);
        if (result < 0) break;
        struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
        result = txn_read(volume, block, entries);
        if (result < 0) return result;
        for (size_t i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (!entries[i].inode) continue;
            if (entries[i].name_length != length) continue;
            if (memcmp(entries[i].name, name, length) != 0) continue;
            *removed_ino = entries[i].inode;
            memset(&entries[i], 0, sizeof(entries[i]));
            return txn_add(volume, block, entries);
        }
    }
    return -ENOENT;
}

/* --------------------------------------------------------------- criacao */

static int inode_alloc(struct tachfs_volume* volume, uint16_t mode,
                       uint32_t* out_ino) {
    uint32_t index = 0;
    int result = bitmap_alloc(volume, volume->super.inode_bitmap,
                              volume->super.inode_count, &index);
    if (result < 0) return result;
    uint32_t ino = index + 1;
    struct tachfs_inode inode;
    memset(&inode, 0, sizeof(inode));
    inode.mode = mode;
    inode.links = 1;
    result = inode_write(volume, ino, &inode);
    if (result < 0) return result;
    if (volume->super.free_inodes) volume->super.free_inodes--;
    *out_ino = ino;
    return 0;
}

/* Creates name under parent with the given mode (and initializes "."/".."
 * for directories). */
static int create_entry(struct tachfs_volume* volume, uint32_t parent,
                        const char* name, uint16_t mode, uint32_t* out_ino) {
    uint32_t existing = 0;
    if (dir_lookup(volume, parent, name, &existing) == 0) return -EEXIST;
    int result = txn_begin(volume);
    if (result < 0) return result;
    uint32_t ino = 0;
    result = inode_alloc(volume, mode, &ino);
    if (result < 0) { txn_abort(volume); return result; }
    if ((mode & TACHFS_TYPE_MASK) == TACHFS_TYPE_DIR) {
        struct tachfs_inode inode;
        result = inode_read(volume, ino, &inode);
        if (result < 0) { txn_abort(volume); return result; }
        inode.links = 2; /* parent entry + "." */
        uint32_t block;
        result = inode_block(volume, &inode, 0, true, &block);
        if (result < 0) { txn_abort(volume); return result; }
        struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
        memset(entries, 0, sizeof(entries));
        entries[0].inode = ino;
        entries[0].name_length = 1;
        entries[0].type = 2;
        entries[0].name[0] = '.';
        entries[1].inode = parent;
        entries[1].name_length = 2;
        entries[1].type = 2;
        entries[1].name[0] = '.';
        entries[1].name[1] = '.';
        result = block_write(volume, block, entries);
        if (result < 0) { txn_abort(volume); return result; }
        inode.size = TACHFS_BLOCK_SIZE;
        inode.blocks = 1;
        result = inode_write(volume, ino, &inode);
        if (result < 0) { txn_abort(volume); return result; }
        struct tachfs_inode parent_inode;
        result = inode_read(volume, parent, &parent_inode);
        if (result < 0) { txn_abort(volume); return result; }
        parent_inode.links++;
        result = inode_write(volume, parent, &parent_inode);
        if (result < 0) { txn_abort(volume); return result; }
    }
    uint8_t type = (mode & TACHFS_TYPE_MASK) == TACHFS_TYPE_DIR ? 2 :
                   (mode & TACHFS_TYPE_MASK) == TACHFS_TYPE_LINK ? 3 : 1;
    result = dir_add(volume, parent, name, ino, type);
    if (result < 0) { txn_abort(volume); return result; }
    result = txn_write_super(volume);
    if (result < 0) { txn_abort(volume); return result; }
    result = txn_commit(volume);
    if (result < 0) return result;
    *out_ino = ino;
    return 0;
}

/* Removes a directory entry and releases the inode when its link count
 * reaches zero. */
static int remove_entry(struct tachfs_volume* volume, uint32_t parent,
                        const char* name) {
    int result = txn_begin(volume);
    if (result < 0) return result;
    uint32_t ino = 0;
    result = dir_remove(volume, parent, name, &ino);
    if (result < 0) { txn_abort(volume); return result; }
    struct tachfs_inode inode;
    result = inode_read(volume, ino, &inode);
    if (result < 0) { txn_abort(volume); return result; }
    if ((inode.mode & TACHFS_TYPE_MASK) == TACHFS_TYPE_DIR) {
        /* rmdir only on an empty directory (besides "." and ".."). */
        uint32_t blocks = inode.size / TACHFS_BLOCK_SIZE;
        for (uint32_t index = 0; index < blocks; index++) {
            uint32_t block;
            result = inode_block(volume, &inode, index, false, &block);
            if (result < 0) break;
            struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
            result = txn_read(volume, block, entries);
            if (result < 0) { txn_abort(volume); return result; }
            for (size_t i = 0; i < DIRENTS_PER_BLOCK; i++) {
                if (!entries[i].inode) continue;
                if (entries[i].name_length == 1 && entries[i].name[0] == '.')
                    continue;
                if (entries[i].name_length == 2 &&
                    entries[i].name[0] == '.' && entries[i].name[1] == '.')
                    continue;
                txn_abort(volume);
                return -ENOTEMPTY;
            }
        }
        inode.links = 0;
        struct tachfs_inode parent_inode;
        result = inode_read(volume, parent, &parent_inode);
        if (result < 0) { txn_abort(volume); return result; }
        if (parent_inode.links) parent_inode.links--;
        result = inode_write(volume, parent, &parent_inode);
        if (result < 0) { txn_abort(volume); return result; }
    } else if (inode.links) {
        inode.links--;
    }
    result = inode_write(volume, ino, &inode);
    if (result < 0) { txn_abort(volume); return result; }
    if (inode.links == 0) {
        for (int i = 0; i < inode.extent_count; i++)
            for (uint32_t j = 0; j < inode.extents[i].count; j++) {
                result = block_free(volume, inode.extents[i].start + j);
                if (result < 0) { txn_abort(volume); return result; }
            }
        result = bitmap_set(volume, volume->super.inode_bitmap, ino - 1, false);
        if (result < 0) { txn_abort(volume); return result; }
        volume->super.free_inodes++;
    }
    result = txn_write_super(volume);
    if (result < 0) { txn_abort(volume); return result; }
    return txn_commit(volume);
}

/* Resolves an absolute path. When `parent` is non-NULL it receives the
 * directory and `leaf` the final component (both optional). */
static int path_resolve(struct tachfs_volume* volume, const char* path,
                        uint32_t* out_ino, uint32_t* parent, char* leaf,
                        size_t leaf_size) {
    if (!path || path[0] != '/') return -EINVAL;
    uint32_t current = TACHFS_ROOT_INODE;
    const char* cursor = path;
    for (;;) {
        while (*cursor == '/') cursor++;
        if (!*cursor) break;
        const char* start = cursor;
        while (*cursor && *cursor != '/') cursor++;
        size_t length = (size_t)(cursor - start);
        if (length >= leaf_size) return -ENAMETOOLONG;
        char name[TACHFS_NAME_MAX + 1];
        if (length > TACHFS_NAME_MAX) return -ENAMETOOLONG;
        memcpy(name, start, length);
        name[length] = '\0';
        uint32_t next = 0;
        int result = dir_lookup(volume, current, name, &next);
        if (result < 0) {
            if (parent) {
                *parent = current;
                memcpy(leaf, name, length + 1);
                return -ENOENT;
            }
            return result;
        }
        current = next;
    }
    if (out_ino) *out_ino = current;
    return 0;
}

/* ------------------------------------------------------------------ mount */

static int tachfs_mount_io(struct tachfs_volume* volume, struct tachfs_io io) {
    memset(volume, 0, sizeof(*volume));
    volume->io = io;
    int result = super_read(volume);
    if (result < 0) return result;
    return journal_recover(volume);
}

/* ------------------------------------------------------------------ mkfs */

int tachfs_mkfs(struct tachfs_io* io, uint32_t blocks) {
    if (!io || !io->read || !io->write) return -EINVAL;
    uint32_t inode_count = blocks / 16;
    if (inode_count < 16) inode_count = 16;
    if (inode_count > 128) inode_count = 128;
    inode_count = (inode_count + INODES_PER_BLOCK - 1) / INODES_PER_BLOCK *
                  INODES_PER_BLOCK;
    uint32_t bitmap_blocks = (blocks / 8 + TACHFS_BLOCK_SIZE - 1) /
                             TACHFS_BLOCK_SIZE;
    if (!bitmap_blocks) bitmap_blocks = 1;
    uint32_t inode_blocks = inode_count / INODES_PER_BLOCK;
    uint32_t data_start = 1 + TACHFS_JOURNAL_BLOCKS + 1 + bitmap_blocks +
                          inode_blocks;
    if (data_start + 2 >= blocks) return -ENOSPC;

    struct tachfs_volume volume;
    memset(&volume, 0, sizeof(volume));
    volume.io = *io;
    struct tachfs_super* super = &volume.super;
    super->magic = TACHFS_MAGIC;
    super->version = TACHFS_VERSION;
    super->block_size = TACHFS_BLOCK_SIZE;
    super->total_blocks = blocks;
    super->inode_count = inode_count;
    super->journal_start = 1;
    super->journal_blocks = TACHFS_JOURNAL_BLOCKS;
    super->inode_bitmap = 1 + TACHFS_JOURNAL_BLOCKS;
    super->block_bitmap = super->inode_bitmap + 1;
    super->inode_table = super->block_bitmap + bitmap_blocks;
    super->inode_blocks = inode_blocks;
    super->data_start = data_start;
    super->root_inode = TACHFS_ROOT_INODE;
    super->generation = 1;

    uint8_t zero[TACHFS_BLOCK_SIZE];
    memset(zero, 0, sizeof(zero));
    for (uint32_t block = 0; block < data_start; block++) {
        int result = io->write(io->context, block, zero);
        if (result < 0) return result;
    }

    /* Root directory gets the first data block. */
    uint32_t root_block = data_start;
    struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
    memset(entries, 0, sizeof(entries));
    entries[0].inode = TACHFS_ROOT_INODE;
    entries[0].name_length = 1;
    entries[0].type = 2;
    entries[0].name[0] = '.';
    entries[1].inode = TACHFS_ROOT_INODE;
    entries[1].name_length = 2;
    entries[1].type = 2;
    entries[1].name[0] = '.';
    entries[1].name[1] = '.';
    int result = io->write(io->context, root_block, entries);
    if (result < 0) return result;

    /* Inode 1: root directory. */
    struct tachfs_inode root;
    memset(&root, 0, sizeof(root));
    root.mode = TACHFS_TYPE_DIR | 0755;
    root.links = 2;
    root.size = TACHFS_BLOCK_SIZE;
    root.blocks = 1;
    root.extent_count = 1;
    root.extents[0].start = root_block;
    root.extents[0].count = 1;
    root.checksum = tachfs_checksum(&root, sizeof(root));
    uint8_t inode_block_data[TACHFS_BLOCK_SIZE];
    memset(inode_block_data, 0, sizeof(inode_block_data));
    memcpy(inode_block_data, &root, sizeof(root));
    result = io->write(io->context, super->inode_table, inode_block_data);
    if (result < 0) return result;

    /* Bitmaps: metadata blocks + root data; inodes 0 and 1. */
    uint8_t bitmap[TACHFS_BLOCK_SIZE];
    for (uint32_t block = 0; block < bitmap_blocks; block++) {
        memset(bitmap, 0, sizeof(bitmap));
        for (uint32_t bit = 0; bit < TACHFS_BLOCK_SIZE * 8; bit++) {
            uint32_t index = block * TACHFS_BLOCK_SIZE * 8 + bit;
            if (index >= blocks) break;
            if (index < data_start || index == root_block)
                bitmap[bit / 8] |= (uint8_t)(1u << (bit % 8));
        }
        result = io->write(io->context, super->block_bitmap + block, bitmap);
        if (result < 0) return result;
    }
    memset(bitmap, 0, sizeof(bitmap));
    bitmap[0] = 0x01; /* inode 1 (index 0) */
    result = io->write(io->context, super->inode_bitmap, bitmap);
    if (result < 0) return result;

    super->free_blocks = blocks - data_start - 1;
    super->free_inodes = inode_count - 1;
    super_checksum(super);
    uint8_t super_block[TACHFS_BLOCK_SIZE];
    memset(super_block, 0, sizeof(super_block));
    memcpy(super_block, super, sizeof(*super));
    return io->write(io->context, 0, super_block);
}

/* ------------------------------------------------------------------ fsck */

int tachfs_fsck(struct tachfs_io* io, int repair) {
    if (!io || !io->read || !io->write) return -EINVAL;
    struct tachfs_volume volume;
    int result = tachfs_mount_io(&volume, *io);
    if (result < 0) return result;
    struct tachfs_super* super = &volume.super;
    int errors = 0;

    uint32_t used_inodes = 0;
    for (uint32_t ino = 1; ino <= super->inode_count; ino++) {
        bool used = false;
        result = bitmap_get(&volume, super->inode_bitmap, ino - 1, &used);
        if (result < 0) return result;
        if (!used) continue;
        used_inodes++;
        struct tachfs_inode inode;
        result = inode_read(&volume, ino, &inode);
        if (result < 0) return -EIO;
        uint32_t saved = inode.checksum;
        inode.checksum = 0;
        if (tachfs_checksum(&inode, sizeof(inode)) != saved) errors++;
        if ((inode.mode & TACHFS_TYPE_MASK) == 0) errors++;
        for (int e = 0; e < inode.extent_count; e++) {
            if (inode.extents[e].start < super->data_start) { errors++; continue; }
            for (uint32_t j = 0; j < inode.extents[e].count; j++) {
                uint32_t block = inode.extents[e].start + j;
                if (block >= super->total_blocks) { errors++; break; }
                bool block_used = false;
                result = bitmap_get(&volume, super->block_bitmap, block,
                                    &block_used);
                if (result < 0) return result;
                if (!block_used) errors++;
            }
        }
    }

    /* Every used data block must belong to an inode extent. */
    for (uint32_t block = super->data_start; block < super->total_blocks;
         block++) {
        bool used = false;
        result = bitmap_get(&volume, super->block_bitmap, block, &used);
        if (result < 0) return result;
        if (!used) continue;
        bool referenced = false;
        for (uint32_t ino = 1; ino <= super->inode_count && !referenced; ino++) {
            bool inode_used = false;
            result = bitmap_get(&volume, super->inode_bitmap, ino - 1,
                                &inode_used);
            if (result < 0) return result;
            if (!inode_used) continue;
            struct tachfs_inode inode;
            result = inode_read(&volume, ino, &inode);
            if (result < 0) return result;
            for (int e = 0; e < inode.extent_count; e++)
                if (block >= inode.extents[e].start &&
                    block < inode.extents[e].start + inode.extents[e].count)
                    referenced = true;
        }
        if (!referenced) errors++;
    }

    /* Directory entries: count references per inode, then compare each
     * inode's link count with the entries that actually point to it. */
    static uint16_t references[256];
    if (super->inode_count > sizeof(references) / sizeof(references[0]))
        return -ENOTSUP;
    memset(references, 0, sizeof(references));
    for (uint32_t ino = 1; ino <= super->inode_count; ino++) {
        bool used = false;
        result = bitmap_get(&volume, super->inode_bitmap, ino - 1, &used);
        if (result < 0) return result;
        if (!used) continue;
        struct tachfs_inode inode;
        result = inode_read(&volume, ino, &inode);
        if (result < 0) return result;
        if ((inode.mode & TACHFS_TYPE_MASK) != TACHFS_TYPE_DIR) continue;
        uint32_t blocks = inode.size / TACHFS_BLOCK_SIZE;
        for (uint32_t index = 0; index < blocks; index++) {
            uint32_t block;
            result = inode_block(&volume, &inode, index, false, &block);
            if (result < 0) { errors++; break; }
            struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
            result = txn_read(&volume, block, entries);
            if (result < 0) return result;
            for (size_t i = 0; i < DIRENTS_PER_BLOCK; i++) {
                if (!entries[i].inode) continue;
                if (entries[i].inode > super->inode_count) { errors++; continue; }
                if (entries[i].name_length == 0 ||
                    entries[i].name_length > TACHFS_NAME_MAX) errors++;
                references[entries[i].inode - 1]++;
            }
        }
    }
    for (uint32_t ino = 1; ino <= super->inode_count; ino++) {
        bool used = false;
        result = bitmap_get(&volume, super->inode_bitmap, ino - 1, &used);
        if (result < 0) return result;
        if (!used) continue;
        struct tachfs_inode inode;
        result = inode_read(&volume, ino, &inode);
        if (result < 0) return result;
        if (references[ino - 1] != inode.links) errors++;
    }

    if (used_inodes != super->inode_count - super->free_inodes) errors++;
    return errors ? (repair ? 1 : -EIO) : 0;
}

/* ------------------------------------------------------------- VFS adapter */

#ifndef TACH_HOST_TEST

#define TACHFS_MAX_VNODES 32

struct tachfs_vnode {
    struct vnode vnode;
    struct tachfs_volume* volume;
    uint32_t ino;
    int opens;
    bool used;
};

static struct tachfs_vnode g_vnodes[TACHFS_MAX_VNODES];

static int tachfs_blk_read(void* context, uint64_t block, void* buffer) {
    return blk_read((struct blkdev*)context, block, 1, buffer);
}

static int tachfs_blk_write(void* context, uint64_t block,
                            const void* buffer) {
    return blk_write((struct blkdev*)context, block, 1, buffer);
}

static struct tachfs_vnode* vnode_alloc(struct tachfs_volume* volume,
                                       uint32_t ino) {
    for (size_t i = 0; i < TACHFS_MAX_VNODES; i++) {
        struct tachfs_vnode* node = &g_vnodes[i];
        if (node->used) continue;
        memset(node, 0, sizeof(*node));
        node->used = true;
        node->volume = volume;
        node->ino = ino;
        node->vnode.type = VNODE_FILE;
        node->vnode.data = node;
        node->vnode.refcount = 1;
        node->vnode.ops = NULL;
        return node;
    }
    return NULL;
}

static struct tachfs_vnode* vnode_from(struct vnode* vnode) {
    return vnode ? (struct tachfs_vnode*)vnode->data : NULL;
}

static uint32_t inode_type(struct tachfs_volume* volume, uint32_t ino) {
    struct tachfs_inode inode;
    if (inode_read(volume, ino, &inode) < 0) return 0;
    return inode.mode & TACHFS_TYPE_MASK;
}

static int tachfs_vnode_open(struct vnode* vnode, int flags) {
    (void)flags;
    struct tachfs_vnode* node = vnode_from(vnode);
    if (!node) return -EINVAL;
    node->opens++;
    return 0;
}

static void tachfs_vnode_release(struct vnode* vnode) {
    struct tachfs_vnode* node = vnode_from(vnode);
    if (!node) return;
    if (node->opens > 0) node->opens--;
    if (node->opens == 0) node->used = false;
}

static ssize_t tachfs_vnode_read(struct vnode* vnode, void* buffer,
                                size_t count, int64_t offset) {
    struct tachfs_vnode* node = vnode_from(vnode);
    if (!node || offset < 0) return -EINVAL;
    int result = file_read_count(node->volume, node->ino, (uint32_t)offset,
                                 buffer, count);
    return result;
}

static ssize_t tachfs_vnode_write(struct vnode* vnode, const void* buffer,
                                  size_t count, int64_t offset) {
    struct tachfs_vnode* node = vnode_from(vnode);
    if (!node || offset < 0) return -EINVAL;
    return file_write(node->volume, node->ino, (uint32_t)offset, buffer, count);
}

static int tachfs_vnode_readdir(struct vnode* vnode, size_t index,
                                struct dirent* entry) {
    struct tachfs_vnode* node = vnode_from(vnode);
    if (!node) return -EINVAL;
    struct tachfs_inode dir;
    int result = inode_read(node->volume, node->ino, &dir);
    if (result < 0) return result;
    if ((dir.mode & TACHFS_TYPE_MASK) != TACHFS_TYPE_DIR) return -ENOTDIR;
    size_t seen = 0;
    uint32_t blocks = dir.size / TACHFS_BLOCK_SIZE;
    for (uint32_t b = 0; b < blocks; b++) {
        uint32_t block;
        result = inode_block(node->volume, &dir, b, false, &block);
        if (result < 0) break;
        struct tachfs_dirent entries[DIRENTS_PER_BLOCK];
        result = txn_read(node->volume, block, entries);
        if (result < 0) return result;
        for (size_t i = 0; i < DIRENTS_PER_BLOCK; i++) {
            if (!entries[i].inode) continue;
            if (entries[i].name_length == 1 && entries[i].name[0] == '.')
                continue;
            if (entries[i].name_length == 2 && entries[i].name[0] == '.' &&
                entries[i].name[1] == '.')
                continue;
            if (seen++ != index) continue;
            memset(entry, 0, sizeof(*entry));
            memcpy(entry->d_name, entries[i].name, entries[i].name_length);
            entry->d_type = entries[i].type == 2 ? VNODE_DIR :
                            entries[i].type == 3 ? VNODE_LINK : VNODE_FILE;
            entry->d_ino = entries[i].inode;
            return 1;
        }
    }
    return 0;
}

static struct vnode_ops g_tachfs_file_ops = {
    .open = tachfs_vnode_open, .release = tachfs_vnode_release,
    .read = tachfs_vnode_read, .write = tachfs_vnode_write,
    .readdir_at = tachfs_vnode_readdir,
};

static struct vnode* tachfs_fs_open(void* fs, const char* rel, int flags,
                                   int* error) {
    struct tachfs_volume* volume = (struct tachfs_volume*)fs;
    uint32_t ino = 0;
    int result = path_resolve(volume, rel, &ino, NULL, NULL, 0);
    if (result == -ENOENT && (flags & O_CREAT)) {
        uint32_t parent = 0;
        char leaf[TACHFS_NAME_MAX + 1];
        result = path_resolve(volume, rel, NULL, &parent, leaf, sizeof(leaf));
        if (result < 0) { if (error) *error = result; return NULL; }
        result = create_entry(volume, parent, leaf,
                              TACHFS_TYPE_FILE | 0644, &ino);
    }
    if (result < 0) {
        if (error) *error = result;
        return NULL;
    }
    if ((flags & O_TRUNC) && inode_type(volume, ino) == TACHFS_TYPE_FILE)
        (void)inode_truncate(volume, ino);
    struct tachfs_vnode* node = vnode_alloc(volume, ino);
    if (!node) { if (error) *error = -ENOMEM; return NULL; }
    node->vnode.ops = &g_tachfs_file_ops;
    node->vnode.type = inode_type(volume, ino) == TACHFS_TYPE_DIR
        ? VNODE_DIR : VNODE_FILE;
    node->vnode.path[0] = '/';
    strncpy(node->vnode.path + 1, rel, sizeof(node->vnode.path) - 2);
    node->opens = 1;
    if (error) *error = 0;
    return &node->vnode;
}

static int tachfs_fs_unlink(void* fs, const char* rel) {
    struct tachfs_volume* volume = fs;
    uint32_t parent = 0;
    char leaf[TACHFS_NAME_MAX + 1];
    int result = path_resolve(volume, rel, NULL, &parent, leaf, sizeof(leaf));
    if (result < 0) return result;
    return remove_entry(volume, parent, leaf);
}

static int tachfs_fs_mkdir(void* fs, const char* rel) {
    struct tachfs_volume* volume = fs;
    uint32_t parent = 0;
    char leaf[TACHFS_NAME_MAX + 1];
    int result = path_resolve(volume, rel, NULL, &parent, leaf, sizeof(leaf));
    if (result != -ENOENT) return result == 0 ? -EEXIST : result;
    uint32_t ino;
    return create_entry(volume, parent, leaf, TACHFS_TYPE_DIR | 0755, &ino);
}

static int tachfs_fs_rmdir(void* fs, const char* rel) {
    return tachfs_fs_unlink(fs, rel);
}

static int tachfs_fs_rename(void* fs, const char* old_rel,
                           const char* new_rel) {
    struct tachfs_volume* volume = fs;
    uint32_t old_parent = 0, new_parent = 0;
    char old_leaf[TACHFS_NAME_MAX + 1], new_leaf[TACHFS_NAME_MAX + 1];
    int result = path_resolve(volume, old_rel, NULL, &old_parent, old_leaf,
                              sizeof(old_leaf));
    if (result < 0) return result;
    result = path_resolve(volume, new_rel, NULL, &new_parent, new_leaf,
                          sizeof(new_leaf));
    if (result != -ENOENT) return result == 0 ? -EEXIST : result;
    uint32_t ino = 0;
    result = dir_lookup(volume, old_parent, old_leaf, &ino);
    if (result < 0) return result;
    result = txn_begin(volume);
    if (result < 0) return result;
    result = dir_remove(volume, old_parent, old_leaf, &ino);
    if (result == 0)
        result = dir_add(volume, new_parent, new_leaf, ino,
                         inode_type(volume, ino) == TACHFS_TYPE_DIR ? 2 : 1);
    if (result == 0) result = txn_write_super(volume);
    if (result < 0) { txn_abort(volume); return result; }
    return txn_commit(volume);
}

static int tachfs_fs_sync(void* fs) {
    (void)fs;
    return blk_sync_all();
}

static const struct vfs_fsops g_tachfs_fsops = {
    .open = tachfs_fs_open,
    .unlink = tachfs_fs_unlink,
    .mkdir = tachfs_fs_mkdir,
    .rmdir = tachfs_fs_rmdir,
    .rename = tachfs_fs_rename,
    .sync = tachfs_fs_sync,
};

int tachfs_vfs_mount(struct blkdev* dev, const char* path) {
    if (!dev || !path) return -EINVAL;
    struct tachfs_volume* volume = kmalloc(sizeof(*volume));
    if (!volume) return -ENOMEM;
    struct tachfs_io io = {dev, tachfs_blk_read, tachfs_blk_write};
    int result = tachfs_mount_io(volume, io);
    if (result < 0) { kfree(volume); return result; }
    result = vfs_mount_fs(path, &g_tachfs_fsops, volume);
    if (result < 0) kfree(volume);
    return result;
}

#endif /* !TACH_HOST_TEST */
