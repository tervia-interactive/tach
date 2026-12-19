/* Host test: estresse aleatorio de escrita FAT32 (src/fs/fat32.c).
 *
 * Formata uma imagem FAT32 (65600 clusters), monta e executa 300 operacoes
 * aleatorias contra um modelo em memoria (shadow model): create/write/
 * truncate/rename/unlink. Depois:
 *   1. verifica cada arquivo vivo byte a byte AINDA MONTADO;
 *   2. confere os invariantes nos bytes da imagem: FAT1 == FAT2, cadeias
 *      sem ciclo e sem cluster compartilhado, tamanho de cadeia ==
 *      ceil(size/cluster) e FSInfo.free_count == varredura da FAT;
 *   3. desmonta, REMONTA e verifica tudo de novo (nada pode depender de
 *      cache em memoria).
 *
 * Reproduz os dois bugs historicos (truncate+append vazando conteudo antigo,
 * rename+write perdendo conteudo) com alta probabilidade. Os testes
 * direcionados deles estao em fat32_bug_repro.c.
 * Retorna __LINE__ da primeira checagem que falhar.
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
size_t pmm_get_total_pages(void) { return 0; }
size_t pmm_get_free_pages(void) { return 0; }

static void say(const char* text) { (void)write(2, text, strlen(text)); }
static void say_number(unsigned value) {
    char digits[12];
    size_t n = sizeof(digits);
    digits[--n] = '\n';
    do { digits[--n] = (char)('0' + value % 10u); value /= 10u; } while (value);
    (void)write(2, digits + n, sizeof(digits) - n);
}

/* ============================================================ formatador */

#define IMG_BYTES   (72u << 20)
#define CLUSTERS    65600u
#define EOC         0x0FFFFFFFu
#define RESERVED    32u
#define MAX_FILES   64u
#define OPS         300u
#define FILE_MAX    65536u

static uint8_t g_img[IMG_BYTES] __attribute__((aligned(16)));
static uint8_t g_scratch[FILE_MAX];
static struct { uint32_t spc, fat_sectors, total, data_start, next; } g;

static void w16(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void w32(uint8_t* p, uint32_t v) { w16(p, v); w16(p + 2, v >> 16); }
static uint32_t r32(const uint8_t* p) {
    return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 |
           (uint32_t)p[3] << 24;
}

static uint8_t* fat_ptr(uint32_t copy, uint32_t cluster) {
    return g_img + ((size_t)RESERVED + (size_t)copy * g.fat_sectors) * 512u +
           (size_t)cluster * 4u;
}
static uint32_t fat_get(uint32_t copy, uint32_t cluster) {
    return r32(fat_ptr(copy, cluster)) & 0x0FFFFFFFu;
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
           (size_t)CLUSTERS * spc * 512u);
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
    w16(b + 48, 1);
    w16(b + 50, 6);
    b[66] = 0x29;
    memcpy(b + 71, "TACHVOL    ", 11);
    memcpy(b + 82, "FAT32   ", 8);
    b[510] = 0x55; b[511] = 0xAA;
    w32(fat_ptr(0, 0), 0x0FFFFFF8u);
    w32(fat_ptr(1, 0), 0x0FFFFFF8u);
    w32(fat_ptr(0, 1), EOC);
    w32(fat_ptr(1, 1), EOC);
    w32(fat_ptr(0, 2), EOC);                        /* raiz: um cluster */
    w32(fat_ptr(1, 2), EOC);
}

static uint32_t free_in_image(void) {
    uint32_t n = 0;
    for (uint32_t c = 2; c < CLUSTERS + 2u; c++)
        if (fat_get(0, c) == 0) n++;
    return n;
}

static void format_clean(void) {
    format(2);
    memset(cluster_ptr(2), 0, g.spc * 512u);        /* raiz zerada */
    uint8_t* f = g_img + 512u;                      /* FSInfo */
    memset(f, 0, 512);
    w32(f, 0x41615252u);
    w32(f + 484, 0x61417272u);
    w32(f + 488, free_in_image());
    w32(f + 492, 3u);
    w32(f + 508, 0xAA550000u);
}

/* ================================================== modelo em memoria */

struct shadow_file {
    bool used;
    char name[16];                                  /* 8.3: FNNNNNNN.BIN */
    uint8_t data[FILE_MAX];
    uint32_t size;
};

static struct shadow_file g_files[MAX_FILES];
static uint32_t g_used;

static uint32_t rng_state = 0x12345678u;
static uint32_t rng(void) {
    rng_state = rng_state * 1103515245u + 12345u;
    return (rng_state >> 16) & 0x7FFFu;
}

static bool str_eq(const char* a, const char* b) {
    while (*a && *a == *b) { a++; b++; }
    return *a == *b;
}

static struct shadow_file* shadow_find(const char* name) {
    for (uint32_t i = 0; i < g_used; i++)
        if (g_files[i].used && str_eq(g_files[i].name, name))
            return &g_files[i];
    return NULL;
}

static void gen_name(char* out, uint32_t id) {
    out[0] = 'F';
    for (int i = 6; i >= 0; i--) { out[1 + i] = '0' + (char)(id % 10u); id /= 10u; }
    memcpy(out + 8, ".BIN", 4);
    out[12] = '\0';
}

/* ============================================================ montagem */

static struct blkdev* g_dev;
static struct fat32_vol* g_vol;

static int open_vol(void) {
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

/* Le o arquivo inteiro pelo driver e compara com o modelo. */
static int verify_file(struct shadow_file* f) {
    struct fat32_info info;
    CHECK(fat32_lookup(g_vol, f->name, &info) == 0);
    CHECK(info.size == f->size);
    if (f->size == 0) return 0;
    struct fat32_node node;
    fat32_node_init(&node, &info);
    ssize_t n = fat32_read(g_vol, &node, 0, g_scratch, f->size);
    CHECK(n == (ssize_t)f->size);
    for (uint32_t i = 0; i < f->size; i++)
        if (g_scratch[i] != f->data[i]) return __LINE__;
    return 0;
}

/* ============================================ invariantes nos bytes */

static uint8_t g_seen[CLUSTERS + 2u];

/* Entradas 8.3 que cabem no unico cluster da raiz (spc setores). */
static uint32_t vol_entries_root(void) {
    return (g.spc * 512u) / 32u;
}

/* Varre o diretorio raiz inteiro (cadeia de clusters) nos bytes da imagem e
 * devolve first_cluster + size da entrada 8.3 com esse nome exato (nao-LFN:
 * nomes gerados sao 8.3 puros). 0 = nao achou. */
static int root_find(const char* name, uint32_t* first, uint32_t* size) {
    uint32_t c = 2;                                  /* raiz comeca no 2 */
    for (uint32_t guard = 0; guard < CLUSTERS && c >= 2u && c < CLUSTERS + 2u; guard++) {
        uint8_t* root = cluster_ptr(c);
        for (uint32_t i = 0; i < vol_entries_root(); i++) {
            const uint8_t* e = root + i * 32u;
            if (e[0] == 0x00 || e[0] == 0xE5) continue;
            if (e[11] == 0x0Fu) continue;            /* LFN */
            char disk[13];
            memcpy(disk, e, 11);
            disk[11] = '\0';
            char want[12];
            size_t n = strlen(name);
            if (n > 12) return 0;
            size_t dot = 0;
            while (dot < n && name[dot] != '.') dot++;
            memset(want, ' ', 11);
            if (dot) memcpy(want, name, dot);
            if (n - dot - 1u > 0) memcpy(want + 8, name + dot + 1, n - dot - 1u);
            want[11] = '\0';
            if (memcmp(disk, want, 11) != 0) continue;
            *first = (uint32_t)e[26] | (uint32_t)e[27] << 8 |
                     (uint32_t)e[20] << 16 | (uint32_t)e[21] << 24;
            *size = r32(e + 28);
            return 1;
        }
        uint32_t next = fat_get(0, c);
        if (next >= 0x0FFFFFF8u) return 0;           /* fim da raiz */
        c = next;
    }
    return 0;
}

static int check_invariants(void) {
    memset(g_seen, 0, sizeof(g_seen));
    g_seen[0] = g_seen[1] = 1;
    g_seen[2] = 1;                                  /* raiz */

    for (uint32_t i = 0; i < g_used; i++) {
        if (!g_files[i].used || g_files[i].size == 0) continue;
        uint32_t first, size;
        if (!root_find(g_files[i].name, &first, &size)) return __LINE__;
        if (size != g_files[i].size) return __LINE__;
        uint32_t c = first;
        uint32_t expect = (g_files[i].size + g.spc * 512u - 1u) / (g.spc * 512u);
        uint32_t walked = 0;
        for (;;) {
            if (!(c >= 2u && c < CLUSTERS + 2u)) {
                say("bad chain cluster for ");
                say(g_files[i].name);
                say_number(c);
            }
            CHECK(c >= 2u && c < CLUSTERS + 2u);
            CHECK(!g_seen[c]);                       /* cluster compartilhado */
            g_seen[c] = 1;
            walked++;
            if (walked > expect) return __LINE__;    /* cadeia longa demais */
            uint32_t next = fat_get(0, c);
            if (next >= 0x0FFFFFF8u) break;
            c = next;
        }
        CHECK(walked == expect);
    }

    for (uint32_t c = 0; c < CLUSTERS + 2u; c++)    /* FAT1 == FAT2 */
        if (fat_get(0, c) != fat_get(1, c)) return __LINE__;

    const uint8_t* f = g_img + 512u;                /* FSInfo */
    uint32_t claimed = r32(f + 488);
    if (claimed != 0xFFFFFFFFu) {
        uint32_t actual = 0;
        for (uint32_t c = 2; c < CLUSTERS + 2u; c++)
            if (fat_get(0, c) == 0) actual++;
        if (claimed != actual) return __LINE__;
    }
    return 0;
}

/* ====================================================== operacoes */

static struct fat32_node g_node;

static int op_create(void) {
    if (g_used >= MAX_FILES) return 0;
    char name[16];
    gen_name(name, 1000u + g_used);
    if (shadow_find(name)) return 0;
    struct fat32_info created;
    CHECK(fat32_create(g_vol, name, &created) == 0);
    struct shadow_file* f = &g_files[g_used++];
    f->used = true;
    strcpy(f->name, name);
    f->size = 0;
    return 0;
}

static int op_write(void) {
    if (!g_used) return 0;
    uint32_t pick = rng() % g_used;
    struct shadow_file* f = &g_files[pick];
    if (!f->used || f->size >= FILE_MAX - 8192u) return 0;
    struct fat32_info info;
    if (fat32_lookup(g_vol, f->name, &info) != 0) return __LINE__;
    fat32_node_init(&g_node, &info);
    uint32_t offset = rng() % (f->size + 1u);
    uint32_t count = 1u + rng() % 8192u;
    if (offset + count > FILE_MAX) count = FILE_MAX - offset;
    if (!count) return 0;
    for (uint32_t i = 0; i < count; i++)
        g_scratch[i] = (uint8_t)(rng() & 0xFFu);
    ssize_t n = fat32_write(g_vol, &g_node, offset, g_scratch, count);
    CHECK(n == (ssize_t)count);
    if (offset > f->size)                           /* buraco = zeros */
        memset(f->data + f->size, 0, offset - f->size);
    memcpy(f->data + offset, g_scratch, count);
    if (offset + count > f->size) f->size = offset + count;
    TRY(fat32_node_sync(g_vol, &g_node));
    return 0;
}

static int op_truncate(void) {
    if (!g_used) return 0;
    uint32_t pick = rng() % g_used;
    struct shadow_file* f = &g_files[pick];
    if (!f->used) return 0;
    struct fat32_info info;
    if (fat32_lookup(g_vol, f->name, &info) != 0) return __LINE__;
    fat32_node_init(&g_node, &info);
    uint32_t new_size = rng() % (f->size + 1u);
    TRY(fat32_truncate(g_vol, &g_node, new_size));
    TRY(fat32_node_sync(g_vol, &g_node));
    f->size = new_size;
    return 0;
}

static int op_rename(void) {
    if (!g_used) return 0;
    uint32_t pick = rng() % g_used;
    struct shadow_file* f = &g_files[pick];
    if (!f->used) return 0;
    char new_name[16];
    gen_name(new_name, 2000u + rng() % MAX_FILES);
    if (shadow_find(new_name)) return 0;            /* destino ocupado */
    TRY(fat32_rename(g_vol, f->name, new_name));
    strcpy(f->name, new_name);
    return 0;
}

static int op_unlink(void) {
    if (!g_used) return 0;
    uint32_t pick = rng() % g_used;
    struct shadow_file* f = &g_files[pick];
    if (!f->used) return 0;
    TRY(fat32_unlink(g_vol, f->name));
    f->used = false;
    return 0;
}

/* ============================================================ main */

int main(void) {
    kheap_init(g_arena, sizeof(g_arena));
    blk_init();

    format_clean();
    TRY(open_vol());

    for (uint32_t op = 0; op < OPS; op++) {
        uint32_t kind = rng() % 100u;
        int result;
        if (kind < 20u) result = op_create();
        else if (kind < 50u) result = op_write();
        else if (kind < 65u) result = op_truncate();
        else if (kind < 80u) result = op_rename();
        else result = op_unlink();
        if (result) {
            say("stress op failed line ");
            say_number((unsigned)result);
            return result;
        }
        /* verificacao incremental via API do driver: os bytes da imagem
         * ainda nao refletem o cache sujo do bcache, entao o isolamento da
         * operacao que corrompe e feito por conteudo (verify_file). */
        {
            int vresult;
            for (uint32_t i = 0; i < g_used; i++) {
                if (!g_files[i].used) continue;
                vresult = verify_file(&g_files[i]);
                if (vresult) {
                    say("content broke for ");
                    say(g_files[i].name);
                    say(" after op #");
                    say_number(op);
                    say(" line ");
                    say_number((unsigned)vresult);
                    return vresult;
                }
            }
        }
    }

    for (uint32_t i = 0; i < g_used; i++) {         /* ainda montado */
        if (!g_files[i].used) continue;
        int result = verify_file(&g_files[i]);
        if (result) {
            say("verify (mounted) failed line ");
            say_number((unsigned)result);
            return result;
        }
    }
    TRY(close_vol());                               /* persiste os bytes */
    TRY(check_invariants());                         /* FAT1==FAT2 etc. */
    TRY(open_vol());                                /* remonta: sem cache */
    for (uint32_t i = 0; i < g_used; i++) {
        if (!g_files[i].used) continue;
        int result = verify_file(&g_files[i]);
        if (result) {
            say("verify (remounted) failed line ");
            say_number((unsigned)result);
            return result;
        }
    }
    TRY(check_invariants());
    TRY(close_vol());

    say("fat32 stress: 300 ops OK\n");
    return 0;
}
