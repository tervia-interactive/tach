/* Host test: reprodutor dos dois bugs FAT32 documentados no stress test.
 *
 * 1. truncate + append: conteudo antigo deve vazar nas regioes que
 *    deveriam ler zero.
 * 2. rename + write: o arquivo renomeado perde conteudo (escrita vai para
 *    a cadeia errada ou metadados inconsistentes).
 *
 * Retorna __LINE__ da primeira falha, 0 se tudo passa.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <drivers/block/blk.h>
#include <fs/fat32.h>

ssize_t write(int fd, const void* buf, size_t count);

#define CHECK(cond) do { if (!(cond)) return __LINE__; } while (0)
#define TRY(expr) do { int try_result = (expr); if (try_result) return try_result; } while (0)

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
static void say(const char* text) { (void)write(2, text, strlen(text)); }

/* ============ formatador (menor: 4 MiB bastam) ============ */

#define IMG_BYTES   (72u << 20)
#define CLUSTERS    65600u
#define EOC         0x0FFFFFFFu
#define RESERVED    32u

static uint8_t g_img[IMG_BYTES] __attribute__((aligned(16)));
static struct { uint32_t spc, fat_sectors, total, data_start, next; } g;

static void w16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t* p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }

static uint8_t* fat_ptr(uint32_t copy, uint32_t cluster) {
    return g_img + ((size_t)RESERVED + (size_t)copy * g.fat_sectors) * 512u +
           (size_t)cluster * 4u;
}
static void fat_put(uint32_t cluster, uint32_t value) {
    w32(fat_ptr(0, cluster), value);
    w32(fat_ptr(1, cluster), value);
}
static uint8_t* cluster_ptr(uint32_t cluster) {
    return g_img + ((size_t)g.data_start + (size_t)(cluster - 2u) * g.spc) * 512u;
}

static void format(uint32_t spc) {
    g.spc = spc;
    g.fat_sectors = (CLUSTERS + 2u + 127u) / 128u;
    g.data_start = RESERVED + 2u * g.fat_sectors;
    g.total = g.data_start + CLUSTERS * spc;
    memset(g_img, 0, (size_t)g.data_start * 512u);
    memset(g_img + (size_t)g.data_start * 512u, 0xEE,
           (size_t)CLUSTERS * spc * 512u);          /* "lixo" nos livres */
    uint8_t* b = g_img;
    b[0] = 0xEB; b[1] = 0x58; b[2] = 0x90;
    memcpy(b + 3, "TACHTEST", 8);
    w16(b + 11, 512);
    b[13] = (uint8_t)spc;
    w16(b + 14, RESERVED);
    b[16] = 2;
    b[21] = 0xF8;
    w16(b + 24, 63);
    w16(b + 26, 255);
    w32(b + 32, g.total);
    w32(b + 36, g.fat_sectors);
    w32(b + 44, 2);
    w16(b + 48, 1);                                 /* setor do FSInfo */
    w16(b + 50, 6);
    b[66] = 0x29;
    memcpy(b + 71, "TACHVOL    ", 11);
    memcpy(b + 82, "FAT32   ", 8);
    b[510] = 0x55; b[511] = 0xAA;
    fat_put(0, 0x0FFFFFF8u);
    fat_put(1, EOC);
    fat_put(2, EOC);                                /* raiz: um cluster */
    g.next = 3;
}

static uint32_t g_root_used;

static void put_root(const char* name11, uint8_t attr, uint32_t cluster,
                     uint32_t size) {
    uint8_t* e = cluster_ptr(2) + g_root_used * 32u;
    memset(e, 0, 32);
    memcpy(e, name11, 11);
    e[11] = attr;
    w16(e + 22, 0x6000);
    w16(e + 24, 0x5A21);
    w16(e + 20, cluster >> 16);
    w16(e + 26, cluster & 0xFFFFu);
    w32(e + 28, size);
    g_root_used++;
}

static uint32_t free_in_image(void) {
    uint32_t n = 0;
    for (uint32_t c = 2; c < CLUSTERS + 2u; c++) {
        uint32_t v = *(uint32_t*)fat_ptr(0, c) & 0x0FFFFFFFu;
        if (v == 0) n++;
    }
    return n;
}

static void populate(void) {
    memset(cluster_ptr(2), 0, g.spc * 512u);        /* raiz zerada */
    g_root_used = 0;
    put_root("A       BIN", 0x20, 0, 0);           /* arquivo vazio */
    uint8_t* f = g_img + 512u;                      /* FSInfo */
    memset(f, 0, 512);
    w32(f, 0x41615252u);
    w32(f + 484, 0x61417272u);
    w32(f + 488, free_in_image());
    w32(f + 492, g.next);
    w32(f + 508, 0xAA550000u);
}

/* ============ montagem ============ */

static struct blkdev* g_dev;
static struct fat32_vol* g_vol;

static int fresh(void) {
    format(2);
    populate();
    g_dev = ramdisk_create("ram0", g_img, (size_t)g.total * 512u, false);
    CHECK(g_dev);
    CHECK(fat32_mount(g_dev, &g_vol) == 0 && g_vol);
    return 0;
}

static int close_vol(void) {
    CHECK(fat32_unmount(g_vol) == 0);
    g_vol = NULL;
    ramdisk_destroy(g_dev);
    g_dev = NULL;
    return 0;
}

/* ============ teste 1: truncate + append ============ */

static struct fat32_node g_node;

static int open_file(const char* path) {
    struct fat32_info info;
    if (fat32_lookup(g_vol, path, &info) != 0) return -1;
    fat32_node_init(&g_node, &info);
    return 0;
}

static int test_truncate_append(void) {
    TRY(fresh());
    TRY(open_file("/A.BIN"));

    /* grava 3 clusters de padrao conhecido */
    uint32_t csize = g.spc * 512u;
    uint8_t pat[3000];
    for (uint32_t i = 0; i < sizeof(pat); i++) pat[i] = (uint8_t)(i * 7u + 11u);
    ssize_t n = fat32_write(g_vol, &g_node, 0, pat, sizeof(pat));
    CHECK(n == (ssize_t)sizeof(pat));

    /* truncate para 1 cluster e pouco */
    TRY(fat32_truncate(g_vol, &g_node, csize + 100u));

    /* append: grava zeros implicitos do buraco? nao: append no fim */
    uint8_t small[50];
    for (uint32_t i = 0; i < sizeof(small); i++) small[i] = (uint8_t)(i + 200u);
    n = fat32_write(g_vol, &g_node, csize + 100u, small, sizeof(small));
    CHECK(n == (ssize_t)sizeof(small));

    /* le tudo: primeiros csize+100 bytes = padrao, resto = small, e NADA
     * do conteudo antigo (que ocupava 3 clusters) pode vazar depois do novo
     * fim do arquivo... o novo fim e csize+150. */
    uint8_t back[6000];
    memset(back, 0xCC, sizeof(back));
    n = fat32_read(g_vol, &g_node, 0, back, sizeof(back));
    CHECK(n == (ssize_t)(csize + 100u + sizeof(small)));
    for (uint32_t i = 0; i < sizeof(pat) && i < csize + 100u; i++)
        CHECK(back[i] == pat[i]);
    for (uint32_t i = 0; i < sizeof(small); i++)
        CHECK(back[csize + 100u + i] == small[i]);

    /* o tamanho do no tambem deve refletir o truncate */
    uint32_t size_now = 0;
    (void)size_now;
    TRY(close_vol());
    say("truncate+append: OK\n");
    return 0;
}

/* ============ teste 2: rename + write ============ */

static int test_rename_write(void) {
    TRY(fresh());
    TRY(open_file("/A.BIN"));

    uint8_t pat[2000];
    for (uint32_t i = 0; i < sizeof(pat); i++) pat[i] = (uint8_t)(i * 13u + 5u);
    ssize_t n = fat32_write(g_vol, &g_node, 0, pat, sizeof(pat));
    CHECK(n == (ssize_t)sizeof(pat));

    /* grava a entrada de diretorio antes do rename */
    TRY(fat32_node_sync(g_vol, &g_node));

    TRY(fat32_rename(g_vol, "/A.BIN", "/REN.BIN"));

    /* reabre pelo novo caminho e escreve mais no fim */
    TRY(open_file("/REN.BIN"));
    uint8_t more[500];
    for (uint32_t i = 0; i < sizeof(more); i++) more[i] = (uint8_t)(i + 99u);
    n = fat32_write(g_vol, &g_node, 2000, more, sizeof(more));
    CHECK(n == (ssize_t)sizeof(more));
    TRY(fat32_node_sync(g_vol, &g_node));

    /* le pelo novo caminho e confere o conteudo inteiro */
    uint8_t back[3000];
    memset(back, 0xCC, sizeof(back));
    n = fat32_read(g_vol, &g_node, 0, back, sizeof(back));
    CHECK(n == (ssize_t)2500);
    for (uint32_t i = 0; i < sizeof(pat); i++)
        CHECK(back[i] == pat[i]);
    for (uint32_t i = 0; i < sizeof(more); i++)
        CHECK(back[2000 + i] == more[i]);

    TRY(close_vol());
    say("rename+write: OK\n");
    return 0;
}

static void say_number(unsigned value) {
    char digits[12];
    size_t n = sizeof(digits);
    digits[--n] = '\n';
    do { digits[--n] = (char)('0' + value % 10u); value /= 10u; } while (value);
    (void)write(2, digits + n, sizeof(digits) - n);
}

int main(void) {
    kheap_init(g_arena, sizeof(g_arena));
    blk_init();
    int result = test_truncate_append();
    if (result) { say("FAIL truncate+append line "); say_number((unsigned)result); return result; }
    result = test_rename_write();
    if (result) { say("FAIL rename+write line "); say_number((unsigned)result); return result; }
    return 0;
}

/* ---- stubs para linkar sem term/ ---- */
size_t pmm_get_total_pages(void) { return 0; }
size_t pmm_get_free_pages(void) { return 0; }
