/*
 * tests/host/tachfs_test.c
 * tachfs host test: format, create/write/read/truncate/unlink, directory
 * lifecycle, fsck, and power-loss simulation at every journal write point.
 */
#include "../../src/fs/tachfs.c"

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)

struct mem_io {
    uint8_t* image;
    uint32_t blocks;
    int fail_after;
    int writes;
};

static uint8_t g_image[4096 * 512];
static uint8_t g_snapshot[4096 * 512];
static struct mem_io g_mem = {g_image, 4096, -1, 0};
static struct tachfs_volume g_volume;

static int mem_read(void* context, uint64_t block, void* buffer) {
    struct mem_io* mem = (struct mem_io*)context;
    if (block >= mem->blocks) return -EINVAL;
    memcpy(buffer, mem->image + block * TACHFS_BLOCK_SIZE,
           TACHFS_BLOCK_SIZE);
    return 0;
}

static int mem_write(void* context, uint64_t block, const void* buffer) {
    struct mem_io* mem = (struct mem_io*)context;
    if (block >= mem->blocks) return -EINVAL;
    if (mem->fail_after >= 0 && mem->writes >= mem->fail_after) return -EIO;
    mem->writes++;
    memcpy(mem->image + block * TACHFS_BLOCK_SIZE, buffer, TACHFS_BLOCK_SIZE);
    return 0;
}

static struct tachfs_io make_io(void) {
    struct tachfs_io io = {&g_mem, mem_read, mem_write};
    return io;
}

static int mount_volume(void) {
    struct tachfs_io io = make_io();
    return tachfs_mount_io(&g_volume, io);
}

static uint32_t g_rng = 0x9e3779b9u;

static uint32_t rnd(void) {
    g_rng ^= g_rng << 13;
    g_rng ^= g_rng >> 17;
    g_rng ^= g_rng << 5;
    return g_rng;
}

static void make_name(char* out, char prefix, int value) {
    int position = 0;
    out[position++] = prefix;
    char digits[12];
    int count = 0;
    do { digits[count++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (count) out[position++] = digits[--count];
    out[position] = '\0';
}

int main(void) {
    memset(g_image, 0, sizeof(g_image));
    struct tachfs_io io = make_io();
    CHECK(tachfs_mkfs(&io, 4096) == 0);
    CHECK(mount_volume() == 0);

    uint32_t dir_ino = 0, file_ino = 0;
    CHECK(create_entry(&g_volume, TACHFS_ROOT_INODE, "dir",
                       TACHFS_TYPE_DIR | 0755, &dir_ino) == 0);
    CHECK(create_entry(&g_volume, TACHFS_ROOT_INODE, "file",
                       TACHFS_TYPE_FILE | 0644, &file_ino) == 0);
    const char payload[] = "hello tachfs";
    CHECK(file_write(&g_volume, file_ino, 0, payload, sizeof(payload)) ==
          (int)sizeof(payload));
    char buffer[64];
    CHECK(file_read_count(&g_volume, file_ino, 0, buffer, sizeof(buffer)) ==
          (int)sizeof(payload));
    CHECK(memcmp(buffer, payload, sizeof(payload)) == 0);
    CHECK(tachfs_fsck(&io, 0) == 0);

    /* Random create/write/read/truncate/unlink. */
    for (int round = 0; round < 200; round++) {
        char name[16];
        make_name(name, 'r', round);
        uint32_t ino = 0;
        CHECK(create_entry(&g_volume, TACHFS_ROOT_INODE, name,
                           TACHFS_TYPE_FILE | 0644, &ino) == 0);
        uint8_t data[400];
        uint32_t size = rnd() % sizeof(data);
        for (uint32_t i = 0; i < size; i++) data[i] = (uint8_t)rnd();
        CHECK(file_write(&g_volume, ino, 0, data, size) == (int)size);
        uint8_t readback[400];
        CHECK(file_read_count(&g_volume, ino, 0, readback, size) == (int)size);
        CHECK(memcmp(data, readback, size) == 0);
        if (round % 2) CHECK(inode_truncate(&g_volume, ino) == 0);
        CHECK(remove_entry(&g_volume, TACHFS_ROOT_INODE, name) == 0);
    }
    CHECK(tachfs_fsck(&io, 0) == 0);

    /* Directory lifecycle: create and remove /dir/sub. */
    char leaf[64];
    uint32_t parent = 0;
    CHECK(path_resolve(&g_volume, "/dir/sub", NULL, &parent, leaf,
                       sizeof(leaf)) == -ENOENT);
    CHECK(create_entry(&g_volume, parent, leaf, TACHFS_TYPE_DIR | 0755,
                       &dir_ino) == 0);
    CHECK(remove_entry(&g_volume, parent, leaf) == 0);
    CHECK(tachfs_fsck(&io, 0) == 0);

    /* Power-loss simulation: cut the writes at every point of an operation,
     * then remount (journal recovery) and require a clean fsck. */
    memcpy(g_snapshot, g_image, sizeof(g_snapshot));
    for (int fail = 1; fail <= 60; fail++) {
        memcpy(g_image, g_snapshot, sizeof(g_image));
        g_mem.fail_after = -1;
        g_mem.writes = 0;
        CHECK(mount_volume() == 0);
        g_mem.fail_after = fail;
        g_mem.writes = 0;
        char name[16];
        make_name(name, 'c', fail);
        uint32_t ino = 0;
        (void)create_entry(&g_volume, TACHFS_ROOT_INODE, name,
                           TACHFS_TYPE_FILE | 0644, &ino);
        g_mem.fail_after = -1;
        CHECK(mount_volume() == 0);
        CHECK(tachfs_fsck(&io, 0) == 0);
    }
    return 0;
}
