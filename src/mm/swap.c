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
    return vmm_map(ctx, virt, 0, VMM_USER);
}

bool vmm_is_guard_page(struct vmm_context* ctx, void* virt) {
    if (!ctx || !virt) return false;
    uint32_t flags = vmm_get_flags(ctx, virt);
    return flags != 0 && !(flags & VMM_PRESENT);
}

size_t swap_used_slots(void) { return g_swap.used; }
size_t swap_total_slots(void) { return g_swap.slots; }
uint64_t swap_out_count(void) { return g_swap.swap_out_count; }
uint64_t swap_in_count(void) { return g_swap.swap_in_count; }
