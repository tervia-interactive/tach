#include <kernel/errno.h>
#include <kernel/string.h>
#include <hal/irq.h>
#include <hal/smp.h>
#include <kernel/spinlock.h>
#include <kernel/percpu.h>
#include <mm/kheap.h>
#include <mm/pmm.h>
#include <mm/vmm.h>
#include <proc/scheduler.h>

/* Run queues start with a static seed array and grow on the heap, so a full
 * queue never silently drops a runnable process. */
#define RUNQUEUE_SEED 32

struct cpu_runqueue {
    spinlock_t lock;
    struct process** processes;
    size_t capacity;
    size_t count;
    size_t next;
    uintptr_t idle_stack;
};
static struct cpu_runqueue g_runqueues[MAX_CPUS];
static struct process* g_runqueue_seed[MAX_CPUS][RUNQUEUE_SEED];
static spinlock_t g_balance_lock;
/* Process each CPU just switched away from. Its on_cpu flag may only be
 * cleared once the *incoming* context is running, because until task_switch()
 * has saved the old stack pointer another CPU must not resume it. */
static struct process* volatile g_switched_from[MAX_CPUS];

#ifndef TACH_HOST_TEST
extern void task_switch(uintptr_t* old_stack, uintptr_t* new_stack);
#endif

void scheduler_finish_switch(void) {
    uint32_t cpu = hal_smp_current_cpu();
    struct process* prev = g_switched_from[cpu];
    if (!prev) return;
    g_switched_from[cpu] = NULL;
    __sync_synchronize();
    prev->on_cpu = false;
    /* A reaped process is freed only after it actually left the CPU. */
    if (prev->destroy_pending) process_destroy(prev);
}

void scheduler_init(void) {
    memset(g_runqueues, 0, sizeof(g_runqueues));
    spinlock_init(&g_balance_lock);
    for (size_t cpu = 0; cpu < MAX_CPUS; cpu++) {
        spinlock_init(&g_runqueues[cpu].lock);
        g_runqueues[cpu].processes = g_runqueue_seed[cpu];
        g_runqueues[cpu].capacity = RUNQUEUE_SEED;
    }
    process_init();
}

/* Caller holds queue->lock. Returns false only when the heap is exhausted. */
static bool runqueue_reserve(struct cpu_runqueue* queue, size_t needed) {
    if (needed <= queue->capacity) return true;
    size_t capacity = queue->capacity ? queue->capacity : RUNQUEUE_SEED;
    while (capacity < needed) {
        if (capacity > ((size_t)-1) / 2) return false;
        capacity *= 2;
    }
    struct process** grown = kmalloc(capacity * sizeof(*grown));
    if (!grown) return false;
    memcpy(grown, queue->processes, queue->count * sizeof(*grown));
    /* Free the previous array unless it is one of the static seeds. */
    bool seeded = false;
    for (size_t cpu = 0; cpu < MAX_CPUS; cpu++)
        if (queue->processes == g_runqueue_seed[cpu]) seeded = true;
    if (!seeded) kfree(queue->processes);
    queue->processes = grown;
    queue->capacity = capacity;
    return true;
}

void scheduler_init_cpu(uint32_t cpu_id) {
    if (cpu_id >= MAX_CPUS) return;
    process_set_current(NULL);
}

int scheduler_add(struct process* proc) {
    if (!proc) return -EINVAL;
    if (proc->queued) return 0;
    uint32_t target = 0;
    size_t lightest = (size_t)-1;
    spinlock_lock(&g_balance_lock);
    int cpus = hal_smp_cpu_count();
    for (int cpu = 0; cpu < cpus; cpu++) {
        if (g_runqueues[cpu].count < lightest) {
            target = (uint32_t)cpu;
            lightest = g_runqueues[cpu].count;
        }
    }
    struct cpu_runqueue* queue = &g_runqueues[target];
    spinlock_lock(&queue->lock);
    for (size_t i = 0; i < queue->count; i++) {
        if (queue->processes[i] == proc) {
            spinlock_unlock(&queue->lock);
            spinlock_unlock(&g_balance_lock);
            return 0;
        }
    }
    int result = 0;
    if (!runqueue_reserve(queue, queue->count + 1)) {
        result = -ENOMEM;
    } else {
        queue->processes[queue->count++] = proc;
        proc->cpu_id = target;
        proc->queued = true;
    }
    spinlock_unlock(&queue->lock);
    spinlock_unlock(&g_balance_lock);
    return result;
}

void scheduler_remove(struct process* proc) {
    uint32_t cpu = proc && proc->cpu_id < MAX_CPUS ? proc->cpu_id : 0;
    struct cpu_runqueue* queue = &g_runqueues[cpu];
    spinlock_lock(&queue->lock);
    for (size_t i = 0; i < queue->count; i++) {
        if (queue->processes[i] != proc) continue;
        for (size_t j = i + 1; j < queue->count; j++) {
            queue->processes[j - 1] = queue->processes[j];
        }
        queue->processes[--queue->count] = NULL;
        proc->queued = false;
        if (queue->next >= queue->count) queue->next = 0;
        spinlock_unlock(&queue->lock);
        return;
    }
    spinlock_unlock(&queue->lock);
}

struct process* scheduler_pick_next(void) {
    struct cpu_runqueue* queue = &g_runqueues[hal_smp_current_cpu()];
    spinlock_lock(&queue->lock);
    if (!queue->count) {
        spinlock_unlock(&queue->lock);
        return NULL;
    }
    for (size_t checked = 0; checked < queue->count; checked++) {
        struct process* proc = queue->processes[queue->next++];
        if (queue->next >= queue->count) queue->next = 0;
        if (proc && proc->state == PROCESS_STATE_RUNNING && !proc->on_cpu) {
            spinlock_unlock(&queue->lock);
            return proc;
        }
    }
    spinlock_unlock(&queue->lock);
    return NULL;
}

void scheduler_context_switch(struct process* from, struct process* to) {
    if (!to || to == from) return;
    g_switched_from[hal_smp_current_cpu()] = from;
    process_set_current(to);
#ifndef TACH_HOST_TEST
    vmm_switch_context(to->mm);
    if (to->stack && to->stack_pages) {
        arch_set_kernel_stack((uintptr_t)to->stack +
                              to->stack_pages * PAGE_SIZE);
    }
    uintptr_t* old_stack = from ? &from->saved_stack :
        &g_runqueues[hal_smp_current_cpu()].idle_stack;
    task_switch(old_stack, &to->saved_stack);
    scheduler_finish_switch();
#else
    scheduler_finish_switch();
#endif
}

static void scheduler_switch_to_idle(struct process* from) {
    if (!from) return;
    uint32_t cpu = hal_smp_current_cpu();
    g_switched_from[cpu] = from;
    process_set_current(NULL);
#ifndef TACH_HOST_TEST
    vmm_switch_context(vmm_kernel_context());
    task_switch(&from->saved_stack, &g_runqueues[cpu].idle_stack);
    scheduler_finish_switch();
#else
    (void)cpu;
    scheduler_finish_switch();
#endif
}

void scheduler_yield(void) {
    struct process* from = process_get_current();
    struct process* to = scheduler_pick_next();
    if (!to) {
        if (from && from->state != PROCESS_STATE_RUNNING)
            scheduler_switch_to_idle(from);
        return;
    }
    if (to && to != from) scheduler_context_switch(from, to);
}

void scheduler_block_current(void* reason) {
    struct process* current = process_get_current();
    if (!current) return;
    current->block_reason = reason;
    current->state = PROCESS_STATE_BLOCKED;
    scheduler_yield();
}

void scheduler_wake(struct process* proc) {
    if (!proc || proc->state != PROCESS_STATE_BLOCKED) return;
    proc->block_reason = NULL;
    proc->state = PROCESS_STATE_RUNNING;
    (void)scheduler_add(proc);
}

void scheduler_tick(void) {
    struct process* current = process_get_current();
    if (current) current->runtime_ticks++;
    scheduler_yield();
}
