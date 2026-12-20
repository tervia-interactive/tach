/*
 * mm/swap.c - Swap support and guard pages for the VM manager
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * Swap: pages are written to a swap device (a blkdev registered with
 * swap_register()) when physical memory is low, and faulted back in on
 * access. Guard pages are mapped as not-present user pages so any access
 * generates a fault (stack overflow protection).
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/klog.h>
#include <mm/vmm.h>
#include <mm/pmm.h>
#include <mm/kheap.h>
#include <mm/swap.h>
#include <drivers/block/blk.h>
#include <proc/process.h>

#define SWAP_MAX_SLOTS  4096

static struct {
    struct blkdev* dev;
    uint32_t slots;
    uint8_t* bitmap;
    uint32_t used;
    uint64_t swap_out_count;
    uint64_t swap_in_count;
} g_swap;

int swap_register(struct blkdev* dev) {
    if (!dev) return -EINVAL;
    uint64_t bytes = dev->sectors * 512;
    uint32_t slots = (uint32_t)(bytes / 4096);
    if (slots > SWAP_MAX_SLOTS) slots = SWAP_MAX_SLOTS;
    if (slots < 16) return -ENOSPC;
    g_swap.dev = dev;
    g_swap.slots = slots;
    g_swap.bitmap = kzalloc((slots + 7) / 8);
    if (!g_swap.bitmap) return -ENOMEM;
    g_swap.used = 0;
    return 0;
}

void swap_unregister(void) {
    if (g_swap.bitmap) kfree(g_swap.bitmap);
    memset(&g_swap, 0, sizeof(g_swap));
}

bool swap_available(void) { return g_swap.dev != NULL; }

static int swap_alloc(void) {
    for (uint32_t i = 0; i < g_swap.slots; i++) {
        if (!(g_swap.bitmap[i / 8] & (1u << (i % 8)))) {
            g_swap.bitmap[i / 8] |= (uint8_t)(1u << (i % 8));
            g_swap.used++;
            return (int)i;
        }
    }
    return -1;
}

static void swap_free(int slot) {
    if (slot < 0 || (uint32_t)slot >= g_swap.slots) return;
    g_swap.bitmap[slot / 8] &= (uint8_t)~(1u << (slot % 8));
    g_swap.used--;
}

int swap_out(phys_addr_t page) {
    if (!g_swap.dev) return -1;
    int slot = swap_alloc();
    if (slot < 0) return -1;
    uint64_t offset = (uint64_t)slot * 4096;
    int r = blk_write_bytes(g_swap.dev, offset, (const void*)(uintptr_t)page, 4096);
    if (r < 0) { swap_free(slot); return -1; }
    g_swap.swap_out_count++;
    return slot;
}

int swap_in(int slot, phys_addr_t page) {
    if (!g_swap.dev || slot < 0 || (uint32_t)slot >= g_swap.slots) return -EINVAL;
    uint64_t offset = (uint64_t)slot * 4096;
    int r = blk_read_bytes(g_swap.dev, offset, (void*)(uintptr_t)page, 4096);
    if (r < 0) return r;
    swap_free(slot);
    g_swap.swap_in_count++;
    return 0;
}

int vmm_map_guard_page(struct vmm_context* ctx, void* virt) {
    if (!ctx || !virt) return -EINVAL;
    /* Guard pages ficam NAO-presente: vmm_map sempre acrescenta
     * VMM_PRESENT, entao mapeamos com phys=0 e em seguida derrubamos o
     * PTE real; o slot do vmm continua registrado com flags sem
     * VMM_PRESENT (vmm_mark_guard) -> vmm_is_guard_page enxerga. */
    extern int vmm_mark_guard(struct vmm_context* ctx, void* virt);
    int result = vmm_map(ctx, virt, 0, VMM_USER);
    if (result < 0) return result;
    result = vmm_unmap(ctx, virt);
    if (result < 0) return result;
    return vmm_mark_guard(ctx, virt);
}

bool vmm_is_guard_page(struct vmm_context* ctx, void* virt) {
    if (!ctx || !virt) return false;
    uint32_t flags = vmm_get_flags(ctx, virt);
    return flags != 0 && !(flags & VMM_PRESENT);
}

/* ------------------------------------------------------------ reclaim */

/* Swap-out de uma pagina anonima do contexto: grava o conteudo no
 * dispositivo de swap e DESMAPEIA (a pagina volta por fault). O slot
 * e' registrado no lado do VMM: quem chama guarda (slot -> vaddr) e
 * vmm_handle_fault devolve via swap_in. Aqui so cuidamos do bloco. */
static int swap_out_page(struct vmm_context* ctx, uintptr_t page) {
    phys_addr_t phys = vmm_resolve(ctx, (void*)page);
    if (!phys) return -ENOENT;
    int slot = swap_out(phys & ~(phys_addr_t)(PAGE_SIZE - 1));
    if (slot < 0) return slot;
    (void)vmm_unmap(ctx, (void*)page);
    return slot;
}

/* Procura uma pagina candidata no contexto: owned, presente, gravavel,
 * fora do stack (o stack cresce para baixo e e' quente) — varredura
 * circular a partir do ultimo lugar visitado para nao penalizar
 * sempre a mesma pagina. */
static int g_reclaim_cursor;

int swap_reclaim_page(struct vmm_context* ctx) {
    if (!ctx || !g_swap.dev) return -1;
    struct process* owner = process_get_current();
    /* Regiao candidata: o heap anonimo (brk) do processo atual — o
     * stack e' quente. Se nao render nada, tenta o pool do VMM. */
    uintptr_t bases[2];
    size_t base_count = 0;
    if (owner && owner->mm == ctx && owner->brk_end > owner->brk_start)
        bases[base_count++] = owner->brk_start;
    bases[base_count++] = vmm_dynamic_base();
    for (size_t b = 0; b < base_count; b++) {
        for (int step = 0; step < 64; step++) {
            /* varredura circular: continua de onde a ultima reclamacao
             * parou, em vez de sempre penalizar as primeiras paginas */
            int attempt = (g_reclaim_cursor + step) & 63;
            uintptr_t page = bases[b] + (uintptr_t)attempt * PAGE_SIZE;
            uint32_t flags = vmm_get_flags(ctx, (void*)page);
            if (!(flags & VMM_PRESENT) || !(flags & VMM_WRITABLE)) continue;
            if (flags & VMM_COW) continue;             /* compartilhada */
            if (owner && owner->mm == ctx &&
                page >= owner->user_stack_top - PROCESS_USER_STACK_MAX &&
                page < owner->user_stack_top)
                continue;                              /* stack: quente */
            int slot = swap_out_page(ctx, page);
            if (slot >= 0) {
                if (swap_track(page, slot) < 0) {
                    /* sem slot de rastreio: desfaz o unmap trazendo o
                     * conteudo de volta (ou deixa a pagina desmapeada se
                     * o PMM nao tem frame — nunca mapeia um zero mudo). */
                    extern int swap_in(int slot, phys_addr_t page);
                    phys_addr_t back = pmm_alloc_frame();
                    if (back) {
                        (void)swap_in(slot, back);
                        (void)vmm_map(ctx, (void*)page, back,
                                      VMM_USER | VMM_WRITABLE);
                    }
                    return -1;
                }
                g_reclaim_cursor = (attempt + 1) & 63;
                return slot;
            }
        }
    }
    return -1;
}

/* Marca o par (vaddr -> slot) para o fault handler achar no re-fault.
 * Implementacao minima: mapa linear no heap, chaveado por vaddr. */
struct swap_slot_entry { uintptr_t vaddr; int slot; };
#define SWAP_TRACK_MAX 64
static struct swap_slot_entry g_swap_track[SWAP_TRACK_MAX];
static size_t g_swap_track_count;

int swap_track(uintptr_t vaddr, int slot) {
    for (size_t i = 0; i < g_swap_track_count; i++)
        if (g_swap_track[i].vaddr == vaddr) { g_swap_track[i].slot = slot; return 0; }
    if (g_swap_track_count >= SWAP_TRACK_MAX) return -ENOSPC;
    g_swap_track[g_swap_track_count].vaddr = vaddr;
    g_swap_track[g_swap_track_count].slot = slot;
    g_swap_track_count++;
    return 0;
}

int swap_find_tracked(uintptr_t vaddr) {
    for (size_t i = 0; i < g_swap_track_count; i++)
        if (g_swap_track[i].vaddr == vaddr) {
            int slot = g_swap_track[i].slot;
            g_swap_track[i] = g_swap_track[--g_swap_track_count];
            return slot;
        }
    return -1;
}

size_t swap_used_slots(void) { return g_swap.used; }
size_t swap_total_slots(void) { return g_swap.slots; }
uint64_t swap_out_count(void) { return g_swap.swap_out_count; }
uint64_t swap_in_count(void) { return g_swap.swap_in_count; }
