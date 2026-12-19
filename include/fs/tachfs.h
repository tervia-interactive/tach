/* tach - native filesystem with metadata journal */
#ifndef _FS_TACHFS_H
#define _FS_TACHFS_H

#include <kernel/types.h>

struct blkdev;

#define TACHFS_MAGIC 0x31534654u /* "TFS1" */
#define TACHFS_VERSION 1u
#define TACHFS_BLOCK_SIZE 512u
#define TACHFS_MAX_EXTENTS 4
#define TACHFS_JOURNAL_BLOCKS 16
#define TACHFS_MAX_TXN_BLOCKS 8
#define TACHFS_NAME_MAX 54
#define TACHFS_ROOT_INODE 1u

#define TACHFS_TYPE_MASK 0xF000u
#define TACHFS_TYPE_FILE 0x8000u
#define TACHFS_TYPE_DIR  0x4000u
#define TACHFS_TYPE_LINK 0xA000u

#define TACHFS_JOURNAL_MAGIC 0x4C4E524Au /* "JRNL" */
#define TACHFS_JOURNAL_COMMIT 0x54494D43u /* "CMIT" */

struct tachfs_extent {
    uint32_t start;
    uint32_t count;
} __attribute__((packed));

struct tachfs_inode {
    uint16_t mode;
    uint16_t links;
    uint32_t size;
    uint32_t blocks;
    uint8_t extent_count;
    uint8_t reserved[3];
    struct tachfs_extent extents[TACHFS_MAX_EXTENTS];
    uint32_t checksum;
    uint8_t padding[12];
} __attribute__((packed));

struct tachfs_dirent {
    uint32_t inode;
    uint8_t name_length;
    uint8_t type;
    char name[TACHFS_NAME_MAX];
    uint8_t padding[4];
} __attribute__((packed));

struct tachfs_super {
    uint32_t magic;
    uint32_t version;
    uint32_t block_size;
    uint32_t total_blocks;
    uint32_t inode_count;
    uint32_t inode_bitmap;
    uint32_t block_bitmap;
    uint32_t inode_table;
    uint32_t inode_blocks;
    uint32_t data_start;
    uint32_t journal_start;
    uint32_t journal_blocks;
    uint32_t root_inode;
    uint32_t free_blocks;
    uint32_t free_inodes;
    uint32_t generation;
    uint32_t checksum;
} __attribute__((packed));

/* Journal header lives in journal_start; data blocks follow it. */
struct tachfs_journal_header {
    uint32_t magic;
    uint32_t sequence;
    uint32_t count;
    uint32_t commit;
    uint32_t targets[TACHFS_MAX_TXN_BLOCKS];
    uint32_t checksums[TACHFS_MAX_TXN_BLOCKS];
    uint32_t header_checksum;
} __attribute__((packed));

/* Block I/O abstraction: the kernel adapter uses the block layer, the host
 * test uses memory plus fault injection. */
struct tachfs_io {
    void* context;
    int (*read)(void* context, uint64_t block, void* buffer);
    int (*write)(void* context, uint64_t block, const void* buffer);
};

struct tachfs_volume;

/* Formats `blocks` blocks. */
int tachfs_mkfs(struct tachfs_io* io, uint32_t blocks);
/* Replays a committed journal, checks bitmaps/inodes/dirents and optionally
 * repairs. Returns 0 when consistent, >0 when repaired, -errno otherwise. */
int tachfs_fsck(struct tachfs_io* io, int repair);
/* Mounts (recovering the journal) and registers at `path` in the VFS. */
int tachfs_vfs_mount(struct blkdev* dev, const char* path);

uint32_t tachfs_checksum(const void* data, size_t length);

#endif /* _FS_TACHFS_H */
