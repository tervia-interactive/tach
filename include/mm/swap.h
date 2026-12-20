/*
 * mm/swap.h - Swap device API and guard-page helpers (mm/swap.c)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _MM_SWAP_H
#define _MM_SWAP_H

#include <kernel/types.h>
#include <drivers/block/blk.h>

struct vmm_context;

int swap_register(struct blkdev* dev);
void swap_unregister(void);
bool swap_available(void);
size_t swap_used_slots(void);
size_t swap_total_slots(void);
uint64_t swap_out_count(void);
uint64_t swap_in_count(void);

/* Guard pages: user pages mapped not-present on purpose. */
int vmm_map_guard_page(struct vmm_context* ctx, void* virt);
bool vmm_is_guard_page(struct vmm_context* ctx, void* virt);

/* Reclaim: swap-out de uma pagina anonima do contexto quando o PMM
 * esgota; devolve o slot do swap (ou -1). O par (vaddr -> slot) fica
 * rastreado para o fault handler trazer o conteudo de volta. */
int swap_reclaim_page(struct vmm_context* ctx);
int swap_track(uintptr_t vaddr, int slot);
int swap_find_tracked(uintptr_t vaddr);

#endif /* _MM_SWAP_H */
