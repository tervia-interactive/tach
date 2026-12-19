/* tach - TachCore host test
 *
 * Includes the single implementation file so the exact code shipped in
 * user/libc/tachcore.c runs against the host allocator and printf.
 *
 * Build (from the repository root):
 *   gcc -std=gnu11 -Wall -Wextra -Werror -fno-builtin -DTACH_HAVE_KQUEUE \
 *       -Iuser/include tests/host/tachcore_host_test.c \
 *       -o src/build/host/tachcore-host-test.exe
 */

#include <tach.h>
#include <tachc.h>

#include "TachCore/TCObject.h"
#include "TachCore/TCString.h"
#include "TachCore/TCArray.h"
#include "TachCore/TCDictionary.h"
#include "TachCore/TCRunLoop.h"

#include "../../user/libc/tachcore.c"

static int g_checks;
static int g_failures;

#define CHECK(condition)                                                     \
    do {                                                                     \
        g_checks++;                                                          \
        if (!(condition)) {                                                  \
            g_failures++;                                                    \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #condition);       \
        }                                                                    \
    } while (0)

/* --------------------------------------------------------------- TCObject */

static int g_release_count;

static void count_release(TCObject* object) {
    (void)object;
    g_release_count++;
}

static void test_tcobject(void) {
    TCObject object;
    tco_init(&object, TC_TYPE_NONE, count_release);
    CHECK(tco_type(&object) == TC_TYPE_NONE);
    CHECK(tco_refcount(&object) == 1);
    CHECK(tco_retain(&object) == &object);
    CHECK(tco_refcount(&object) == 2);
    tco_release(&object);
    CHECK(tco_refcount(&object) == 1);
    CHECK(g_release_count == 0);
    tco_release(&object);
    CHECK(tco_refcount(&object) == 0);
    CHECK(g_release_count == 1);
    CHECK(tco_retain(&object) == NULL);
    tco_release(NULL);
    CHECK(tco_type(NULL) == TC_TYPE_NONE);
    CHECK(tco_refcount(NULL) == 0);
}

/* ---------------------------------------------------------------- TCString */

static void test_tcstring(void) {
    TCString* hello = tcstring_create("hello");
    CHECK(hello != NULL);
    if (!hello) return;
    CHECK(tco_is_type((TCObject*)hello, TC_TYPE_STRING));
    CHECK(tcstring_length(hello) == 5);
    CHECK(tcstring_equals_cstr(hello, "hello"));
    CHECK(!tcstring_equals_cstr(hello, "world"));
    CHECK(strcmp(tcstring_cstr(hello), "hello") == 0);

    TCString* copy = tcstring_copy(hello);
    CHECK(copy != NULL);
    CHECK(copy != hello);
    CHECK(tcstring_equals(hello, copy));

    CHECK(tco_refcount((TCObject*)hello) == 1);
    CHECK(tcstring_retain(hello) == hello);
    CHECK(tco_refcount((TCObject*)hello) == 2);
    tcstring_release(hello);
    CHECK(tco_refcount((TCObject*)hello) == 1);

    CHECK(tcstring_append(hello, " world") == TC_OK);
    CHECK(tcstring_length(hello) == 11);
    CHECK(tcstring_equals_cstr(hello, "hello world"));
    CHECK(tcstring_append(hello, NULL) == TC_ERROR_INVALID);
    CHECK(tcstring_append_string(hello, copy) == TC_OK);
    CHECK(tcstring_equals_cstr(hello, "hello worldhello"));

    /* Embedded NUL bytes are preserved by the length-based API. */
    TCString* binary = tcstring_create_with_length("a\0b", 3);
    CHECK(binary != NULL);
    CHECK(tcstring_length(binary) == 3);
    CHECK(memcmp(tcstring_cstr(binary), "a\0b", 3) == 0);

    CHECK(tcstring_create(NULL) == NULL);
    CHECK(tcstring_create_with_length(NULL, 1) == NULL);
    CHECK(tcstring_length(NULL) == 0);
    CHECK(tcstring_cstr(NULL) == NULL);
    CHECK(!tcstring_equals(NULL, NULL));

    tcstring_release(binary);
    tcstring_release(copy);
    tcstring_release(hello);
}

/* ----------------------------------------------------------------- TCArray */

static void test_tcarray(void) {
    TCArray* array = tcarray_create();
    CHECK(array != NULL);
    if (!array) return;
    CHECK(tco_is_type((TCObject*)array, TC_TYPE_ARRAY));
    CHECK(tcarray_count(array) == 0);
    CHECK(tcarray_get(array, 0) == NULL);

    TCString* one = tcstring_create("one");
    TCString* two = tcstring_create("two");
    TCString* other = tcstring_create("other");
    CHECK(one && two && other);

    CHECK(tcarray_append(array, (TCObject*)one) == TC_OK);
    CHECK(tcarray_append(array, (TCObject*)two) == TC_OK);
    CHECK(tcarray_count(array) == 2);
    CHECK(tcarray_get(array, 0) == (TCObject*)one);
    CHECK(tco_refcount((TCObject*)one) == 2);
    CHECK(tcarray_get(array, 99) == NULL);
    CHECK(tcarray_contains(array, (TCObject*)two));

    CHECK(tcarray_set(array, 1, (TCObject*)other) == TC_OK);
    CHECK(tco_refcount((TCObject*)two) == 1);
    CHECK(tcarray_get(array, 1) == (TCObject*)other);

    CHECK(tcarray_insert(array, 1, (TCObject*)two) == TC_OK);
    CHECK(tcarray_count(array) == 3);
    CHECK(tcarray_get(array, 1) == (TCObject*)two);

    CHECK(tcarray_remove(array, 0) == TC_OK);
    CHECK(tco_refcount((TCObject*)one) == 1);
    CHECK(tcarray_count(array) == 2);

    for (int i = 0; i < 100; i++)
        CHECK(tcarray_append(array, (TCObject*)other) == TC_OK);
    CHECK(tcarray_count(array) == 102);
    CHECK(tcarray_capacity(array) >= 102);
    CHECK(tco_refcount((TCObject*)other) == 1 + 1 + 100);

    CHECK(tcarray_append(array, NULL) == TC_ERROR_INVALID);
    CHECK(tcarray_append(NULL, (TCObject*)other) == TC_ERROR_INVALID);
    CHECK(tcarray_set(array, 999, (TCObject*)other) == TC_ERROR_RANGE);
    CHECK(tcarray_insert(array, 999, (TCObject*)other) == TC_ERROR_RANGE);
    CHECK(tcarray_remove(array, 999) == TC_ERROR_RANGE);
    CHECK(tcarray_remove_all(array) == TC_OK);
    CHECK(tcarray_count(array) == 0);
    CHECK(tco_refcount((TCObject*)other) == 1);

    tcarray_release(array);
    CHECK(tcarray_create_with_capacity((size_t)-1) == NULL);

    tcstring_release(one);
    tcstring_release(two);
    tcstring_release(other);
}

/* ------------------------------------------------------------ TCDictionary */

static void test_tcdictionary(void) {
    TCDictionary* dictionary = tcdictionary_create();
    CHECK(dictionary != NULL);
    if (!dictionary) return;
    CHECK(tco_is_type((TCObject*)dictionary, TC_TYPE_DICTIONARY));
    CHECK(tcdictionary_count(dictionary) == 0);
    CHECK(tcdictionary_get(dictionary, "missing") == NULL);

    TCString* alpha = tcstring_create("alpha");
    TCString* beta = tcstring_create("beta");
    TCString* gamma = tcstring_create("gamma");
    CHECK(alpha && beta && gamma);

    CHECK(tcdictionary_set(dictionary, "alpha", (TCObject*)alpha) == TC_OK);
    CHECK(tcdictionary_set(dictionary, "beta", (TCObject*)beta) == TC_OK);
    CHECK(tcdictionary_count(dictionary) == 2);
    CHECK(tcdictionary_get(dictionary, "alpha") == (TCObject*)alpha);
    CHECK(tcdictionary_get(dictionary, "beta") == (TCObject*)beta);
    CHECK(tcdictionary_contains(dictionary, "alpha"));
    CHECK(!tcdictionary_contains(dictionary, "gamma"));

    CHECK(tcdictionary_set(dictionary, "alpha", (TCObject*)gamma) == TC_OK);
    CHECK(tcdictionary_count(dictionary) == 2);
    CHECK(tco_refcount((TCObject*)alpha) == 1);
    CHECK(tcdictionary_get(dictionary, "alpha") == (TCObject*)gamma);

    CHECK(tcdictionary_remove(dictionary, "beta") == TC_OK);
    CHECK(tcdictionary_get(dictionary, "beta") == NULL);
    CHECK(tcdictionary_remove(dictionary, "beta") == TC_ERROR_NOT_FOUND);
    CHECK(tco_refcount((TCObject*)beta) == 1);

    enum { KEY_COUNT = 64 };
    for (int i = 0; i < KEY_COUNT; i++) {
        char key[16];
        snprintf(key, sizeof(key), "key-%d", i);
        CHECK(tcdictionary_set(dictionary, key, (TCObject*)beta) == TC_OK);
    }
    CHECK(tcdictionary_count(dictionary) == 1 + KEY_COUNT);
    CHECK(tco_refcount((TCObject*)beta) == 1 + KEY_COUNT);
    for (int i = 0; i < KEY_COUNT; i++) {
        char key[16];
        snprintf(key, sizeof(key), "key-%d", i);
        CHECK(tcdictionary_get(dictionary, key) == (TCObject*)beta);
    }

    /* Tombstones must not hide later entries. */
    for (int i = 0; i < KEY_COUNT; i += 2) {
        char key[16];
        snprintf(key, sizeof(key), "key-%d", i);
        CHECK(tcdictionary_remove(dictionary, key) == TC_OK);
    }
    for (int i = 0; i < KEY_COUNT; i++) {
        char key[16];
        snprintf(key, sizeof(key), "key-%d", i);
        CHECK((tcdictionary_get(dictionary, key) != NULL) == (i % 2 == 1));
    }

    CHECK(tcdictionary_set(NULL, "x", (TCObject*)beta) == TC_ERROR_INVALID);
    CHECK(tcdictionary_set(dictionary, NULL, (TCObject*)beta) ==
          TC_ERROR_INVALID);
    CHECK(tcdictionary_set(dictionary, "x", NULL) == TC_ERROR_INVALID);
    CHECK(tcdictionary_get(NULL, "x") == NULL);
    CHECK(tcdictionary_get(dictionary, NULL) == NULL);

    CHECK(tcdictionary_clear(dictionary) == TC_OK);
    CHECK(tcdictionary_count(dictionary) == 0);
    CHECK(tco_refcount((TCObject*)beta) == 1);

    tcdictionary_release(dictionary);
    tcstring_release(alpha);
    tcstring_release(beta);
    tcstring_release(gamma);
}

/* ------------------------------------------------------- fake fd backend */

static TCEventSource* g_fake_source;
static int g_fake_ready;
static int g_fake_init_calls;
static int g_fake_shutdown_calls;

static int fake_init(TCRunLoopBackend* backend, TCRunLoop* loop) {
    (void)backend;
    (void)loop;
    g_fake_init_calls++;
    return TC_OK;
}

static void fake_shutdown(TCRunLoopBackend* backend) {
    (void)backend;
    g_fake_shutdown_calls++;
}

static int fake_add_source(TCRunLoopBackend* backend, TCEventSource* source) {
    (void)backend;
    g_fake_source = source;
    return TC_OK;
}

static int fake_remove_source(TCRunLoopBackend* backend,
                              TCEventSource* source) {
    (void)backend;
    if (g_fake_source == source) g_fake_source = NULL;
    return TC_OK;
}

static int fake_wait(TCRunLoopBackend* backend, TCEvent* events,
                     int max_events, TCTimeInterval timeout,
                     TCTimeInterval* elapsed) {
    (void)backend;
    if (!g_fake_ready || !g_fake_source || max_events < 1) {
        if (elapsed) *elapsed = timeout == TC_TIME_FOREVER ? 0 : timeout;
        return 0;
    }
    g_fake_ready = 0;
    if (elapsed) *elapsed = 0;
    events[0].source = g_fake_source;
    events[0].events = TC_EVENT_READ;
    return 1;
}

static TCRunLoopBackend g_fake_backend = {
    "fake", fake_init, fake_shutdown, fake_add_source, fake_remove_source,
    fake_wait
};

struct source_context {
    TCRunLoop* loop;
    unsigned int events;
    int calls;
};

static void source_callback(TCEventSource* source, unsigned int events,
                            void* context) {
    struct source_context* state = (struct source_context*)context;
    (void)source;
    state->events = events;
    state->calls++;
    tcrl_stop(state->loop);
}

static void test_run_loop_sources(void) {
    g_fake_source = NULL;
    g_fake_ready = 0;
    g_fake_init_calls = 0;
    g_fake_shutdown_calls = 0;

    TCRunLoop* loop = tcrl_create_with_backend(&g_fake_backend);
    CHECK(loop != NULL);
    if (!loop) return;
    CHECK(g_fake_init_calls == 1);
    CHECK(tco_is_type((TCObject*)loop, TC_TYPE_RUN_LOOP));

    struct source_context context;
    context.loop = loop;
    context.events = 0;
    context.calls = 0;

    TCEventSource* source =
        tceventsource_create(7, TC_EVENT_READ, source_callback, &context);
    CHECK(source != NULL);
    CHECK(tceventsource_fd(source) == 7);
    CHECK(tceventsource_events(source) == TC_EVENT_READ);
    CHECK(tco_refcount((TCObject*)source) == 1);

    CHECK(tcrl_add_source(loop, source) == TC_OK);
    CHECK(tco_refcount((TCObject*)source) == 2);
    CHECK(g_fake_source == source);
    CHECK(tcrl_add_source(loop, source) == TC_ERROR_STATE);

    g_fake_ready = 1;
    CHECK(tcrl_run_until(loop, 100) == TC_OK);
    CHECK(context.calls == 1);
    CHECK(context.events == TC_EVENT_READ);

    CHECK(tcrl_remove_source(loop, source) == TC_OK);
    CHECK(g_fake_source == NULL);
    CHECK(tco_refcount((TCObject*)source) == 1);
    CHECK(tcrl_remove_source(loop, source) == TC_ERROR_NOT_FOUND);
    tceventsource_release(source);

    tcrl_release(loop);
    CHECK(g_fake_shutdown_calls == 1);
}

/* -------------------------------------------------------- kqueue backend */

#ifdef TACH_HAVE_KQUEUE

static int g_kqueue_handle = -1;
static int g_kqueue_closed;
static kevent_t g_kqueue_registered;
static int g_kqueue_registered_count;
static int g_kqueue_pending;

int kqueue_create(void) {
    g_kqueue_handle = 9;
    return g_kqueue_handle;
}

int kevent(int kq, const kevent_t* changelist, int nchanges,
           kevent_t* eventlist, int nevents, void* timeout) {
    (void)kq;
    (void)timeout;
    if (changelist && nchanges > 0) {
        g_kqueue_registered = changelist[0];
        g_kqueue_registered_count = nchanges;
        return 0;
    }
    if (eventlist && nevents > 0 && g_kqueue_pending) {
        g_kqueue_pending = 0;
        eventlist[0] = g_kqueue_registered;
        eventlist[0].filter = EVFILT_READ;
        return 1;
    }
    return 0;
}

void kqueue_close(int kq) {
    (void)kq;
    g_kqueue_closed = 1;
}

static int g_kqueue_events;

static void kqueue_source_callback(TCEventSource* source, unsigned int events,
                                   void* context) {
    (void)source;
    if (events & TC_EVENT_READ) g_kqueue_events++;
    tcrl_stop((TCRunLoop*)context);
}

static void test_run_loop_kqueue(void) {
    g_kqueue_closed = 0;
    g_kqueue_pending = 0;
    g_kqueue_registered_count = 0;
    g_kqueue_events = 0;

    TCRunLoop* loop = tcrl_create_with_backend(tcrl_kqueue_backend());
    CHECK(loop != NULL);
    if (!loop) return;
    CHECK(g_kqueue_handle == 9);

    TCEventSource* source =
        tceventsource_create(5, TC_EVENT_READ, kqueue_source_callback, loop);
    CHECK(source != NULL);
    CHECK(tcrl_add_source(loop, source) == TC_OK);
    CHECK(g_kqueue_registered_count == 1);
    CHECK(g_kqueue_registered.ident == 5);
    CHECK(g_kqueue_registered.filter == EVFILT_READ);
    CHECK(g_kqueue_registered.flags & EV_ADD);
    CHECK(g_kqueue_registered.udata == source);

    g_kqueue_pending = 1;
    CHECK(tcrl_run_until(loop, 50) == TC_OK);
    CHECK(g_kqueue_events == 1);

    CHECK(tcrl_remove_source(loop, source) == TC_OK);
    tceventsource_release(source);
    tcrl_release(loop);
    CHECK(g_kqueue_closed == 1);
}

#endif /* TACH_HAVE_KQUEUE */

/* ------------------------------------------------------------- run loop */

static int g_timer_fires;

static void count_timer(TCTimer* timer, void* context) {
    (void)timer;
    (void)context;
    g_timer_fires++;
}

struct stop_context {
    TCRunLoop* loop;
    int fires;
    int stop_after;
};

static void stop_timer(TCTimer* timer, void* context) {
    struct stop_context* state = (struct stop_context*)context;
    (void)timer;
    state->fires++;
    if (state->fires >= state->stop_after) tcrl_stop(state->loop);
}

static void test_run_loop_timers(void) {
    TCRunLoop* loop = tcrl_create();
    CHECK(loop != NULL);
    if (!loop) return;
    CHECK(tcrl_now(loop) == 0);

    g_timer_fires = 0;
    TCTimer* timer = tctimer_create(10, 0, count_timer, NULL);
    CHECK(timer != NULL);
    CHECK(tctimer_fire_date(timer) == 10);
    CHECK(tcrl_add_timer(loop, timer) == TC_OK);
    CHECK(tcrl_add_timer(loop, timer) == TC_ERROR_STATE);
    CHECK(tcrl_run_until(loop, 100) == TC_OK);
    CHECK(g_timer_fires == 1);
    CHECK(tcrl_now(loop) >= 10);
    CHECK(tcrl_remove_timer(loop, timer) == TC_ERROR_NOT_FOUND);
    tctimer_release(timer);

    struct stop_context state;
    TCTimeInterval base = tcrl_now(loop);
    state.loop = loop;
    state.fires = 0;
    state.stop_after = 3;
    TCTimer* repeat = tctimer_create(base + 5, 5, stop_timer, &state);
    CHECK(repeat != NULL);
    CHECK(tcrl_add_timer(loop, repeat) == TC_OK);
    CHECK(tcrl_run(loop) == TC_OK);
    CHECK(state.fires == 3);
    CHECK(tcrl_now(loop) == base + 15);
    CHECK(tcrl_remove_timer(loop, repeat) == TC_OK);
    tctimer_release(repeat);

    /* Removing a timer from inside another timer's callback. */
    base = tcrl_now(loop);
    state.fires = 0;
    state.stop_after = 1;
    TCTimer* victim = tctimer_create(base + 1, 0, count_timer, NULL);
    TCTimer* killer = tctimer_create(base + 1, 0, stop_timer, &state);
    CHECK(victim && killer);
    CHECK(tcrl_add_timer(loop, victim) == TC_OK);
    CHECK(tcrl_add_timer(loop, killer) == TC_OK);
    g_timer_fires = 0;
    CHECK(tcrl_run_until(loop, base + 20) == TC_OK);
    CHECK(state.fires == 1);
    CHECK(g_timer_fires == 1); /* both were due before the stop */
    CHECK(tcrl_remove_timer(loop, victim) == TC_ERROR_NOT_FOUND);
    CHECK(tcrl_remove_timer(loop, killer) == TC_ERROR_NOT_FOUND);
    tctimer_release(victim);
    tctimer_release(killer);

    TCRunLoop* empty = tcrl_create();
    CHECK(empty != NULL);
    CHECK(tcrl_run(empty) == TC_OK);
    CHECK(tcrl_run_until(empty, 50) == TC_OK);
    CHECK(tcrl_now(empty) == 0);
    tcrl_release(empty);

    CHECK(tcrl_run(NULL) == TC_ERROR_INVALID);
    CHECK(tcrl_add_timer(NULL, NULL) == TC_ERROR_INVALID);
    tcrl_stop(NULL);
    tcrl_release(loop);
}

int main(void) {
    test_tcobject();
    test_tcstring();
    test_tcarray();
    test_tcdictionary();
    test_run_loop_sources();
#ifdef TACH_HAVE_KQUEUE
    test_run_loop_kqueue();
#endif
    test_run_loop_timers();
    if (g_failures) {
        printf("tachcore: %d/%d checks failed\n", g_failures, g_checks);
        return 1;
    }
    printf("tachcore: %d checks passed\n", g_checks);
    return 0;
}
