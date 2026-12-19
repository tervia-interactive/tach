/* tach - Kqueue Implementation
 *
 * Minimal BSD-kqueue-shaped event notification:
 *  - EVFILT_READ / EVFILT_WRITE on file descriptors, backed by vfs_poll()
 *  - EVFILT_TIMER, where `ident` is the timeout in milliseconds
 *  - EVFILT_SIGNAL for pending signals
 *
 * The wait side sleeps in 10 ms slices with hal_timer_sleep() and re-checks,
 * so no fd/vnode needs a wakeup hook. That keeps the subsystem small; the
 * latency is one timer tick.
 */
#include <kernel/types.h>
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/spinlock.h>
#include <kernel/timer.h>
#include <kernel/kqueue.h>
#include <hal/time.h>
#include <fs/vfs.h>
#include <proc/fd.h>
#include <proc/process.h>

#define KQUEUE_MAX_QUEUES 16
#define KQUEUE_MAX_EVENTS 32

struct kqueue_entry {
    uintptr_t ident;
    int fd;
    int16_t filter;
    uint16_t flags;
    void* udata;
    uint64_t deadline_ms;
};

struct kqueue_object {
    bool used;
    spinlock_t lock;
    struct kqueue_entry entries[KQUEUE_MAX_EVENTS];
    size_t count;
};

static struct kqueue_object g_queues[KQUEUE_MAX_QUEUES];
static spinlock_t g_kqueue_table_lock = SPINLOCK_INIT;

static uint64_t kqueue_now_ms(void) {
    /* The system tick runs at 100 Hz (10 ms). */
    return (uint64_t)timer_get_ticks() * 10u;
}

int kqueue_create(void) {
    spinlock_lock(&g_kqueue_table_lock);
    for (int i = 0; i < KQUEUE_MAX_QUEUES; i++) {
        if (g_queues[i].used) continue;
        g_queues[i].used = true;
        spinlock_init(&g_queues[i].lock);
        g_queues[i].count = 0;
        memset(g_queues[i].entries, 0, sizeof(g_queues[i].entries));
        spinlock_unlock(&g_kqueue_table_lock);
        return i;
    }
    spinlock_unlock(&g_kqueue_table_lock);
    return -ENFILE;
}

void kqueue_close(int kq) {
    if (kq < 0 || kq >= KQUEUE_MAX_QUEUES) return;
    spinlock_lock(&g_kqueue_table_lock);
    g_queues[kq].used = false;
    g_queues[kq].count = 0;
    spinlock_unlock(&g_kqueue_table_lock);
}

static int kqueue_find_locked(struct kqueue_object* queue, uintptr_t ident,
                              int16_t filter) {
    for (size_t i = 0; i < queue->count; i++) {
        if (queue->entries[i].ident == ident &&
            queue->entries[i].filter == filter)
            return (int)i;
    }
    return -1;
}

static void kqueue_remove_locked(struct kqueue_object* queue, size_t index) {
    for (size_t i = index + 1; i < queue->count; i++)
        queue->entries[i - 1] = queue->entries[i];
    queue->count--;
    memset(&queue->entries[queue->count], 0, sizeof(queue->entries[0]));
}

/* Caller holds queue->lock. */
static int kqueue_apply_locked(struct kqueue_object* queue,
                               const kevent_t* change,
                               struct process* current) {
    int index = kqueue_find_locked(queue, change->ident, change->filter);
    if (change->flags & EV_DELETE) {
        if (index < 0) return -ENOENT;
        kqueue_remove_locked(queue, (size_t)index);
        return 0;
    }
    if (!(change->flags & EV_ADD)) return 0;

    switch (change->filter) {
        case EVFILT_READ:
        case EVFILT_WRITE:
            if (!current || !current->fds ||
                !fd_get(current->fds, (int)change->ident))
                return -EBADF;
            break;
        case EVFILT_TIMER:
            if (change->ident == 0) return -EINVAL;
            break;
        case EVFILT_SIGNAL:
            if (change->ident == 0 || change->ident > 32) return -EINVAL;
            break;
        default:
            return -EINVAL;
    }

    if (index >= 0) {
        struct kqueue_entry* entry = &queue->entries[index];
        entry->flags = change->flags;
        entry->udata = change->udata;
        if (change->filter == EVFILT_TIMER)
            entry->deadline_ms = kqueue_now_ms() + (uint64_t)change->ident;
        return 0;
    }
    if (queue->count >= KQUEUE_MAX_EVENTS) return -ENOSPC;
    struct kqueue_entry* entry = &queue->entries[queue->count++];
    memset(entry, 0, sizeof(*entry));
    entry->ident = change->ident;
    entry->fd = (int)change->ident;
    entry->filter = change->filter;
    entry->flags = change->flags;
    entry->udata = change->udata;
    if (change->filter == EVFILT_TIMER)
        entry->deadline_ms = kqueue_now_ms() + (uint64_t)change->ident;
    return 0;
}

/* Caller holds queue->lock. */
static int kqueue_collect_locked(struct kqueue_object* queue,
                                 struct process* current,
                                 kevent_t* events, int max_events) {
    int produced = 0;
    uint64_t now = kqueue_now_ms();
    for (size_t i = 0; i < queue->count && produced < max_events;) {
        struct kqueue_entry* entry = &queue->entries[i];
        bool ready = false;
        intptr_t data = 0;
        if (entry->flags & EV_DISABLE) {
            i++;
            continue;
        }
        if (entry->filter == EVFILT_TIMER) {
            if (now >= entry->deadline_ms) {
                ready = true;
                data = (intptr_t)entry->ident;
                if (!(entry->flags & EV_ONESHOT))
                    entry->deadline_ms = now + (uint64_t)entry->ident;
            }
        } else if (entry->filter == EVFILT_READ ||
                   entry->filter == EVFILT_WRITE) {
            struct fd_entry* descriptor = current && current->fds
                ? fd_get(current->fds, entry->fd) : NULL;
            if (!descriptor) {
                ready = true;
            } else {
                int mask = vfs_poll(descriptor->vnode);
                int wanted = entry->filter == EVFILT_READ
                    ? (VFS_POLLIN | VFS_POLLHUP)
                    : (VFS_POLLOUT | VFS_POLLHUP);
                if (mask & wanted) {
                    ready = true;
                    data = (intptr_t)(mask & wanted);
                }
            }
        } else if (entry->filter == EVFILT_SIGNAL) {
            uint32_t bit = (uint32_t)1u << ((uint32_t)entry->ident - 1u);
            if (current && (current->signal_pending & bit)) {
                ready = true;
                data = 1;
            }
        }
        if (ready) {
            kevent_t* event = &events[produced++];
            memset(event, 0, sizeof(*event));
            event->ident = entry->ident;
            event->filter = entry->filter;
            event->flags = entry->flags;
            event->data = data;
            event->udata = entry->udata;
            if (entry->flags & EV_ONESHOT) {
                kqueue_remove_locked(queue, i);
                continue;
            }
        }
        i++;
    }
    return produced;
}

int kevent(int kq, const kevent_t* changelist, int nchanges,
           kevent_t* eventlist, int nevents, void* timeout) {
    if (kq < 0 || kq >= KQUEUE_MAX_QUEUES) return -EBADF;
    if (nchanges < 0 || nevents < 0) return -EINVAL;
    if (nchanges && !changelist) return -EINVAL;
    if (nevents && !eventlist) return -EINVAL;

    struct kqueue_object* queue = &g_queues[kq];
    if (!queue->used) return -EBADF;
    struct process* current = process_get_current();

    bool has_timeout = timeout != NULL;
    uint64_t timeout_ms = 0;
    if (has_timeout) {
        const long* timespec = (const long*)timeout;
        if (timespec[0] < 0 || timespec[1] < 0) return -EINVAL;
        timeout_ms = (uint64_t)timespec[0] * 1000u +
                     (uint64_t)timespec[1] / 1000000u;
    }

    spinlock_lock(&queue->lock);
    for (int i = 0; i < nchanges; i++) {
        int result = kqueue_apply_locked(queue, &changelist[i], current);
        if (result < 0) {
            spinlock_unlock(&queue->lock);
            return result;
        }
    }
    int count = kqueue_collect_locked(queue, current, eventlist, nevents);
    spinlock_unlock(&queue->lock);
    if (count > 0 || nevents == 0 || (has_timeout && timeout_ms == 0))
        return count;

    uint64_t start = kqueue_now_ms();
    for (;;) {
        uint64_t slice = 10;
        if (has_timeout) {
            uint64_t elapsed = kqueue_now_ms() - start;
            if (elapsed >= timeout_ms) return 0;
            if (timeout_ms - elapsed < slice) slice = timeout_ms - elapsed;
        }
        hal_timer_sleep(slice);
        if (!queue->used) return -EBADF;
        spinlock_lock(&queue->lock);
        count = kqueue_collect_locked(queue, current, eventlist, nevents);
        spinlock_unlock(&queue->lock);
        if (count > 0) return count;
    }
}
