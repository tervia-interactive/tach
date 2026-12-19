/*
 * tests/host/tachfs_powercut_test.c
 * tachfs power-cut stress: cut writes at every point of every operation
 * type, remount (journal recovery), and require a clean fsck each time.
 * Untouched base files must keep their exact content through every crash.
 *
 * A journaling filesystem guarantees CONSISTENCY after a crash (fsck
 * clean), not that the interrupted operation completed: the state is
 * either the old one or the new one, and both are fine.
 */
#include "../../src/fs/tachfs.c"

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)

ssize_t write(int fd, const void* buf, size_t count);

static void say(const char* text) { (void)write(2, text, strlen(text)); }

static void say_number(unsigned value) {
    char digits[12];
    size_t n = sizeof(digits);
    digits[--n] = '\n';
    do { digits[--n] = (char)('0' + value % 10u); value /= 10u; } while (value);
    (void)write(2, digits + n, sizeof(digits) - n);
}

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

static uint32_t g_rng = 0xC0FFEE1u;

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

#define BASE_COUNT 4
#define BASE_DATA_MAX 1024

struct base_file {
    char name[16];
    uint8_t data[BASE_DATA_MAX];
    uint32_t size;
    uint32_t ino;
};

static struct base_file g_base[BASE_COUNT];

static int base_create_all(struct tachfs_volume* volume) {
    for (int i = 0; i < BASE_COUNT; i++) {
        struct base_file* f = &g_base[i];
        make_name(f->name, 'b', i);
        f->size = 200 + i * 137;
        for (uint32_t j = 0; j < f->size; j++)
            f->data[j] = (uint8_t)(rnd() >> 16);
        CHECK(create_entry(volume, TACHFS_ROOT_INODE, f->name,
                           TACHFS_TYPE_FILE | 0644, &f->ino) == 0);
        CHECK(file_write(volume, f->ino, 0, f->data, f->size) ==
              (int)f->size);
    }
    return 0;
}

static int base_verify_all(struct tachfs_volume* volume) {
    for (int i = 0; i < BASE_COUNT; i++) {
        struct base_file* f = &g_base[i];
        uint32_t ino = 0;
        CHECK(dir_lookup(volume, TACHFS_ROOT_INODE, f->name, &ino) == 0);
        static uint8_t buffer[BASE_DATA_MAX];
        int got = file_read_count(volume, ino, 0, buffer, BASE_DATA_MAX);
        CHECK(got == (int)f->size);
        CHECK(memcmp(buffer, f->data, f->size) == 0);
    }
    return 0;
}

typedef enum {
    OP_CREATE,
    OP_UNLINK,
    OP_TRUNCATE,
    OP_REWRITE,
    OP_COUNT_
} cut_op_t;

static char g_victim_name[16];
static uint8_t g_victim_data[512];
static uint32_t g_victim_size;

static int run_cut_op(struct tachfs_volume* volume, cut_op_t op) {
    switch (op) {
    case OP_CREATE: {
        uint32_t ino = 0;
        if (create_entry(volume, TACHFS_ROOT_INODE, g_victim_name,
                         TACHFS_TYPE_FILE | 0644, &ino) != 0) return -1;
        if (file_write(volume, ino, 0, g_victim_data, g_victim_size) !=
            (int)g_victim_size) return -1;
        return 0;
    }
    case OP_UNLINK:
        return remove_entry(volume, TACHFS_ROOT_INODE, g_victim_name);
    case OP_TRUNCATE: {
        uint32_t ino = 0;
        if (dir_lookup(volume, TACHFS_ROOT_INODE, g_victim_name, &ino) != 0)
            return -1;
        return inode_truncate(volume, ino);
    }
    case OP_REWRITE: {
        uint32_t ino = 0;
        if (dir_lookup(volume, TACHFS_ROOT_INODE, g_victim_name, &ino) != 0)
            return -1;
        if (inode_truncate(volume, ino) != 0) return -1;
        if (file_write(volume, ino, 0, g_victim_data, g_victim_size) !=
            (int)g_victim_size) return -1;
        return 0;
    }
    default:
        return -1;
    }
}

static int cut_recover_verify(cut_op_t op, int fail_after) {
    memcpy(g_image, g_snapshot, sizeof(g_image));
    g_mem.fail_after = -1;
    g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    g_mem.fail_after = fail_after;
    g_mem.writes = 0;
    (void)run_cut_op(&g_volume, op);

    g_mem.fail_after = -1;
    g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    struct tachfs_io io = make_io();
    int fsck = tachfs_fsck(&io, 0);
    if (fsck != 0) return __LINE__;
    return base_verify_all(&g_volume);
}

static int count_op_writes(cut_op_t op) {
    memcpy(g_image, g_snapshot, sizeof(g_image));
    g_mem.fail_after = -1;
    g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    g_mem.writes = 0;
    (void)run_cut_op(&g_volume, op);
    return g_mem.writes;
}

static int prepare_for_op(cut_op_t op) {
    memcpy(g_image, g_snapshot, sizeof(g_image));
    g_mem.fail_after = -1;
    g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    if (op == OP_UNLINK || op == OP_TRUNCATE || op == OP_REWRITE) {
        uint32_t ino = 0;
        if (dir_lookup(&g_volume, TACHFS_ROOT_INODE, g_victim_name,
                       &ino) != 0) {
            CHECK(create_entry(&g_volume, TACHFS_ROOT_INODE, g_victim_name,
                               TACHFS_TYPE_FILE | 0644, &ino) == 0);
            CHECK(file_write(&g_volume, ino, 0, g_victim_data,
                             g_victim_size) == (int)g_victim_size);
        }
    } else if (op == OP_CREATE) {
        uint32_t ino = 0;
        if (dir_lookup(&g_volume, TACHFS_ROOT_INODE, g_victim_name,
                       &ino) == 0) {
            CHECK(remove_entry(&g_volume, TACHFS_ROOT_INODE,
                               g_victim_name) == 0);
        }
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
    for (uint32_t i = 0; i < g_victim_size; i++)
        g_victim_data[i] = (uint8_t)rnd();
    make_name(g_victim_name, 'v', 1);

    CHECK(mount_volume() == 0);
    int line = base_create_all(&g_volume);
    if (line) { say("tachfs_powercut_test: base_create_all linha "); say_number((unsigned)line); return 1; }

    uint32_t victim_ino = 0;
    CHECK(create_entry(&g_volume, TACHFS_ROOT_INODE, g_victim_name,
                       TACHFS_TYPE_FILE | 0644, &victim_ino) == 0);
    CHECK(file_write(&g_volume, victim_ino, 0, g_victim_data,
                     g_victim_size) == (int)g_victim_size);
    memcpy(g_snapshot, g_image, sizeof(g_image));

    CHECK(mount_volume() == 0);
    CHECK(tachfs_fsck(&io, 0) == 0);
    line = base_verify_all(&g_volume);
    if (line) { say("tachfs_powercut_test: base_verify_all linha "); say_number((unsigned)line); return 1; }

    static const char* const op_names[] = {
        "create", "unlink", "truncate", "rewrite",
    };
    for (int op = 0; op < (int)OP_COUNT_; op++) {
        line = prepare_for_op((cut_op_t)op);
        if (line) { say("prepare_for_op falhou (op "); say(op_names[op]); say(") linha "); say_number((unsigned)line); return 1; }

        int total_writes = count_op_writes((cut_op_t)op);
        if (total_writes < 1) total_writes = 1;
        if (total_writes > 64) total_writes = 64;

        for (int fail = 1; fail <= total_writes; fail++) {
            line = cut_recover_verify((cut_op_t)op, fail);
            if (line) {
                say("tachfs_powercut_test: corte em ");
                say(op_names[op]);
                say(" write ");
                say_number((unsigned)fail);
                say(" falhou na linha ");
                say_number((unsigned)line);
                return 1;
            }
        }
    }

    memcpy(g_image, g_snapshot, sizeof(g_image));
    g_mem.fail_after = -1;
    g_mem.writes = 0;
    CHECK(mount_volume() == 0);
    struct tachfs_io final_io = make_io();
    CHECK(tachfs_fsck(&final_io, 0) == 0);

    say("tachfs_powercut_test: ok\n");
    return 0;
}
