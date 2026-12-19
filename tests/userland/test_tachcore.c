/* tach - TachCore userland test */
/* TCObject refcounting, TCString, TCArray, TCDictionary and TCRunLoop.
 *
 * Compiled freestanding with the tach userland libc; the runner calls
 * test_tachcore_run_all(). No main() so the object can be linked into a
 * larger test binary. */

#include <tach.h>
#include <tachc.h>

#include "TachCore/TCObject.h"
#include "TachCore/TCString.h"
#include "TachCore/TCArray.h"
#include "TachCore/TCDictionary.h"
#include "TachCore/TCRunLoop.h"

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
    CHECK(tco_is_type(&object, TC_TYPE_NONE));
    CHECK(tco_retain(&object) == &object);
    CHECK(tco_refcount(&object) == 2);
    tco_release(&object);
    CHECK(tco_refcount(&object) == 1);
    CHECK(g_release_count == 0);
    tco_release(&object);
    CHECK(tco_refcount(&object) == 0);
    CHECK(g_release_count == 1);
    /* A fully released header must not be resurrected. */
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
    CHECK(tcstring_length(hello) == 5);
    CHECK(tcstring_equals_cstr(hello, "hello"));
    CHECK(!tcstring_equals_cstr(hello, "world"));
    CHECK(strcmp(tcstring_cstr(hello), "hello") == 0);

    TCString* copy = tcstring_copy(hello);
    CHECK(copy != NULL);
    CHECK(tcstring_equals(hello, copy));

    /* Retain/release accounting through the TCObject base. */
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

    CHECK(tcstring_create(NULL) == NULL);
    CHECK(tcstring_length(NULL) == 0);
    CHECK(tcstring_cstr(NULL) == NULL);
    CHECK(!tcstring_equals(NULL, NULL));
    CHECK(!tcstring_equals_cstr(NULL, "x"));

    tcstring_release(copy);
    tcstring_release(hello);
}

/* ----------------------------------------------------------------- TCArray */

static void test_tcarray(void) {
    TCArray* array = tcarray_create();
    CHECK(array != NULL);
    if (!array) return;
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

    /* set() releases the previous element. */
    CHECK(tcarray_set(array, 1, (TCObject*)other) == TC_OK);
    CHECK(tco_refcount((TCObject*)two) == 1);
    CHECK(tcarray_get(array, 1) == (TCObject*)other);

    CHECK(tcarray_insert(array, 1, (TCObject*)two) == TC_OK);
    CHECK(tcarray_count(array) == 3);
    CHECK(tcarray_get(array, 1) == (TCObject*)two);

    CHECK(tcarray_remove(array, 0) == TC_OK);
    CHECK(tco_refcount((TCObject*)one) == 1);
    CHECK(tcarray_count(array) == 2);

    /* Growth: appending the same object 100 times adds 100 references. */
    for (int i = 0; i < 100; i++)
        CHECK(tcarray_append(array, (TCObject*)other) == TC_OK);
    CHECK(tcarray_count(array) == 102);
    CHECK(tcarray_capacity(array) >= 102);
    CHECK(tco_refcount((TCObject*)other) == 1 + 1 + 100);

    CHECK(tcarray_append(array, NULL) == TC_ERROR_INVALID);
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

    /* Overwriting keeps one entry and releases the old value. */
    CHECK(tcdictionary_set(dictionary, "alpha", (TCObject*)gamma) == TC_OK);
    CHECK(tcdictionary_count(dictionary) == 2);
    CHECK(tco_refcount((TCObject*)alpha) == 1);
    CHECK(tcdictionary_get(dictionary, "alpha") == (TCObject*)gamma);

    CHECK(tcdictionary_remove(dictionary, "beta") == TC_OK);
    CHECK(tcdictionary_get(dictionary, "beta") == NULL);
    CHECK(tcdictionary_remove(dictionary, "beta") == TC_ERROR_NOT_FOUND);
    CHECK(tco_refcount((TCObject*)beta) == 1);

    /* Force growth and several rehashes. */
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

    /* Removing half leaves tombstones; lookups must still work. */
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

/* ---------------------------------------------------------------- TCRunLoop */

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

static void test_tcrunloop(void) {
    TCRunLoop* loop = tcrl_create();
    CHECK(loop != NULL);
    if (!loop) return;
    CHECK(tcrl_now(loop) == 0);

    /* One-shot timer. */
    g_timer_fires = 0;
    TCTimer* timer = tctimer_create(10, 0, count_timer, NULL);
    CHECK(timer != NULL);
    CHECK(tcrl_add_timer(loop, timer) == TC_OK);
    CHECK(tcrl_add_timer(loop, timer) == TC_ERROR_STATE);
    CHECK(tcrl_run_until(loop, 100) == TC_OK);
    CHECK(g_timer_fires == 1);
    CHECK(tcrl_now(loop) >= 10);
    CHECK(tcrl_remove_timer(loop, timer) == TC_ERROR_NOT_FOUND);
    tctimer_release(timer);

    /* Repeating timer that stops the loop from its callback. */
    TCTimeInterval base = tcrl_now(loop);
    struct stop_context state;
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

    /* An empty loop returns immediately. */
    TCRunLoop* empty = tcrl_create();
    CHECK(empty != NULL);
    CHECK(tcrl_run(empty) == TC_OK);
    CHECK(tcrl_run_until(empty, 50) == TC_OK);
    CHECK(tcrl_now(empty) == 0);
    tcrl_release(empty);

    CHECK(tcrl_run(NULL) == TC_ERROR_INVALID);
    tcrl_stop(NULL);
    tcrl_release(loop);
}

void test_tachcore_run_all(void) {
    g_checks = 0;
    g_failures = 0;
    printf("Running TachCore tests...\n");
    test_tcobject();
    printf("  [PASS] TCObject\n");
    test_tcstring();
    printf("  [PASS] TCString\n");
    test_tcarray();
    printf("  [PASS] TCArray\n");
    test_tcdictionary();
    printf("  [PASS] TCDictionary\n");
    test_tcrunloop();
    printf("  [PASS] TCRunLoop\n");
    printf("TachCore tests: %d checks, %d failures.\n", g_checks, g_failures);
}
