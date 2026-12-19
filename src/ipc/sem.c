/* tach - Blocking FIFO semaphore */
#include <ipc/sem.h>
#include <kernel/assert.h>
#include <kernel/string.h>
#include <proc/scheduler.h>

void sem_init(sem_t* semaphore, int32_t value) {
    KASSERT(semaphore != NULL);
    KASSERT(value >= 0);
    semaphore->value = value;
    semaphore->waiters = 0;
    semaphore->wait_head = NULL;
    semaphore->wait_tail = NULL;
    semaphore->wait_count = 0;
    spinlock_init(&semaphore->lock);
}

#ifndef TACH_HOST_TEST
/* Caller holds semaphore->lock. */
static void sem_dequeue_locked(sem_t* semaphore, struct process* process) {
    struct process* previous = NULL;
    for (struct process* waiter = semaphore->wait_head; waiter;
         previous = waiter, waiter = waiter->wait_next) {
        if (waiter != process) continue;
        if (previous) previous->wait_next = waiter->wait_next;
        else semaphore->wait_head = waiter->wait_next;
        if (semaphore->wait_tail == waiter) semaphore->wait_tail = previous;
        waiter->wait_next = NULL;
        semaphore->wait_count--;
        semaphore->waiters = (int32_t)semaphore->wait_count;
        return;
    }
}
#endif /* !TACH_HOST_TEST */

void sem_acquire(sem_t* semaphore) {
    KASSERT(semaphore != NULL);
    struct process* current = process_get_current();
    for (;;) {
        spinlock_lock(&semaphore->lock);
        if (semaphore->value > 0) {
            semaphore->value--;
            spinlock_unlock(&semaphore->lock);
            return;
        }
        if (!current) {
            spinlock_unlock(&semaphore->lock);
            return;
        }
        current->wait_next = NULL;
        current->wait_granted = false;
        if (semaphore->wait_tail) semaphore->wait_tail->wait_next = current;
        else semaphore->wait_head = current;
        semaphore->wait_tail = current;
        semaphore->wait_count++;
        semaphore->waiters = (int32_t)semaphore->wait_count;

        /*
         * Mark the process blocked before dropping the lock. A concurrent
         * release can then transfer the permit and wake it without the
         * classic lost-wakeup window between queue insertion and
         * scheduler_yield().
         */
        current->block_reason = semaphore;
        current->state = PROCESS_STATE_BLOCKED;
        spinlock_unlock(&semaphore->lock);
        scheduler_yield();

        /* A wakeup is not necessarily a permit: a signal can wake us while
         * we are still queued. Only a grant from sem_release counts. The
         * check happens under the lock so a racing release is either seen
         * here or finds us already dequeued. */
        spinlock_lock(&semaphore->lock);
        if (current->wait_granted) {
            current->wait_granted = false;
            spinlock_unlock(&semaphore->lock);
            return;
        }
#ifdef TACH_HOST_TEST
        /* The host scheduler does not actually switch contexts, so retrying
         * here would spin forever. Keep the old best-effort behavior and
         * leave the waiter queued for the test's matching sem_release. */
        spinlock_unlock(&semaphore->lock);
        return;
#else
        sem_dequeue_locked(semaphore, current);
        spinlock_unlock(&semaphore->lock);
        /* Retry: the wakeup was spurious and no permit is held. */
#endif
    }
}

void sem_release(sem_t* semaphore) {
    KASSERT(semaphore != NULL);
    spinlock_lock(&semaphore->lock);
    if (semaphore->wait_head) {
        struct process* process = semaphore->wait_head;
        semaphore->wait_head = process->wait_next;
        if (!semaphore->wait_head) semaphore->wait_tail = NULL;
        process->wait_next = NULL;
        process->wait_granted = true;
        semaphore->wait_count--;
        semaphore->waiters = (int32_t)semaphore->wait_count;
        scheduler_wake(process);
    } else {
        semaphore->value++;
    }
    spinlock_unlock(&semaphore->lock);
}
