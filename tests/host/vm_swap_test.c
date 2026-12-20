/*
 * tests/host/vm_swap_test.c - guard pages, COW on fork e swap e2e.
 *
 * Mocks: mesmo formato de vmm_fault_test.c (PMM + paging falsos), mais
 * um blkdev de swap em memoria (ram) para exercitar o reclaim:
 *   1. guard page: mapeada nao-presente; vmm_handle_fault recusa o
 *      acesso em cima dela mesmo quando o stack quer crescer para la;
 *   2. COW: vmm_clone_context marca WRITABLE->COW, write do "filho"
 *      separa as paginas, o pai mantem o original;
 *   3. swap: PMM esgotado -> vmm_map_allocated reclama uma pagina para
 *      o swap (swap-out + unmap), o fault seguinte traz o conteudo de
 *      volta intacto (swap-in), byte a byte.
 * Retorna __LINE__ da primeira falha, 0 se tudo passa.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <hal/paging.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <mm/kheap.h>
#include <mm/swap.h>
#include <proc/process.h>
#include <drivers/block/blk.h>

#define CHECK(expression) do { if (!(expression)) return __LINE__; } while (0)
#define MOCK_FRAMES 8

static uint8_t g_frames[MOCK_FRAMES][PAGE_SIZE]
    __attribute__((aligned(PAGE_SIZE)));
static bool g_frame_used[MOCK_FRAMES];
static uint16_t g_frame_refs[MOCK_FRAMES];
static uintptr_t g_dummy_root;
static struct process g_process;

phys_addr_t pmm_alloc_frame(void) {
    for (size_t i = 0; i < MOCK_FRAMES; i++) {
        if (g_frame_used[i]) continue;
        g_frame_used[i] = true;
        g_frame_refs[i] = 1;
        return (phys_addr_t)(uintptr_t)g_frames[i];
    }
    return 0;
}

bool pmm_retain_frame(phys_addr_t frame) {
    for (size_t i = 0; i < MOCK_FRAMES; i++) {
        if (frame != (phys_addr_t)(uintptr_t)g_frames[i] ||
            !g_frame_used[i]) continue;
        g_frame_refs[i]++;
        return true;
    }
    return false;
}

void pmm_free_frame(phys_addr_t frame) {
    for (size_t i = 0; i < MOCK_FRAMES; i++)
        if (frame == (phys_addr_t)(uintptr_t)g_frames[i] &&
            g_frame_used[i] && g_frame_refs[i] && --g_frame_refs[i] == 0)
            g_frame_used[i] = false;
}

size_t pmm_frame_refcount(phys_addr_t frame) {
    for (size_t i = 0; i < MOCK_FRAMES; i++)
        if (frame == (phys_addr_t)(uintptr_t)g_frames[i])
            return g_frame_refs[i];
    return 0;
}

/* PMM de paginas (kheap) */
static uint8_t g_pmm_pages[128 * 1024] __attribute__((aligned(PAGE_SIZE)));
static bool g_pmm_pages_used;
void* pmm_alloc_pages(size_t count) {
    if (g_pmm_pages_used || count * PAGE_SIZE > sizeof(g_pmm_pages))
        return NULL;
    g_pmm_pages_used = true;
    return g_pmm_pages;
}
void pmm_free_pages(void* pages, size_t count) {
    (void)count;
    if (pages == g_pmm_pages) g_pmm_pages_used = false;
}

int arch_paging_init(void) { return 0; }
void* arch_paging_kernel_root(void) { return &g_dummy_root; }
void* arch_paging_create_root(void) {
    phys_addr_t frame = pmm_alloc_frame();
    return (void*)(uintptr_t)frame;
}
void arch_paging_destroy_root(void* root) {
    pmm_free_frame((phys_addr_t)(uintptr_t)root);
}
void arch_paging_switch(void* root) { (void)root; }
int arch_paging_map(void* root, uintptr_t virtual_address,
                    phys_addr_t physical_address, uint32_t flags) {
    (void)root; (void)virtual_address; (void)physical_address; (void)flags;
    return 0;
}
int arch_paging_unmap(void* root, uintptr_t virtual_address) {
    (void)root; (void)virtual_address;
    return 0;
}
struct process* process_get_current(void) { return &g_process; }
uint32_t hal_smp_current_cpu(void) { return 0; }

/* ---- swap device: ram blkdev ---- */

static uint8_t g_swap_disk[64 * 1024];      /* 16 slots de 4 KiB */
static struct blkdev g_swap_dev;

static int swap_dev_read(struct blkdev* dev, uint64_t lba, uint32_t count,
                         void* buffer) {
    (void)dev;
    size_t offset = (size_t)(lba * 512);
    size_t bytes = (size_t)count * 512;
    if (offset + bytes > sizeof(g_swap_disk)) return -EIO;
    memcpy(buffer, g_swap_disk + offset, bytes);
    return 0;
}
static int swap_dev_write(struct blkdev* dev, uint64_t lba, uint32_t count,
                          const void* buffer) {
    (void)dev;
    size_t offset = (size_t)(lba * 512);
    size_t bytes = (size_t)count * 512;
    if (offset + bytes > sizeof(g_swap_disk)) return -EIO;
    memcpy(g_swap_disk + offset, buffer, bytes);
    return 0;
}
static const struct blkdev_ops g_swap_ops = {
    .read = swap_dev_read,
    .write = swap_dev_write,
};

int main(void) {
    memset(g_frame_used, 0, sizeof(g_frame_used));
    memset(g_frame_refs, 0, sizeof(g_frame_refs));
    memset(&g_process, 0, sizeof(g_process));
    memset(g_swap_disk, 0, sizeof(g_swap_disk));
    kheap_init(g_pmm_pages, sizeof(g_pmm_pages));
    vmm_init();

    struct vmm_context* context = vmm_create_context();
    CHECK(context != NULL);
    g_process.mm = context;
    g_process.user_mode = true;
    g_process.user_stack_top = PROCESS_USER_STACK_TOP;
    g_process.user_stack_bottom = PROCESS_USER_STACK_TOP - PAGE_SIZE;
    g_process.brk_start = 0x20000000u;
    g_process.brk_end = g_process.brk_start + 4 * PAGE_SIZE;

    /* 1. guard page abaixo do stack: mapeada nao-presente. */
    uintptr_t stack_page = g_process.user_stack_bottom;   /* ja mapeada? */
    CHECK(vmm_map_allocated(context, (void*)stack_page,
                            VMM_USER | VMM_WRITABLE, NULL) == 0);
    g_process.user_stack_bottom = stack_page;
    uintptr_t guard = stack_page - PAGE_SIZE;
    CHECK(vmm_map_guard_page(context, (void*)guard) == 0);
    CHECK(vmm_is_guard_page(context, (void*)guard));
    /* fault no guard: recusado (overflow real), nunca satisfeito. */
    CHECK(vmm_handle_fault(guard + 8, 1) == -EACCES);
    CHECK(vmm_resolve(context, (void*)guard) == 0);   /* sem PTE real */

    /* heap pages com conteudo conhecido para o COW + swap. */
    uintptr_t heap_page = g_process.brk_start;
    CHECK(vmm_handle_fault(heap_page + 16, 1) == 0);
    const char payload[] = "tach-swap-payload";
    CHECK(vmm_copy_to_user(context, (void*)(heap_page + 16), payload,
                           sizeof(payload)) == 0);

    /* 2. COW: clone marca as paginas owned+WRITABLE como COW. */
    struct vmm_context* clone = vmm_clone_context(context);
    CHECK(clone != NULL);
    CHECK((vmm_get_flags(context, (void*)heap_page) & VMM_COW) != 0);
    phys_addr_t parent_phys = vmm_resolve(context, (void*)heap_page)
                              & ~(phys_addr_t)(PAGE_SIZE - 1);
    phys_addr_t child_phys = vmm_resolve(clone, (void*)heap_page)
                             & ~(phys_addr_t)(PAGE_SIZE - 1);
    CHECK(parent_phys == child_phys);
    CHECK(pmm_frame_refcount(parent_phys) == 2);

    /* filho escreve: pagina separada, pai intocado. */
    g_process.mm = clone;
    const char child_payload[] = "child-copy-on-write";
    CHECK(vmm_copy_to_user(clone, (void*)(heap_page + 16),
                           child_payload, sizeof(child_payload)) == 0);
    {
        phys_addr_t now = vmm_resolve(clone, (void*)heap_page)
                           & ~(phys_addr_t)(PAGE_SIZE - 1);
        CHECK(now != parent_phys);
    }
    char parent_view[sizeof(payload)];
    CHECK(vmm_copy_from_user(parent_view, context,
                             (void*)(heap_page + 16),
                             sizeof(parent_view)) == 0);
    CHECK(memcmp(parent_view, payload, sizeof(payload)) == 0);
    g_process.mm = context;
    vmm_destroy_context(clone);

    /* 3. swap: registra o blkdev e esgota o PMM. */
    /* pagina anonima do pool do VMM (vmm_alloc_page: WRITABLE, owned),
     * com conteudo conhecido — e' ela que deve ser reclamada. */
    void* pooled = vmm_alloc_page(context, VMM_USER | VMM_WRITABLE);
    CHECK(pooled != NULL);
    const char pooled_data[] = "vmm-pool-swap";
    CHECK(vmm_copy_to_user(context, pooled, pooled_data,
                           sizeof(pooled_data)) == 0);
    memset(&g_swap_dev, 0, sizeof(g_swap_dev));
    strcpy(g_swap_dev.name, "swp0");
    g_swap_dev.sectors = sizeof(g_swap_disk) / 512;
    g_swap_dev.ops = &g_swap_ops;
    blk_init();
    CHECK(swap_register(&g_swap_dev) == 0);
    CHECK(swap_available());

    /* quebra o COW do pai: depois do teste do filho, a pagina do pai
     * ainda esta marcada COW (compartilhada com nada — o clone foi
     * destruido). Uma escrita a separa de volta para WRITABLE. */
    {
        const char again[] = "tach-swap-payload";
        CHECK(vmm_copy_to_user(context, (void*)(heap_page + 16), again,
                               sizeof(again)) == 0);
        uint32_t flags = vmm_get_flags(context, (void*)heap_page);
        CHECK((flags & VMM_WRITABLE) != 0);
        CHECK((flags & VMM_COW) == 0);
    }

    /* esgota o PMM de verdade: aloca e SEGURA cada frame (o loop com
     * pmm_free_frame os devolveria ao pool do mock e a memoria nao
     * acabaria de fato). */
    {
        static phys_addr_t held[MOCK_FRAMES];
        size_t held_count = 0;
        for (;;) {
            phys_addr_t f = pmm_alloc_frame();
            if (!f) break;
            held[held_count++] = f;   /* nunca liberado: PMM seco */
        }
        (void)held; (void)held_count;
    }
    uintptr_t fresh = 0x30000000u;
    CHECK(vmm_map_allocated(context, (void*)fresh, VMM_USER | VMM_WRITABLE,
                            NULL) == 0);
    CHECK(swap_used_slots() > 0);               /* algo foi reclamado */

    /* o fault traz o conteudo de volta byte a byte. */
    char pooled_back[sizeof(pooled_data)];
    CHECK(vmm_copy_from_user(pooled_back, context, pooled,
                             sizeof(pooled_back)) == 0);
    CHECK(memcmp(pooled_back, pooled_data, sizeof(pooled_data)) == 0);

    vmm_destroy_context(context);
    return 0;
}
