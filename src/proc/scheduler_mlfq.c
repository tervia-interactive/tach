/*
 * proc/scheduler_mlfq.c - Multi-level feedback queue scheduler
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 *
 * 4-level feedback queue: level 0 = highest priority (1 quantum),
 * level 3 = lowest (8 quanta). Priority boost every 500 ticks prevents
 * starvation. SMP load balancing migrates from longest to shortest queue.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/percpu.h>
#include <hal/smp.h>
#include <kernel/spinlock.h>
#include <mm/kheap.h>
#include <proc/scheduler.h>
#include <proc/process.h>

#define MLFQ_LEVELS          4
#define MLFQ_BOOST_TICKS    500
#define MLFQ_MIGRATE_TICKS  100

struct mlfq_entry {
    struct process* proc;
    struct mlfq_entry* next;
};

struct mlfq_level {
    struct mlfq_entry* head;
    struct mlfq_entry* tail;
    size_t count;
    uint32_t quantum;
};

struct mlfq_cpu {
    struct mlfq_level levels[MLFQ_LEVELS];
    spinlock_t lock;
    uint64_t last_boost;
    uint64_t last_migrate;
};

static struct mlfq_cpu g_mlfq[MAX_CPUS];
static bool g_mlfq_ready;

void mlfq_init(void) {
    if (g_mlfq_ready) return;
    for (uint32_t cpu = 0; cpu < MAX_CPUS; cpu++) {
        spinlock_init(&g_mlfq[cpu].lock);
        for (int l = 0; l < MLFQ_LEVELS; l++) {
            g_mlfq[cpu].levels[l].head = NULL;
            g_mlfq[cpu].levels[l].tail = NULL;
            g_mlfq[cpu].levels[l].count = 0;
            g_mlfq[cpu].levels[l].quantum = 1u << l;
        }
    }
    g_mlfq_ready = true;
}

static int mlfq_initial_level(int nice) {
    int level = (nice + 20) * MLFQ_LEVELS / 40;
    if (level < 0) level = 0;
    if (level >= MLFQ_LEVELS) level = MLFQ_LEVELS - 1;
    return level;
}

int mlfq_enqueue(uint32_t cpu, struct process* proc) {
    if (!g_mlfq_ready || cpu >= MAX_CPUS || !proc) return -EINVAL;
    struct mlfq_cpu* q = &g_mlfq[cpu];
    spinlock_lock(&q->lock);
    int level = mlfq_initial_level(proc->nice);
    struct mlfq_entry* e = kmalloc(sizeof(*e));
    if (!e) { spinlock_unlock(&q->lock); return -ENOMEM; }
    e->proc = proc;
    e->next = NULL;
    struct mlfq_level* lv = &q->levels[level];
    if (lv->tail) lv->tail->next = e;
    else lv->head = e;
    lv->tail = e;
    lv->count++;
    spinlock_unlock(&q->lock);
    return 0;
}

struct process* mlfq_dequeue(uint32_t cpu) {
    if (!g_mlfq_ready || cpu >= MAX_CPUS) return NULL;
    struct mlfq_cpu* q = &g_mlfq[cpu];
    spinlock_lock(&q->lock);
    for (int l = 0; l < MLFQ_LEVELS; l++) {
        struct mlfq_level* lv = &q->levels[l];
        if (!lv->head) continue;
        struct mlfq_entry* e = lv->head;
        lv->head = e->next;
        if (!lv->head) lv->tail = NULL;
        lv->count--;
        struct process* proc = e->proc;
        kfree(e);
        spinlock_unlock(&q->lock);
        return proc;
    }
    spinlock_unlock(&q->lock);
    return NULL;
}

int mlfq_demote(uint32_t cpu, struct process* proc) {
    if (!g_mlfq_ready || cpu >= MAX_CPUS || !proc) return -EINVAL;
    proc->nice += 40 / MLFQ_LEVELS / 2;
    if (proc->nice > 19) proc->nice = 19;
    return mlfq_enqueue(cpu, proc);
}

void mlfq_boost(uint64_t current_tick) {
    if (!g_mlfq_ready) return;
    for (uint32_t cpu = 0; cpu < MAX_CPUS; cpu++) {
        struct mlfq_cpu* q = &g_mlfq[cpu];
        if (current_tick - q->last_boost < MLFQ_BOOST_TICKS) continue;
        q->last_boost = current_tick;
        spinlock_lock(&q->lock);
        for (int l = 1; l < MLFQ_LEVELS; l++) {
            while (q->levels[l].head) {
                struct mlfq_entry* e = q->levels[l].head;
                q->levels[l].head = e->next;
                q->levels[l].count--;
                e->next = NULL;
                struct mlfq_level* lv = &q->levels[0];
                if (lv->tail) lv->tail->next = e;
                else lv->head = e;
                lv->tail = e;
                lv->count++;
            }
            q->levels[l].tail = NULL;
        }
        spinlock_unlock(&q->lock);
    }
}

void mlfq_balance(uint64_t current_tick) {
    if (!g_mlfq_ready) return;
    int cpus = hal_smp_cpu_count();
    if (cpus < 2) return;
    uint32_t longest = 0, shortest = 0;
    size_t max_count = 0, min_count = (size_t)-1;
    for (uint32_t cpu = 0; cpu < (uint32_t)cpus; cpu++) {
        size_t total = 0;
        for (int l = 0; l < MLFQ_LEVELS; l++)
            total += g_mlfq[cpu].levels[l].count;
        if (total > max_count) { max_count = total; longest = cpu; }
        if (total < min_count) { min_count = total; shortest = cpu; }
    }
    if (longest == shortest || max_count < 2) return;
    struct process* proc = mlfq_dequeue(longest);
    if (proc) (void)mlfq_enqueue(shortest, proc);
}

size_t mlfq_count(uint32_t cpu) {
    if (!g_mlfq_ready || cpu >= MAX_CPUS) return 0;
    size_t total = 0;
    for (int l = 0; l < MLFQ_LEVELS; l++)
        total += g_mlfq[cpu].levels[l].count;
    return total;
}

uint32_t mlfq_quantum(int level) {
    if (level < 0 || level >= MLFQ_LEVELS) return 1;
    return 1u << level;
}
