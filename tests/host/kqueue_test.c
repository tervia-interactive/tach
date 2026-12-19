/*
 * tests/host/kqueue_test.c
 * Host test for the kernel kqueue: read/write filters on a pipe, timer
 * filters, one-shot/delete semantics and zero timeouts.
 */
#include <kernel/errno.h>
#include <kernel/string.h>
#include <kernel/kqueue.h>
#include <fs/vfs.h>
#include <proc/fd.h>
#include <proc/pipe.h>
#include <proc/process.h>
#include <mm/pmm.h>

void* pmm_alloc_pages(size_t count) { (void)count; return NULL; }
void pmm_free_pages(void* pages, size_t count) { (void)pages; (void)count; }

#define CHECK(condition) do { if (!(condition)) return __LINE__; } while (0)

int main(void) {
    vfs_init();
    process_init();
    struct process* process = process_create("kqueue-test");
    CHECK(process != NULL);
    process_set_current(process);

    int fds[2];
    CHECK(pipe_create(fds) == 0);
    struct fd_entry* reader = fd_get(process->fds, fds[0]);
    struct fd_entry* writer = fd_get(process->fds, fds[1]);
    CHECK(reader != NULL && writer != NULL);

    int kq = kqueue_create();
    CHECK(kq >= 0);

    kevent_t change;
    memset(&change, 0, sizeof(change));
    change.ident = (uintptr_t)fds[0];
    change.filter = EVFILT_READ;
    change.flags = EV_ADD;
    CHECK(kevent(kq, &change, 1, NULL, 0, NULL) == 0);

    kevent_t events[4];
    struct { long seconds; long nanoseconds; } no_wait = {0, 0};
    CHECK(kevent(kq, NULL, 0, events, 4, &no_wait) == 0);
    CHECK(vfs_write(writer->vnode, "x", 1, 0) == 1);
    CHECK(kevent(kq, NULL, 0, events, 4, &no_wait) == 1);
    CHECK(events[0].filter == EVFILT_READ);
    CHECK(events[0].ident == (uintptr_t)fds[0]);
    char byte = 0;
    CHECK(vfs_read(reader->vnode, &byte, 1, 0) == 1 && byte == 'x');

    memset(&change, 0, sizeof(change));
    change.ident = 5;
    change.filter = EVFILT_TIMER;
    change.flags = EV_ADD | EV_ONESHOT;
    CHECK(kevent(kq, &change, 1, NULL, 0, NULL) == 0);
    struct { long seconds; long nanoseconds; } hundred_ms = {0, 100000000};
    CHECK(kevent(kq, NULL, 0, events, 4, &hundred_ms) == 1);
    CHECK(events[0].filter == EVFILT_TIMER);

    change.flags = EV_DELETE;
    CHECK(kevent(kq, &change, 1, NULL, 0, NULL) == -ENOENT);

    memset(&change, 0, sizeof(change));
    change.ident = 7;
    change.filter = EVFILT_TIMER;
    change.flags = EV_ADD;
    CHECK(kevent(kq, &change, 1, NULL, 0, NULL) == 0);
    change.flags = EV_DELETE;
    CHECK(kevent(kq, &change, 1, NULL, 0, NULL) == 0);

    kqueue_close(kq);
    return 0;
}
