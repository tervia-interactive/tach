/*
 * proc/scheduler.h - Scheduler (runqueues, context switch)
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */
#ifndef _PROC_SCHEDULER_H
#define _PROC_SCHEDULER_H

#include <kernel/types.h>
#include <proc/process.h>

#define MAX_RUNQUEUES 4
#define SCHEDULER_QUANTUM_MS 10

void scheduler_init(void);
void scheduler_init_cpu(uint32_t cpu_id);
/* Returns 0 on success (or if already queued), -ENOMEM if the run queue
 * cannot grow, -EINVAL for a NULL process. */
int scheduler_add(struct process* proc);
void scheduler_remove(struct process* proc);
struct process* scheduler_pick_next(void);
void scheduler_yield(void);
void scheduler_tick(void);
void scheduler_finish_switch(void);
void scheduler_context_switch(struct process* from, struct process* to);
void scheduler_block_current(void* reason);
void scheduler_wake(struct process* proc);
/* Priority (-20 highest .. 19 lowest) with aging in the picker. */
int scheduler_set_nice(struct process* proc, int nice);
int scheduler_get_nice(struct process* proc);
uint64_t scheduler_ticks(void);

#endif /* _PROC_SCHEDULER_H */
