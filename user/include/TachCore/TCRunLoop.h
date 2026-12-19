/* tach - TachCore run loop */
/* Apple CoreFoundation-style run loop with a kqueue-shaped event backend.
 *
 * Time is measured in milliseconds. TCTimeInterval is unsigned long so the
 * code stays free of 64-bit division helpers (libgcc is not linked into
 * tach userland programs). By default the run loop uses a virtual
 * monotonic clock that starts at zero and advances by the elapsed time
 * reported by the backend for each wait; tcrl_set_clock() plugs in a real
 * clock (for example the kernel tick) when one is available.
 */

#ifndef TACH_CORE_TC_RUN_LOOP_H
#define TACH_CORE_TC_RUN_LOOP_H

#include "TCObject.h"

/* Descriptor event flags (bit mask). */
#define TC_EVENT_READ 0x01u
#define TC_EVENT_WRITE 0x02u

/* Upper bound on the number of events returned by one backend wait. */
#define TC_RUNLOOP_MAX_EVENTS 16

typedef unsigned long TCTimeInterval; /* milliseconds */
#define TC_TIME_FOREVER ((TCTimeInterval)-1)

typedef struct TCRunLoop TCRunLoop;
typedef struct TCEventSource TCEventSource;
typedef struct TCTimer TCTimer;

/* Called when a descriptor source becomes ready. events is a subset of
 * the flags the source was registered with. */
typedef void (*TCEventSourceCallback)(TCEventSource* source,
                                      unsigned int events, void* context);

/* Called when a timer is due. Repeating timers reschedule themselves
 * before the callback runs. */
typedef void (*TCTimerCallback)(TCTimer* timer, void* context);

/* Returns the current time in milliseconds. */
typedef TCTimeInterval (*TCClockFunction)(void* context);

typedef struct TCEvent {
    TCEventSource* source;
    unsigned int events;
} TCEvent;

/* Backend vtable. The kqueue backend is selected when the kernel exposes
 * kqueue_create()/kevent()/kqueue_close(); the polling fallback drives
 * timers and stop requests but cannot observe descriptor readiness, so it
 * is meant for host tests and for loops that only use timers.
 *
 * wait() fills up to max_events entries and returns the number of events,
 * or a negative TC_ERROR_* code. elapsed receives how many milliseconds
 * the wait consumed (used to advance the virtual clock). */
typedef struct TCRunLoopBackend {
    const char* name;
    int (*init)(struct TCRunLoopBackend* backend, TCRunLoop* loop);
    void (*shutdown)(struct TCRunLoopBackend* backend);
    int (*add_source)(struct TCRunLoopBackend* backend, TCEventSource* source);
    int (*remove_source)(struct TCRunLoopBackend* backend,
                         TCEventSource* source);
    int (*wait)(struct TCRunLoopBackend* backend, TCEvent* events,
                int max_events, TCTimeInterval timeout,
                TCTimeInterval* elapsed);
} TCRunLoopBackend;

/* Creates a run loop using the polling backend, or the given backend.
 * The backend is initialized immediately and shut down when the loop is
 * destroyed. A backend instance serves one loop at a time. */
TCRunLoop* tcrl_create(void);
TCRunLoop* tcrl_create_with_backend(TCRunLoopBackend* backend);

TCRunLoop* tcrl_retain(TCRunLoop* loop);
/* Drops one reference; the loop is destroyed at zero. */
void tcrl_release(TCRunLoop* loop);
/* Alias for tcrl_release(), matching the create/destroy naming. */
void tcrl_destroy(TCRunLoop* loop);

/* Runs until tcrl_stop() is called, or returns immediately when no source
 * or timer is registered. */
int tcrl_run(TCRunLoop* loop);
/* Runs until the loop clock reaches deadline (a timer due exactly at the
 * deadline still fires) or tcrl_stop() is called. */
int tcrl_run_until(TCRunLoop* loop, TCTimeInterval deadline);

/* Requests that the innermost active run returns after the current
 * callback. Ignored when the loop is not running. */
void tcrl_stop(TCRunLoop* loop);

TCTimeInterval tcrl_now(const TCRunLoop* loop);
/* Replaces the virtual clock. The callback is polled once per iteration. */
void tcrl_set_clock(TCRunLoop* loop, TCClockFunction clock, void* context);

/* Descriptor sources. fd must be >= 0 and events must contain at least
 * one of TC_EVENT_READ/TC_EVENT_WRITE. The source is retained while it is
 * registered. */
TCEventSource* tceventsource_create(int fd, unsigned int events,
                                    TCEventSourceCallback callback,
                                    void* context);
TCEventSource* tceventsource_retain(TCEventSource* source);
void tceventsource_release(TCEventSource* source);
int tceventsource_fd(const TCEventSource* source);
unsigned int tceventsource_events(const TCEventSource* source);

int tcrl_add_source(TCRunLoop* loop, TCEventSource* source);
int tcrl_remove_source(TCRunLoop* loop, TCEventSource* source);

/* Timers. fire_date is absolute on the loop clock; interval 0 means
 * one-shot, otherwise the timer repeats every interval milliseconds. */
TCTimer* tctimer_create(TCTimeInterval fire_date, TCTimeInterval interval,
                        TCTimerCallback callback, void* context);
TCTimer* tctimer_retain(TCTimer* timer);
void tctimer_release(TCTimer* timer);
TCTimeInterval tctimer_fire_date(const TCTimer* timer);
int tctimer_set_fire_date(TCTimer* timer, TCTimeInterval fire_date);

int tcrl_add_timer(TCRunLoop* loop, TCTimer* timer);
int tcrl_remove_timer(TCRunLoop* loop, TCTimer* timer);

#ifdef TACH_HAVE_KQUEUE
/* The kqueue ABI (kevent_t, EVFILT_*, EV_*) and the kqueue_create() /
 * kevent() / kqueue_close() prototypes live in <tach.h>; the kernel side is
 * include/kernel/kqueue.h. */

/* Ready-to-use backend that talks to the kernel kqueue syscalls. */
TCRunLoopBackend* tcrl_kqueue_backend(void);
#endif /* TACH_HAVE_KQUEUE */

#endif /* TACH_CORE_TC_RUN_LOOP_H */
