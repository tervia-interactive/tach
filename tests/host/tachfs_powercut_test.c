/*
 * tests/host/tachfs_powercut_test.c
 * tachfs power-cut stress test: cut writes at every point of every operation
 * type, remount (journal recovery), and require a clean fsck each time.
 */
#include "../../src/fs/tachfs.c"

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)

ssize_t write(int fd, const void* buf, size_t count);
static void say(const char* t) { (void)write(2, t, strlen(t)); }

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

static int mem_read(void* ctx, uint64_t block, void* buf) {
    struct mem_io* m = (struct mem_io*)ctx;
    if (block >= m->blocks) return -EINVAL;
    memcpy(buf, m->image + block * TACHFS_BLOCK_SIZE, TACHFS_BLOCK_SIZE);
    return 0;
}

static int mem_write(void* ctx, uint64_t block, const void* buf) {
    struct mem_io* m = (struct mem_io*)ctx;
    if (block >= m->blocks) return -EINVAL;
    if (m->fail_after >= 0 && m->writes >= m->fail_after) return -EIO;
    m->writes++;
    memcpy(m->image + block * TACHFS_BLOCK_SIZE, buf, TACHFS_BLOCK_SIZE);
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

static uint32_t g_rng = 0xC0FFEE1u;
static uint32_t rnd(void) {
    g_rng ^= g_rng << 13; g_rng ^= g_rng >> 17; g_rng ^= g_rng << 5;
    return g_rng;
}

static void make_name(char* out, char prefix, int value) {
    int p = 0; out[p++] = prefix;
    char d[12]; int c = 0;
    do { d[c++] = (char)('0' + value % 10); value /= 10; } while (value);
    while (c) out[p++] = d[--c];
    out[p] = '\0';
}

#define BASE_COUNT 4
#define BASE_DATA_MAX 1024
struct base_file { char name[16]; uint8_t data[BASE_DATA_MAX]; uint32_t size; uint32_t ino; };
static struct base_file g_base[BASE_COUNT];

static int base_create_all(struct tachfs_volume* vol) {
    for (int i = 0; i < BASE_COUNT; i++) {
        struct base_file* f = &g_base[i];
        make_name(f->name, 'b', i);
        f->size = 200 + i * 137;
        for (uint32_t j = 0; j < f->size; j++) f->data[j] = (uint8_t)(rnd() >> 16);
        CHECK(create_entry(vol, TACHFS_ROOT_INODE, f->name,
                           TACHFS_TYPE_FILE | 0644, &f->ino) == 0);
        CHECK(file_write(vol, f->ino, 0, f->data, f->size) == (int)f->size);
    }
    return 0;
}

static int base_verify_all(struct tachfs_volume* vol) {
    for (int i = 0; i < BASE_COUNT; i++) {
        struct base_file* f = &g_base[i];
        uint32_t ino = 0;
        CHECK(dir_lookup(vol, TACHFS_ROOT_INODE, f->name, &ino) == 0);
        static uint8_t buf[BASE_DATA_MAX];
        int got = file_read_count(vol, ino, 0, buf, BASE_DATA_MAX);
        CHECK(got == (int)f->size);
        CHECK(memcmp(buf, f->data, f->size) == 0);
    }
    return 0;
}

typedef enum { OP_CREATE, OP_UNLINK, OP_TRUNCATE, OP_REWRITE, OP_COUNT_ } cut_op_t;
static char g_victim[16];
static uint8_t g_victim_data[512];
static uint32_t g_victim_size;

static int run_op(struct tachfs_volume* vol, cut_op_t op) {
    uint32_t ino = 0;
    switch (op) {
    case OP_CREATE:
        if (create_entry(vol, TACHFS_ROOT_INODE, g_victim,
                         TACHFS_TYPE_FILE | 0644, &ino) != 0) return -1;
        if (file_write(vol, ino, 0, g_victim_data, g_victim_size) != (int)g_victim_size) return -1;
        return 0;
    case OP_UNLINK:
        return remove_entry(vol, TACHFS_ROOT_INODE, g_victim);
    case OP_TRUNCATE:
        if (dir_lookup(vol, TACHFS_ROOT_INODE, g_victim, &ino) != 0) return -1;
        return inode_truncate(vol, ino);
    case OP_REWRITE:
        if (dir_lookup(vol, TACHFS_ROOT_INODE, g_victim, &ino) != 0) return -1;
        if (inode_truncate(vol, ino) != 0) return -1;
        if (file_write(vol, ino, 0, g_victim_data, g_victim_size) != (int)g_victim_size) return -1;
        return 0;
    default:
        return -1;
    }
}

static int cut_verify(cut_op_t op, int fail_after) {
    memcpy(g_image, g_snapshot, sizeof(g_image));
    g_mem.fail_after = -1; g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    g_mem.fail_after = fail_after; g_mem.writes = 0;
    (void)run_op(&g_volume, op);
    g_mem.fail_after = -1; g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    struct tachfs_io io = make_io();
    if (tachfs_fsck(&io, 0) != 0) return __LINE__;
    return base_verify_all(&g_volume);
}

static int count_writes(cut_op_t op) {
    memcpy(g_image, g_snapshot, sizeof(g_image));
    g_mem.fail_after = -1; g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    g_mem.writes = 0;
    (void)run_op(&g_volume, op);
    return g_mem.writes;
}

static int prepare(cut_op_t op) {
    memcpy(g_image, g_snapshot, sizeof(g_image));
    g_mem.fail_after = -1; g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    uint32_t ino = 0;
    if (op == OP_UNLINK || op == OP_TRUNCATE || op == OP_REWRITE) {
        if (dir_lookup(&g_volume, TACHFS_ROOT_INODE, g_victim, &ino) != 0) {
            CHECK(create_entry(&g_volume, TACHFS_ROOT_INODE, g_victim,
                               TACHFS_TYPE_FILE | 0644, &ino) == 0);
            CHECK(file_write(&g_volume, ino, 0, g_victim_data,
                             g_victim_size) == (int)g_victim_size);
        }
    } else if (op == OP_CREATE) {
        if (dir_lookup(&g_volume, TACHFS_ROOT_INODE, g_victim, &ino) == 0)
            CHECK(remove_entry(&g_volume, TACHFS_ROOT_INODE, g_victim) == 0);
    }
    memcpy(g_snapshot, g_image, sizeof(g_image));
    return 0;
}

int main(void) {
    memset(g_image, 0, sizeof(g_image));
    memset(g_base, 0, sizeof(g_base));
    struct tachfs_io io = make_io();
    CHECK(tachfs_mkfs(&io, 4096) == 0);
    g_victim_size = 300;
    for (uint32_t i = 0; i < g_victim_size; i++) g_victim_data[i] = (uint8_t)rnd();
    make_name(g_victim, 'v', 1);
    CHECK(mount_volume() == 0);
    int line = base_create_all(&g_volume);
    if (line) { say("base_create_all\n"); return 1; }
    uint32_t vino = 0;
    CHECK(create_entry(&g_volume, TACHFS_ROOT_INODE, g_victim,
                       TACHFS_TYPE_FILE | 0644, &vino) == 0);
    CHECK(file_write(&g_volume, vino, 0, g_victim_data, g_victim_size) == (int)g_victim_size);
    memcpy(g_snapshot, g_image, sizeof(g_image));
    CHECK(mount_volume() == 0);
    CHECK(tachfs_fsck(&io, 0) == 0);
    line = base_verify_all(&g_volume);
    if (line) { say("base_verify\n"); return 1; }
    for (int op = 0; op < (int)OP_COUNT_; op++) {
        line = prepare((cut_op_t)op);
        if (line) { say("prepare\n"); return 1; }
        int total = count_writes((cut_op_t)op);
        if (total < 1) total = 1;
        if (total > 64) total = 64;
        for (int fail = 1; fail <= total; fail++) {
            line = cut_verify((cut_op_t)op, fail);
            if (line) { say("cut_verify\n"); return 1; }
        }
    }
    say("tachfs_powercut_test: ok\n");
    return 0;
}
