/* Host test: ext2 somente leitura (src/fs/ext2.c).
 *
 * Monta imagens ext2 sinteticas em memoria (formatador minimo escrito aqui):
 * 1 KiB de bloco, inode raiz, arquivo pequeno, subdiretorio aninhado, arquivo
 * com indireto simples, arquivo esparso e arquivo com indireto duplo. Roda a
 * mesma bateria para rev 0, rev 1 com inodes de 128 bytes e rev 1 com inodes
 * de 256 bytes, pelo VFS montado em /mnt, e depois confere que imagens com
 * magico/geometria/estruturas corrompidas falham com erro (nunca travam).
 * Retorna __LINE__ da falha. */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <drivers/block/blk.h>
#include <fs/ext2.h>
#include <fs/vfs.h>

/* So esta chamada de libc (sem incluir cabecalhos do host, que conflitam
 * com kernel/types.h). */
ssize_t write(int fd, const void* buf, size_t count);

#define CHECK(cond) do { if (!(cond)) return __LINE__; } while (0)
#define TRY(expr) do { int try_result = (expr); if (try_result) return try_result; } while (0)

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

/* ============================================================ formatador */

#define BLOCK_SIZE        1024u
#define IMG_BLOCKS        512u
#define INODE_COUNT       32u
#define INODE_TABLE_BLOCK 5u
#define DATA_START        16u

#define ROOT_INO   2u
#define HELLO_INO  11u
#define SUB_INO    12u
#define NESTED_INO 13u
#define BIG_INO    14u
#define SPARSE_INO 15u
#define DBL_INO    16u

#define HELLO_SIZE  17u
#define NESTED_SIZE 12u
#define BIG_SIZE    13000u                 /* > 12 KiB: usa indireto simples */
#define DBL_SIZE    (268u * BLOCK_SIZE + 100u) /* bloco logico 268: duplo */

static uint8_t g_img[IMG_BLOCKS * BLOCK_SIZE] __attribute__((aligned(16)));

static struct {
    uint32_t rev;
    uint32_t inode_size;
    uint32_t next;
    uint32_t root_block;
    uint32_t dbl_l1;
} g;

static void w16(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void w32(uint8_t* p, uint32_t v) {
    w16(p, v);
    w16(p + 2, v >> 16);
}

static uint8_t* block_ptr(uint32_t block) {
    return g_img + (size_t)block * BLOCK_SIZE;
}

static uint32_t take_block(void) { return g.next++; }

static uint8_t* inode_ptr(uint32_t ino) {
    return block_ptr(INODE_TABLE_BLOCK) + (size_t)(ino - 1u) * g.inode_size;
}

static void inode_set(uint32_t ino, uint16_t mode, uint32_t size,
                      const uint32_t* blocks) {
    uint8_t* p = inode_ptr(ino);
    w16(p + 0, mode);
    w32(p + 4, size);
    w16(p + 26, 1);                 /* i_links_count */
    for (uint32_t i = 0; i < 15u; i++) w32(p + 40 + i * 4u, blocks[i]);
}

/* ------------------------------------------------------ entradas de dir */

struct dirw {
    uint8_t* block;
    uint32_t pos;
    uint32_t last;
};

static void dirw_init(struct dirw* d, uint32_t block) {
    d->block = block_ptr(block);
    d->pos = 0;
    d->last = 0xFFFFFFFFu;
}

static void dirw_add(struct dirw* d, uint32_t ino, uint8_t type,
                     const char* name) {
    uint32_t len = (uint32_t)strlen(name);
    uint32_t rec = (8u + len + 3u) & ~3u;
    d->last = d->pos;
    w32(d->block + d->pos, ino);
    w16(d->block + d->pos + 4, rec);
    d->block[d->pos + 6] = (uint8_t)len;
    d->block[d->pos + 7] = g.rev ? type : 0;   /* rev 0: name_len e 16 bits */
    memcpy(d->block + d->pos + 8, name, len);
    d->pos += rec;
}

/* A ultima entrada passa a cobrir o resto do bloco. */
static void dirw_end(struct dirw* d) {
    if (d->last != 0xFFFFFFFFu) w16(d->block + d->last + 4, BLOCK_SIZE - d->last);
}

/* ------------------------------------------------------------- formato */

static void format(uint32_t rev, uint32_t inode_size) {
    memset(g_img, 0, sizeof(g_img));
    g.rev = rev;
    g.inode_size = inode_size;
    g.next = DATA_START;
    g.root_block = 0;
    g.dbl_l1 = 0;

    uint8_t* sb = g_img + BLOCK_SIZE;
    w32(sb + 0, INODE_COUNT);
    w32(sb + 4, IMG_BLOCKS);
    w32(sb + 12, 100);                 /* s_free_blocks_count */
    w32(sb + 16, 16);                  /* s_free_inodes_count */
    w32(sb + 20, 1);                   /* s_first_data_block (1 KiB) */
    w32(sb + 24, 0);                   /* s_log_block_size: 1024 bytes */
    w32(sb + 28, 0);                   /* s_log_frag_size */
    w32(sb + 32, IMG_BLOCKS);          /* s_blocks_per_group */
    w32(sb + 36, IMG_BLOCKS);
    w32(sb + 40, INODE_COUNT);         /* s_inodes_per_group */
    w16(sb + 56, 0xEF53);              /* s_magic */
    w16(sb + 58, 1);                   /* s_state: clean */
    w32(sb + 76, rev);                 /* s_rev_level */
    w32(sb + 84, 11);                  /* s_first_ino */
    w16(sb + 88, rev ? (uint16_t)inode_size : 0);
    w32(sb + 96, rev ? 0x2u : 0u);     /* s_feature_incompat: FILETYPE */
    memcpy(sb + 120, "EXT2TEST", 8);   /* s_volume_name */

    uint8_t* gd = g_img + 2 * BLOCK_SIZE;
    w32(gd + 0, 3);                   /* bg_block_bitmap */
    w32(gd + 4, 4);                   /* bg_inode_bitmap */
    w32(gd + 8, INODE_TABLE_BLOCK);    /* bg_inode_table */
    w16(gd + 12, 100);
    w16(gd + 14, 16);
    w16(gd + 16, 3);
}

static uint8_t hello_byte(uint32_t i) {
    static const char text[] = "Hello from ext2!\n";
    return (uint8_t)text[i];
}

static uint8_t nested_byte(uint32_t i) {
    static const char text[] = "nested file\n";
    return (uint8_t)text[i];
}

static uint8_t big_byte(uint32_t i) { return (uint8_t)(i * 7u + 3u); }
static uint8_t dbl_byte(uint32_t i) { return (uint8_t)(i * 13u + 5u); }
static uint8_t zero_byte(uint32_t i) { (void)i; return 0; }

static void populate(void) {
    uint32_t root = take_block();
    uint32_t hello = take_block();
    uint32_t sub = take_block();
    uint32_t nested = take_block();
    uint32_t big_direct[12];
    for (uint32_t i = 0; i < 12u; i++) big_direct[i] = take_block();
    uint32_t big_ind = take_block();
    uint32_t big_ind_data = take_block();
    uint32_t dbl_l1 = take_block();
    uint32_t dbl_l2 = take_block();
    uint32_t dbl_data = take_block();
    g.root_block = root;
    g.dbl_l1 = dbl_l1;

    for (uint32_t i = 0; i < HELLO_SIZE; i++) block_ptr(hello)[i] = hello_byte(i);
    for (uint32_t i = 0; i < NESTED_SIZE; i++) block_ptr(nested)[i] = nested_byte(i);

    /* big.bin: 12 blocos diretos + 1 indireto simples. */
    for (uint32_t i = 0; i < BIG_SIZE; i++) {
        uint32_t logical = i / BLOCK_SIZE;
        uint32_t within = i % BLOCK_SIZE;
        uint32_t block = logical < 12u ? big_direct[logical] : big_ind_data;
        block_ptr(block)[within] = big_byte(i);
    }
    w32(block_ptr(big_ind), big_ind_data);

    /* dbl.bin: bloco logico 268 (faixa do indireto duplo), esparso antes. */
    w32(block_ptr(dbl_l1), dbl_l2);
    w32(block_ptr(dbl_l2), dbl_data);
    for (uint32_t i = 0; i < 100u; i++) block_ptr(dbl_data)[i] = dbl_byte(i);

    uint32_t b[15];
    memset(b, 0, sizeof(b));
    b[0] = root;
    inode_set(ROOT_INO, 0x41EDu, BLOCK_SIZE, b);      /* dir 0755 */
    memset(b, 0, sizeof(b));
    b[0] = hello;
    inode_set(HELLO_INO, 0x81A4u, HELLO_SIZE, b);     /* reg 0644 */
    memset(b, 0, sizeof(b));
    b[0] = sub;
    inode_set(SUB_INO, 0x41EDu, BLOCK_SIZE, b);
    memset(b, 0, sizeof(b));
    b[0] = nested;
    inode_set(NESTED_INO, 0x81A4u, NESTED_SIZE, b);
    memset(b, 0, sizeof(b));
    for (uint32_t i = 0; i < 12u; i++) b[i] = big_direct[i];
    b[12] = big_ind;
    inode_set(BIG_INO, 0x81A4u, BIG_SIZE, b);
    memset(b, 0, sizeof(b));
    inode_set(SPARSE_INO, 0x81A4u, 100, b);           /* i_block todo 0 */
    memset(b, 0, sizeof(b));
    b[13] = dbl_l1;
    inode_set(DBL_INO, 0x81A4u, DBL_SIZE, b);

    struct dirw d;
    dirw_init(&d, root);
    dirw_add(&d, ROOT_INO, 2, ".");
    dirw_add(&d, ROOT_INO, 2, "..");
    dirw_add(&d, HELLO_INO, 1, "hello.txt");
    dirw_add(&d, SUB_INO, 2, "subdir");
    dirw_add(&d, BIG_INO, 1, "big.bin");
    dirw_add(&d, SPARSE_INO, 1, "sparse.bin");
    dirw_add(&d, DBL_INO, 1, "dbl.bin");
    dirw_end(&d);

    dirw_init(&d, sub);
    dirw_add(&d, SUB_INO, 2, ".");
    dirw_add(&d, ROOT_INO, 2, "..");
    dirw_add(&d, NESTED_INO, 1, "nested.txt");
    dirw_end(&d);
}

/* =============================================================== testes */

static struct blkdev* attach_bytes(size_t bytes) {
    return ramdisk_create("ram0", g_img, bytes, true);
}

static struct blkdev* attach(void) { return attach_bytes(sizeof(g_img)); }

static int mount_expect(struct blkdev* dev, int expected) {
    int result = ext2_vfs_mount(dev, "/mnt");
    CHECK(result == expected);
    ramdisk_destroy(dev);
    return 0;
}

/* ------------------------------------------------------- imagem valida */

typedef uint8_t (*pattern_fn)(uint32_t);

static int check_file(const char* path, pattern_fn pattern, uint32_t size) {
    static uint8_t buf[300000];
    CHECK(size <= sizeof(buf));
    int error = 99;
    struct vnode* v = vfs_open_err(path, O_RDONLY, &error);
    CHECK(v && error == 0 && v->type == VNODE_FILE && v->size == size);

    CHECK(vfs_read(v, buf, sizeof(buf), 0) == (ssize_t)size);
    for (uint32_t i = 0; i < size; i++) CHECK(buf[i] == pattern(i));
    CHECK(vfs_read(v, buf, 10, (int64_t)size) == 0);
    CHECK(vfs_read(v, buf, 10, (int64_t)size + 5000) == 0);
    CHECK(vfs_read(v, buf, 10, -1) == -EINVAL);
    if (size) {
        CHECK(vfs_read(v, buf, 100, (int64_t)(size - 1u)) == 1);
        CHECK(buf[0] == pattern(size - 1u));
        CHECK(vfs_read(v, buf, 1, 0) == 1 && buf[0] == pattern(0));
    }
    vfs_release(v);
    return 0;
}

#define MAX_NAMES 16
static char g_names[MAX_NAMES][EXT2_NAME_MAX + 1];
static size_t g_name_count;

static int list_dir(const char* path) {
    int error = 99;
    struct vnode* v = vfs_open_err(path, O_RDONLY, &error);
    CHECK(v && error == 0 && v->type == VNODE_DIR);
    size_t n = 0;
    for (;;) {
        struct dirent de;
        int result = vfs_readdir(v, n, &de);
        CHECK(result >= 0);
        if (result == 0) break;
        CHECK(n < MAX_NAMES);
        strcpy(g_names[n++], de.d_name);
    }
    vfs_release(v);
    g_name_count = n;
    return 0;
}

static bool has_name(const char* name) {
    for (size_t i = 0; i < g_name_count; i++)
        if (strcmp(g_names[i], name) == 0) return true;
    return false;
}

static int test_valid(uint32_t rev, uint32_t inode_size) {
    format(rev, inode_size);
    populate();
    struct blkdev* dev = attach();
    CHECK(dev);
    CHECK(ext2_vfs_mount(dev, "/mnt") == 0);

    /* listagem da raiz: so entradas reais, na ordem do disco */
    TRY(list_dir("/mnt"));
    CHECK(g_name_count == 5);
    CHECK(strcmp(g_names[0], "hello.txt") == 0);
    CHECK(strcmp(g_names[1], "subdir") == 0);
    CHECK(has_name("big.bin") && has_name("sparse.bin") && has_name("dbl.bin"));
    CHECK(!has_name(".") && !has_name(".."));
    TRY(list_dir("/mnt/subdir"));
    CHECK(g_name_count == 1 && strcmp(g_names[0], "nested.txt") == 0);

    /* conteudo exato */
    TRY(check_file("/mnt/hello.txt", hello_byte, HELLO_SIZE));
    TRY(check_file("/mnt/subdir/nested.txt", nested_byte, NESTED_SIZE));
    TRY(check_file("/mnt/big.bin", big_byte, BIG_SIZE));   /* indireto simples */
    TRY(check_file("/mnt/sparse.bin", zero_byte, 100));    /* buracos = zeros */

    /* indireto duplo: so o bloco 268 tem dados, o resto e buraco */
    int error = 99;
    struct vnode* v = vfs_open_err("/mnt/dbl.bin", O_RDONLY, &error);
    CHECK(v && v->size == DBL_SIZE);
    static uint8_t buf[4096];
    CHECK(vfs_read(v, buf, 100, 268 * (int64_t)BLOCK_SIZE) == 100);
    for (uint32_t i = 0; i < 100u; i++) CHECK(buf[i] == dbl_byte(i));
    memset(buf, 0xAA, sizeof(buf));
    CHECK(vfs_read(v, buf, 64, 12 * (int64_t)BLOCK_SIZE) == 64);
    for (uint32_t i = 0; i < 64u; i++) CHECK(buf[i] == 0);
    vfs_release(v);

    /* "." e ".." em caminhos */
    v = vfs_open_err("/mnt/./subdir/../hello.txt", O_RDONLY, &error);
    CHECK(v && error == 0 && v->size == HELLO_SIZE);
    vfs_release(v);

    /* erros de caminho */
    CHECK(vfs_open_err("/mnt/missing", O_RDONLY, &error) == NULL && error == -ENOENT);
    CHECK(vfs_open_err("/mnt/hello.txt/x", O_RDONLY, &error) == NULL &&
          error == -ENOTDIR);

    /* escrita recusada */
    CHECK(vfs_open_err("/mnt/hello.txt", O_WRONLY, &error) == NULL && error == -EROFS);
    CHECK(vfs_open_err("/mnt/subdir", O_WRONLY, &error) == NULL && error == -EISDIR);
    CHECK(vfs_open_err("/mnt/new.txt", O_CREAT | O_WRONLY, &error) == NULL &&
          error == -EROFS);
    v = vfs_open_err("/mnt/hello.txt", O_RDONLY, &error);
    CHECK(v && vfs_write(v, "x", 1, 0) == -EROFS);
    struct dirent de;
    CHECK(vfs_readdir(v, 0, &de) == -ENOTDIR);

    /* desmontar com arquivo aberto: -EBUSY; depois libera */
    CHECK(vfs_umount("/mnt") == -EBUSY);
    vfs_release(v);
    CHECK(vfs_umount("/mnt") == 0);

    ramdisk_destroy(dev);
    return 0;
}

/* ------------------------------------------- API de volume (sem VFS) */

static int test_core(void) {
    format(1, 128);
    populate();
    struct blkdev* dev = attach();
    CHECK(dev);
    struct ext2_vol* vol = NULL;
    CHECK(ext2_mount(dev, &vol) == 0 && vol);

    struct ext2_inode in;
    CHECK(ext2_lookup(vol, "/", &in) == 0 && (in.mode & 0x4000u));
    CHECK(ext2_lookup(vol, "", &in) == 0 && (in.mode & 0x4000u));
    CHECK(ext2_lookup(vol, "//subdir///nested.txt", &in) == 0 &&
          in.size == NESTED_SIZE);
    CHECK(ext2_lookup(vol, "/./subdir/../hello.txt", &in) == 0 &&
          in.size == HELLO_SIZE);
    CHECK(ext2_lookup(vol, "/nope", &in) == -ENOENT);
    CHECK(ext2_lookup(vol, "/hello.txt/x", &in) == -ENOTDIR);

    struct ext2_inode dir;
    CHECK(ext2_lookup(vol, "/", &dir) == 0);
    struct ext2_dirent de;
    CHECK(ext2_readdir(vol, &dir, 0, &de) == 1 &&
          strcmp(de.name, "hello.txt") == 0 && de.ino == HELLO_INO);
    CHECK(ext2_readdir(vol, &dir, 1, &de) == 1 &&
          strcmp(de.name, "subdir") == 0 && (de.mode & 0x4000u));
    CHECK(ext2_readdir(vol, &dir, 5, &de) == 0);
    CHECK(ext2_readdir(vol, &dir, 99, &de) == 0);

    CHECK(ext2_lookup(vol, "/hello.txt", &in) == 0);
    static uint8_t buf[64];
    CHECK(ext2_read(vol, &in, 0, buf, sizeof(buf)) == HELLO_SIZE);
    CHECK(ext2_read(vol, &in, HELLO_SIZE, buf, 10) == 0);
    CHECK(ext2_read(vol, &in, 0, buf, 0) == 0);

    CHECK(ext2_lookup(vol, "/subdir", &dir) == 0);
    CHECK(ext2_read(vol, &dir, 0, buf, 1) == -EISDIR);
    CHECK(ext2_readdir(vol, &dir, 0, &de) == 1 &&
          strcmp(de.name, "nested.txt") == 0);

    CHECK(ext2_unmount(vol) == 0);
    ramdisk_destroy(dev);
    return 0;
}

/* --------------------------------------------------- imagens corrompidas */

static int test_mount_rejects(void) {
    struct blkdev* dev;

    format(1, 128); populate();
    w16(g_img + BLOCK_SIZE + 56, 0x1234);              /* magico */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -ENOEXEC));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 24, 3);                   /* bloco de 8 KiB */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 4, IMG_BLOCKS + 1);       /* maior que o disco */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 0, 0);                    /* sem inodes */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 32, 0);                   /* blocks_per_group 0 */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 40, 0);                   /* inodes_per_group 0 */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 20, 0);                   /* first_data_block */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w16(g_img + BLOCK_SIZE + 88, 0);                   /* inode_size 0 (rev 1) */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w16(g_img + BLOCK_SIZE + 88, 2048);                /* inode > bloco */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 76, 2);                   /* revisao desconhecida */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -ENOTSUP));

    format(1, 128); populate();
    w32(g_img + BLOCK_SIZE + 96, 0x1);                 /* incompat desconhecido */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -ENOTSUP));

    format(1, 128); populate();
    w32(g_img + 2 * BLOCK_SIZE + 8, 0xFFFF);           /* tabela de inodes fora */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EIO));

    format(1, 128); populate();
    w16(inode_ptr(ROOT_INO) + 0, 0x81A4u);             /* raiz nao e diretorio */
    dev = attach(); CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));

    format(1, 128); populate();
    dev = attach_bytes(sizeof(g_img) - 512);           /* disco menor que o FS */
    CHECK(dev);
    TRY(mount_expect(dev, -EINVAL));
    return 0;
}

/* Estruturas corrompidas: monta (o superbloco esta bom) e exige erro na
 * leitura, sem loop nem acesso fora dos limites. */
static int test_corrupt_structures(void) {
    struct blkdev* dev;
    struct ext2_vol* vol;
    struct ext2_inode in;
    struct ext2_dirent de;
    static uint8_t buf[64];

    /* rec_len invalido na primeira entrada da raiz */
    format(1, 128); populate();
    w16(block_ptr(g.root_block) + 4, 1);
    dev = attach(); CHECK(dev);
    CHECK(ext2_mount(dev, &vol) == 0);
    CHECK(ext2_lookup(vol, "/", &in) == 0);
    CHECK(ext2_readdir(vol, &in, 0, &de) == -EIO);
    CHECK(ext2_lookup(vol, "/hello.txt", &in) == -EIO);
    CHECK(ext2_unmount(vol) == 0);
    ramdisk_destroy(dev);

    /* tamanho do diretorio raiz absurdo (anti-loop) */
    format(1, 128); populate();
    w32(inode_ptr(ROOT_INO) + 4, 0xFFFFFFFFu);
    dev = attach(); CHECK(dev);
    CHECK(ext2_mount(dev, &vol) == 0);
    CHECK(ext2_lookup(vol, "/", &in) == 0);
    CHECK(ext2_readdir(vol, &in, 0, &de) == -EIO);
    CHECK(ext2_unmount(vol) == 0);
    ramdisk_destroy(dev);

    /* entrada de diretorio apontando para inode inexistente */
    format(1, 128); populate();
    w32(block_ptr(g.root_block) + 24, 9999);   /* 3a entrada: hello.txt */
    dev = attach(); CHECK(dev);
    CHECK(ext2_mount(dev, &vol) == 0);
    CHECK(ext2_lookup(vol, "/hello.txt", &in) == -EIO);
    CHECK(ext2_unmount(vol) == 0);
    ramdisk_destroy(dev);

    /* ponteiro de indireto simples fora do volume */
    format(1, 128); populate();
    w32(inode_ptr(BIG_INO) + 40 + 12 * 4, IMG_BLOCKS + 100);
    dev = attach(); CHECK(dev);
    CHECK(ext2_mount(dev, &vol) == 0);
    CHECK(ext2_lookup(vol, "/big.bin", &in) == 0);
    CHECK(ext2_read(vol, &in, 12u * BLOCK_SIZE, buf, sizeof(buf)) == -EIO);
    CHECK(ext2_unmount(vol) == 0);
    ramdisk_destroy(dev);

    /* ponteiro de segundo nivel do indireto duplo fora do volume */
    format(1, 128); populate();
    w32(block_ptr(g.dbl_l1), IMG_BLOCKS + 7);
    dev = attach(); CHECK(dev);
    CHECK(ext2_mount(dev, &vol) == 0);
    CHECK(ext2_lookup(vol, "/dbl.bin", &in) == 0);
    CHECK(ext2_read(vol, &in, 268u * BLOCK_SIZE, buf, sizeof(buf)) == -EIO);
    CHECK(ext2_unmount(vol) == 0);
    ramdisk_destroy(dev);
    return 0;
}

int main(void) {
    kheap_init(g_arena, sizeof(g_arena));
    blk_init();
    vfs_init();
    int r = test_valid(1, 128);
    if (!r) r = test_valid(0, 128);
    if (!r) r = test_valid(1, 256);
    if (!r) r = test_core();
    if (!r) r = test_mount_rejects();
    if (!r) r = test_corrupt_structures();
    if (r) {
        say("ext2_test: falhou na linha ");
        say_number((unsigned)r);
    } else {
        say("ext2_test: ok\n");
    }
    return r ? 1 : 0;
}
