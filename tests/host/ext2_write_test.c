/* Host test: ext2 com escrita (src/fs/ext2.c).
 *
 * Criterio de aceite: formata uma imagem ext2 rev 1 (1 MiB, blocos de 1 KiB,
 * 64 inodes, FILETYPE) coerente com o e2fsprogs (bitmaps com padding, dtime
 * em inodes deletados, contadores do SB/GD iguais aos bitmaps), monta pelo
 * driver, executa centenas de operacoes aleatorias contra um modelo em
 * memoria (criar, escrever, anexar, buraco, truncar, symlink curto/longo,
 * mkdir, rmdir, unlink, rename incluindo substituir destino), confere o
 * conteudo de todos os arquivos e os contadores livres no final de cada
 * rodada, desmonta, remonta e confere de novo. Se o e2fsck existir no PATH
 * (o CI do GitHub tem), grava a imagem em /tmp e exige `e2fsck -fn` limpo.
 * Retorna 1 e imprime o que falhou; 0 em sucesso. */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <drivers/block/blk.h>
#include <fs/ext2.h>
#include <fs/vfs.h>

/* libc do host (declaracoes manuais: os headers do kernel conflitam). */
ssize_t write(int fd, const void* buf, size_t count);
int system(const char* command);
int open(const char* path, int flags, ...);
int close(int fd);

#define HOST_O_WRONLY 01
#define HOST_O_CREAT 0100
#define HOST_O_TRUNC 01000

#define CHECK(cond) do { if (!(cond)) return __LINE__; } while (0)

/* --------------------------------------------------- heap do host (kheap) */

static uint8_t g_arena[1024 * 1024] __attribute__((aligned(16)));
static uint8_t g_pmm_arena[128 * 1024] __attribute__((aligned(PAGE_SIZE)));
static bool g_pmm_used;
void* pmm_alloc_pages(size_t count) {
    if (g_pmm_used || count * PAGE_SIZE > sizeof(g_pmm_arena)) return NULL;
    g_pmm_used = true;
    return g_pmm_arena;
}
void pmm_free_pages(void* pages, size_t count) {
    (void)count;
    if (pages == g_pmm_arena) g_pmm_used = false;
}

/* ---------------------------------------------------------- saida simples */

static void say(const char* text) { (void)write(2, text, strlen(text)); }

static void say_number(unsigned value) {
    char digits[12];
    size_t n = sizeof(digits);
    digits[--n] = '\n';
    do { digits[--n] = (char)('0' + value % 10u); value /= 10u; } while (value);
    (void)write(2, digits + n, sizeof(digits) - n);
}

static char* append_text(char* dest, const char* src) {
    char* at = dest + strlen(dest);
    while (*src) *at++ = *src++;
    *at = '\0';
    return dest;
}

/* ------------------------------------------------------------- imagem */

/* Geometria: blocos de 1 KiB, 1024 blocos (1 MiB), 64 inodes, 1 grupo.
 * Layout: bloco 0 = boot (fora do bitmap), 1 = SB, 2 = GD, 3 = bitmap de
 * blocos, 4 = bitmap de inodes, 5..12 = tabela de inodes (64 x 128 B),
 * 13 = diretorio raiz, 14+ = dados. Em imagens de 1 KiB o bit i do bitmap
 * corresponde ao bloco i+1; inodes idem (bit i = inode i+1). */
#define IMG_BLOCKS  1024u
#define BLOCK_SIZE  1024u
#define INODE_COUNT 64u
#define ITABLE_BLOCK 5u
#define ROOT_BLOCK  13u
#define IMG_BYTES ((size_t)IMG_BLOCKS * BLOCK_SIZE)

static uint8_t g_img[IMG_BYTES];
static uint32_t g_seed = 0x1234567u;
static struct ext2_vol* g_vol;

static uint32_t rnd(void) {
    g_seed = g_seed * 1103515245u + 12345u;
    return (g_seed >> 8) & 0x7FFFFFFFu;
}

static void w16(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void w32(uint8_t* p, uint32_t v) {
    w16(p, v);
    w16(p + 2, v >> 16);
}

static uint32_t r16(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8;
}

static uint32_t r32(const uint8_t* p) {
    return r16(p) | r16(p + 2) << 16;
}

static void format_image(void) {
    memset(g_img, 0, sizeof(g_img));

    uint8_t* sb = g_img + BLOCK_SIZE;
    w32(sb + 0, INODE_COUNT);
    w32(sb + 4, IMG_BLOCKS);
    w32(sb + 8, 0);
    w32(sb + 12, IMG_BLOCKS - 14);
    w32(sb + 16, INODE_COUNT - 10);
    w32(sb + 20, 1);
    w32(sb + 24, 0);
    w32(sb + 28, 0);
    w32(sb + 32, 8192);
    w32(sb + 36, 8192);
    w32(sb + 40, INODE_COUNT);
    w16(sb + 56, 0xEF53);
    w16(sb + 58, 1);
    w16(sb + 60, 1);
    w32(sb + 64, 1);
    w32(sb + 68, 3600);
    w32(sb + 72, 0);
    w32(sb + 76, 1);
    w32(sb + 84, 11);
    w16(sb + 88, 128);
    w16(sb + 90, 0);
    w32(sb + 96, 0x2u);

    uint8_t* gd = g_img + 2 * BLOCK_SIZE;
    w32(gd + 0, 3);
    w32(gd + 4, 4);
    w32(gd + 8, ITABLE_BLOCK);
    w16(gd + 12, IMG_BLOCKS - 14);
    w16(gd + 14, INODE_COUNT - 10);
    w16(gd + 16, 1);

    uint8_t* bmap = g_img + 3 * BLOCK_SIZE;
    for (uint32_t bit = 0; bit <= 12; bit++)
        bmap[bit / 8] |= (uint8_t)(1u << (bit % 8));
    for (uint32_t bit = IMG_BLOCKS - 1; bit < 8192; bit++)
        bmap[bit / 8] |= (uint8_t)(1u << (bit % 8));

    uint8_t* imap = g_img + 4 * BLOCK_SIZE;
    for (uint32_t bit = 0; bit <= 9; bit++)
        imap[bit / 8] |= (uint8_t)(1u << (bit % 8));
    for (uint32_t bit = INODE_COUNT; bit < 8192; bit++)
        imap[bit / 8] |= (uint8_t)(1u << (bit % 8));

    uint8_t* root = g_img + ITABLE_BLOCK * BLOCK_SIZE + 1 * 128;
    w16(root + 0, 0040755);
    w32(root + 4, BLOCK_SIZE);
    w16(root + 26, 2);
    w32(root + 28, 2);
    w32(root + 40, ROOT_BLOCK);

    uint8_t* dir = g_img + ROOT_BLOCK * BLOCK_SIZE;
    w32(dir + 0, 2);
    w16(dir + 4, 12);
    dir[6] = 1;
    dir[7] = 2;
    dir[8] = '.';
    w32(dir + 12, 2);
    w16(dir + 16, BLOCK_SIZE - 12);
    dir[18] = 2;
    dir[19] = 2;
    dir[20] = '.';
    dir[21] = '.';
}

/* --------------------------------------------------------- modelo (shadow) */

#define MODEL_FILES 48
#define MODEL_DIRS 8
#define MODEL_MAX_PATH 96
#define CONTENT_MAX 4096

struct model_file {
    char path[MODEL_MAX_PATH];
    uint8_t content[CONTENT_MAX];
    size_t size;
    int alive;
    int is_symlink;
    char target[160];
};

struct model_dir {
    char path[MODEL_MAX_PATH];
    int alive;
};

static struct model_file g_files[MODEL_FILES];
static struct model_dir g_dirs[MODEL_DIRS];

static struct model_file* file_new(void) {
    for (size_t i = 0; i < MODEL_FILES; i++)
        if (!g_files[i].alive) return &g_files[i];
    return NULL;
}

static struct model_file* file_find(const char* path) {
    for (size_t i = 0; i < MODEL_FILES; i++)
        if (g_files[i].alive && strcmp(g_files[i].path, path) == 0)
            return &g_files[i];
    return NULL;
}

static struct model_dir* dir_new(void) {
    for (size_t i = 0; i < MODEL_DIRS; i++)
        if (!g_dirs[i].alive) return &g_dirs[i];
    return NULL;
}

static struct model_dir* dir_find(const char* path) {
    for (size_t i = 0; i < MODEL_DIRS; i++)
        if (g_dirs[i].alive && strcmp(g_dirs[i].path, path) == 0)
            return &g_dirs[i];
    return NULL;
}

static bool dir_model_empty(const char* dir_path) {
    size_t len = strlen(dir_path);
    for (size_t i = 0; i < MODEL_FILES; i++) {
        if (!g_files[i].alive) continue;
        if (strncmp(g_files[i].path, dir_path, len) == 0 &&
            g_files[i].path[len] == '/')
            return false;
    }
    for (size_t i = 0; i < MODEL_DIRS; i++) {
        if (!g_dirs[i].alive) continue;
        if (strncmp(g_dirs[i].path, dir_path, len) == 0 &&
            g_dirs[i].path[len] == '/')
            return false;
    }
    return true;
}

static int pick_dir(void) {
    int options[MODEL_DIRS + 1];
    int count = 0;
    options[count++] = -1;
    for (size_t i = 0; i < MODEL_DIRS; i++)
        if (g_dirs[i].alive) options[count++] = (int)i;
    return options[rnd() % (unsigned)count];
}

static void join_path(char* out, size_t cap, int dir_index,
                      const char* name) {
    size_t used = 0;
    out[0] = '\0';
    if (dir_index >= 0) {
        size_t len = strlen(g_dirs[dir_index].path);
        if (len + 1 >= cap) return;
        memcpy(out, g_dirs[dir_index].path, len);
        used = len;
    }
    out[used++] = '/';
    size_t len = strlen(name);
    if (used + len >= cap) { out[0] = '\0'; return; }
    memcpy(out + used, name, len + 1);
}

static const char* const names[] = {
    "alfa", "bravo", "charlie", "delta", "echo", "foxtrot", "golf", "hotel",
    "india", "juliet", "kilo", "lima", "mike", "november", "oscar", "papa",
    "quebec", "romeo", "sierra", "tango", "uniform", "victor", "whiskey",
    "xray", "yankee", "zulu", "arquivo-longo-de-teste", "dados", "notas",
};
#define NAME_COUNT (sizeof(names) / sizeof(names[0]))

/* -------------------------------------------------------------- operacoes */

static int op_create(void) {
    struct model_file* m = file_new();
    if (!m) return 0;
    char name[48];
    strcpy(name, names[rnd() % NAME_COUNT]);
    char path[MODEL_MAX_PATH];
    join_path(path, sizeof(path), pick_dir(), name);
    if (!path[0] || file_find(path) || dir_find(path)) return 0;
    struct ext2_inode inode;
    int r = ext2_create(g_vol, path, &inode);
    if (r == -ENOSPC) return 0;
    CHECK(r == 0);
    memset(m, 0, sizeof(*m));
    strcpy(m->path, path);
    m->alive = 1;
    size_t size = rnd() % 1800;
    for (size_t i = 0; i < size; i++) m->content[i] = (uint8_t)(rnd() & 0xFF);
    m->size = size;
    if (size) {
        ssize_t w = ext2_write(g_vol, &inode, 0, m->content, size);
        CHECK(w == (ssize_t)size);
    }
    return 0;
}

static size_t gather_regular(struct model_file** out) {
    size_t count = 0;
    for (size_t i = 0; i < MODEL_FILES; i++)
        if (g_files[i].alive && !g_files[i].is_symlink)
            out[count++] = &g_files[i];
    return count;
}

static int op_append(void) {
    struct model_file* candidates[MODEL_FILES];
    size_t count = gather_regular(candidates);
    if (!count) return 0;
    struct model_file* m = candidates[rnd() % count];
    struct ext2_inode inode;
    CHECK(ext2_lookup(g_vol, m->path, &inode) == 0);
    size_t add = rnd() % 900;
    if (m->size + add > CONTENT_MAX) add = CONTENT_MAX - m->size;
    for (size_t i = 0; i < add; i++)
        m->content[m->size + i] = (uint8_t)(rnd() & 0xFF);
    ssize_t w = ext2_write(g_vol, &inode, m->size, m->content + m->size, add);
    CHECK(w == (ssize_t)add);
    m->size += add;
    return 0;
}

static int op_hole(void) {
    struct model_file* candidates[MODEL_FILES];
    size_t count = gather_regular(candidates);
    if (!count) return 0;
    struct model_file* m = candidates[rnd() % count];
    if (m->size >= 2048) return 0;
    struct ext2_inode inode;
    CHECK(ext2_lookup(g_vol, m->path, &inode) == 0);
    uint64_t offset = m->size + (rnd() % 1024);
    uint8_t chunk[512];
    size_t len = rnd() % sizeof(chunk);
    if (offset + len > CONTENT_MAX) return 0;
    for (size_t i = 0; i < len; i++) chunk[i] = (uint8_t)(rnd() & 0xFF);
    for (uint64_t i = m->size; i < offset; i++) m->content[i] = 0;
    memcpy(m->content + offset, chunk, len);
    m->size = (size_t)(offset + len);
    ssize_t w = ext2_write(g_vol, &inode, offset, chunk, len);
    CHECK(w == (ssize_t)len);
    return 0;
}

static int op_truncate(void) {
    struct model_file* candidates[MODEL_FILES];
    size_t count = gather_regular(candidates);
    if (!count) return 0;
    struct model_file* m = candidates[rnd() % count];
    struct ext2_inode inode;
    CHECK(ext2_lookup(g_vol, m->path, &inode) == 0);
    size_t new_size = rnd() % (CONTENT_MAX / 2);
    CHECK(ext2_truncate(g_vol, &inode, new_size) == 0);
    if (new_size > m->size)
        memset(m->content + m->size, 0, new_size - m->size);
    m->size = new_size;
    return 0;
}

static int op_mkdir(void) {
    struct model_dir* d = dir_new();
    if (!d) return 0;
    char name[48];
    strcpy(name, names[rnd() % NAME_COUNT]);
    append_text(name, ".dir");
    char path[MODEL_MAX_PATH];
    join_path(path, sizeof(path), pick_dir(), name);
    if (!path[0] || dir_find(path) || file_find(path)) return 0;
    int r = ext2_mkdir(g_vol, path);
    if (r == -ENOSPC) return 0;
    CHECK(r == 0);
    memset(d, 0, sizeof(*d));
    strcpy(d->path, path);
    d->alive = 1;
    return 0;
}

static int op_rmdir(void) {
    struct model_dir* candidates[MODEL_DIRS];
    size_t count = 0;
    for (size_t i = 0; i < MODEL_DIRS; i++)
        if (g_dirs[i].alive && dir_model_empty(g_dirs[i].path))
            candidates[count++] = &g_dirs[i];
    if (!count) return 0;
    struct model_dir* d = candidates[rnd() % count];
    CHECK(ext2_rmdir(g_vol, d->path) == 0);
    d->alive = 0;
    return 0;
}

static int op_unlink(void) {
    struct model_file* candidates[MODEL_FILES];
    size_t count = 0;
    for (size_t i = 0; i < MODEL_FILES; i++)
        if (g_files[i].alive) candidates[count++] = &g_files[i];
    if (!count) return 0;
    struct model_file* m = candidates[rnd() % count];
    CHECK(ext2_unlink(g_vol, m->path) == 0);
    m->alive = 0;
    return 0;
}

static int op_symlink(void) {
    struct model_file* m = file_new();
    if (!m) return 0;
    char name[48];
    strcpy(name, names[rnd() % NAME_COUNT]);
    append_text(name, ".lnk");
    char path[MODEL_MAX_PATH];
    join_path(path, sizeof(path), pick_dir(), name);
    if (!path[0] || file_find(path) || dir_find(path)) return 0;
    static const char short_target[] = "um-alvo-curto";
    static char long_target[128];
    if (!long_target[0]) memset(long_target, 'L', sizeof(long_target) - 1);
    const char* target = (rnd() & 1) ? short_target : long_target;
    int r = ext2_symlink(g_vol, path, target);
    if (r == -ENOSPC) return 0;
    CHECK(r == 0);
    memset(m, 0, sizeof(*m));
    strcpy(m->path, path);
    strcpy(m->target, target);
    m->alive = 1;
    m->is_symlink = 1;
    return 0;
}

static int op_rename(void) {
    struct model_file* candidates[MODEL_FILES];
    size_t count = 0;
    for (size_t i = 0; i < MODEL_FILES; i++)
        if (g_files[i].alive) candidates[count++] = &g_files[i];
    if (!count) return 0;
    struct model_file* m = candidates[rnd() % count];
    char name[48];
    strcpy(name, names[rnd() % NAME_COUNT]);
    append_text(name, ".mv");
    char path[MODEL_MAX_PATH];
    join_path(path, sizeof(path), pick_dir(), name);
    if (!path[0]) return 0;
    if (strcmp(path, m->path) == 0) return 0;
    struct model_file* victim = file_find(path);
    int r = ext2_rename(g_vol, m->path, path);
    if (r == -ENOSPC) return 0;
    CHECK(r == 0);
    if (victim) victim->alive = 0;
    strcpy(m->path, path);
    return 0;
}

/* -------------------------------------------------------- verificacao */

static int verify_all(void) {
    static uint8_t scratch[CONTENT_MAX];
    for (size_t i = 0; i < MODEL_FILES; i++) {
        struct model_file* m = &g_files[i];
        if (!m->alive) continue;
        if (m->is_symlink) {
            char buf[192];
            int len = ext2_readlink(g_vol, m->path, buf, sizeof(buf));
            CHECK(len == (int)strlen(m->target));
            CHECK(strcmp(buf, m->target) == 0);
            continue;
        }
        struct ext2_inode inode;
        if (ext2_lookup(g_vol, m->path, &inode) != 0) {
            say("lookup falhou em ");
            say(m->path);
            return __LINE__;
        }
        if (inode.size != m->size) {
            say("tamanho divergente em ");
            say(m->path);
            return __LINE__;
        }
        if (m->size) {
            ssize_t got = ext2_read(g_vol, &inode, 0, scratch, m->size);
            if (got != (ssize_t)m->size) {
                say("read curto em ");
                say(m->path);
                return __LINE__;
            }
            if (memcmp(scratch, m->content, m->size) != 0) {
                say("conteudo divergente em ");
                say(m->path);
                return __LINE__;
            }
        }
    }
    for (size_t i = 0; i < MODEL_DIRS; i++) {
        if (!g_dirs[i].alive) continue;
        struct ext2_inode inode;
        CHECK(ext2_lookup(g_vol, g_dirs[i].path, &inode) == 0);
        CHECK((inode.mode & 0xF000u) == 0x4000u);
    }
    return 0;
}

static int verify_counters(void) {
    (void)blk_sync_all();
    const uint8_t* bmap = g_img + 3 * BLOCK_SIZE;
    const uint8_t* imap = g_img + 4 * BLOCK_SIZE;
    uint32_t free_blocks = 0;
    for (uint32_t b = 1; b < IMG_BLOCKS; b++)
        if (!(bmap[(b - 1) / 8] & (1u << ((b - 1) % 8)))) free_blocks++;
    uint32_t free_inodes = 0;
    for (uint32_t i = 0; i < INODE_COUNT; i++)
        if (!(imap[i / 8] & (1u << (i % 8)))) free_inodes++;
    const uint8_t* sb = g_img + BLOCK_SIZE;
    const uint8_t* gd = g_img + 2 * BLOCK_SIZE;
    if (r32(sb + 12) != free_blocks) {
        say("free_blocks sb="); say_number(r32(sb + 12));
        say(" real="); say_number(free_blocks);
        return __LINE__;
    }
    if (r32(sb + 16) != free_inodes) {
        say("free_inodes sb="); say_number(r32(sb + 16));
        say(" real="); say_number(free_inodes);
        return __LINE__;
    }
    uint32_t gd_fb = r16(gd + 12);
    uint32_t gd_fi = r16(gd + 14);
    uint32_t gd_ud = r16(gd + 16);
    if (gd_fb != free_blocks) {
        say("gd free_blocks="); say_number(gd_fb);
        say(" real="); say_number(free_blocks);
        return __LINE__;
    }
    if (gd_fi != free_inodes) {
        say("gd free_inodes="); say_number(gd_fi);
        say(" real="); say_number(free_inodes);
        return __LINE__;
    }
    uint32_t dirs = 1;
    for (size_t i = 0; i < MODEL_DIRS; i++)
        if (g_dirs[i].alive) dirs++;
    if (gd_ud != dirs) {
        say("gd used_dirs="); say_number(gd_ud);
        say(" esperado="); say_number(dirs);
        return __LINE__;
    }
    return 0;
}

static int run_e2fsck(void) {
    if (system("command -v e2fsck >/dev/null 2>&1") != 0) {
        say("ext2_write_test: e2fsck ausente; validacao interna apenas\n");
        return 0;
    }
    static const char path[] = "/tmp/tach-ext2-write-test.img";
    int fd = open(path, HOST_O_WRONLY | HOST_O_CREAT | HOST_O_TRUNC, 0644);
    CHECK(fd >= 0);
    size_t done = 0;
    while (done < IMG_BYTES) {
        ssize_t w = write(fd, g_img + done, IMG_BYTES - done);
        CHECK(w > 0);
        done += (size_t)w;
    }
    (void)close(fd);
    char cmd[96];
    const char* prefix = "e2fsck -fn ";
    memcpy(cmd, prefix, strlen(prefix));
    memcpy(cmd + strlen(prefix), path, sizeof(path));
    cmd[strlen(prefix) + sizeof(path) - 1] = '\0';
    if (system(cmd) != 0) {
        say("ext2_write_test: e2fsck -fn REPROVOU a imagem\n");
        return __LINE__;
    }
    say("ext2_write_test: e2fsck -fn limpo\n");
    return 0;
}

int main(void) {
    kheap_init(g_arena, sizeof(g_arena));
    blk_init();

    typedef int (*op_fn)(void);
    static const op_fn ops[] = {
        op_create, op_append, op_hole, op_truncate, op_mkdir, op_rmdir,
        op_unlink, op_symlink, op_rename,
    };

    for (unsigned round = 0; round < 8; round++) {
        g_seed = 0x9E3779B9u * (round + 1) + 12345u;
        format_image();
        struct blkdev* dev = ramdisk_create("hdx", g_img, IMG_BYTES, false);
        CHECK(dev != NULL);
        CHECK(ext2_mount(dev, &g_vol) == 0);
        memset(g_files, 0, sizeof(g_files));
        memset(g_dirs, 0, sizeof(g_dirs));

        for (int i = 0; i < 400; i++) {
            int line = ops[rnd() % (sizeof(ops) / sizeof(ops[0]))]();
            if (line) {
                say("ext2_write_test: operacao (round ");
                say_number(round);
                say(", linha ");
                say_number((unsigned)line);
                say(")\n");
                return 1;
            }
        }
        int line = verify_all();
        if (line) {
            say("ext2_write_test: verificacao (round ");
            say_number(round);
            say(", linha ");
            say_number((unsigned)line);
            say(")\n");
            return 1;
        }
        line = verify_counters();
        if (line) {
            say("ext2_write_test: contadores (round ");
            say_number(round);
            say(", linha ");
            say_number((unsigned)line);
            say(")\n");
            return 1;
        }

        CHECK(ext2_unmount(g_vol) == 0);
        CHECK(ext2_mount(dev, &g_vol) == 0);
        line = verify_all();
        if (line) {
            say("ext2_write_test: remontagem (round ");
            say_number(round);
            say(", linha ");
            say_number((unsigned)line);
            say(")\n");
            return 1;
        }
        CHECK(ext2_unmount(g_vol) == 0);
        ramdisk_destroy(dev);
    }

    format_image();
    struct blkdev* dev = ramdisk_create("hdx", g_img, IMG_BYTES, false);
    CHECK(dev != NULL);
    CHECK(ext2_mount(dev, &g_vol) == 0);
    memset(g_files, 0, sizeof(g_files));
    memset(g_dirs, 0, sizeof(g_dirs));
    g_seed = 20260101u;
    for (int i = 0; i < 400; i++) {
        int line = ops[rnd() % (sizeof(ops) / sizeof(ops[0]))]();
        if (line) {
            say("ext2_write_test: rodada final (linha ");
            say_number((unsigned)line);
            say(")\n");
            return 1;
        }
    }
    int line = verify_all();
    if (line) { say("ext2_write_test: verificacao final\n"); return 1; }
    line = verify_counters();
    if (line) { say("ext2_write_test: contadores finais\n"); return 1; }
    CHECK(ext2_unmount(g_vol) == 0);
    ramdisk_destroy(dev);

    line = run_e2fsck();
    if (line) return 1;
    say("ext2_write_test: ok\n");
    return 0;
}
