/* tach - TachCore implementation
 *
 * Single implementation file for the CoreFoundation-style userland
 * framework: refcounted base objects, strings, arrays, dictionaries and a
 * kqueue-shaped run loop. It only depends on the tach userland libc
 * declarations in <tach.h>; no libc headers are included.
 */

#include <tach.h>

#include "TachCore/TCObject.h"
#include "TachCore/TCString.h"
#include "TachCore/TCArray.h"
#include "TachCore/TCDictionary.h"
#include "TachCore/TCRunLoop.h"

/* Spare slots allocated when a container first grows. */
#define TC_GROWTH_MIN 4

/* Initial bucket count of a dictionary (always a power of two). */
#define TC_DICTIONARY_MIN_CAPACITY 8

/* State of a dictionary slot. */
#define TC_DICTIONARY_EMPTY 0
#define TC_DICTIONARY_USED 1
#define TC_DICTIONARY_TOMBSTONE 2

/* ---------------------------------------------------------------- TCObject */

void tco_init(TCObject* object, TCTypeID type,
              void (*release_hook)(TCObject* object)) {
    if (!object) return;
    object->type = type;
    object->refcount = 1;
    object->release_hook = release_hook;
}

TCTypeID tco_type(const TCObject* object) {
    return object ? object->type : TC_TYPE_NONE;
}

unsigned int tco_refcount(const TCObject* object) {
    return object ? object->refcount : 0;
}

int tco_is_type(const TCObject* object, TCTypeID type) {
    return object && object->type == type;
}

TCObject* tco_retain(TCObject* object) {
    if (!object || !object->refcount) return NULL;
    if (object->refcount != (unsigned int)-1) object->refcount++;
    return object;
}

void tco_release(TCObject* object) {
    if (!object || !object->refcount) return;
    object->refcount--;
    if (object->refcount == 0 && object->release_hook) {
        void (*hook)(TCObject*) = object->release_hook;
        object->release_hook = NULL;
        hook(object);
    }
}

/* ---------------------------------------------------------------- TCString */

struct TCString {
    TCObject base;
    size_t length;
    size_t capacity;
    char* bytes;
};

_Static_assert(__builtin_offsetof(TCString, base) == 0,
               "TCObject must be the first member of TCString");

static void tcstring_destroy(TCObject* object) {
    TCString* string = (TCString*)object;
    free(string->bytes);
    string->bytes = NULL;
    string->length = 0;
    string->capacity = 0;
    free(string);
}

TCString* tcstring_create_with_length(const char* bytes, size_t length) {
    if (!bytes && length) return NULL;
    if (length == (size_t)-1) return NULL;
    TCString* string = (TCString*)malloc(sizeof(TCString));
    if (!string) return NULL;
    char* copy = (char*)malloc(length + 1);
    if (!copy) {
        free(string);
        return NULL;
    }
    if (length) memcpy(copy, bytes, length);
    copy[length] = '\0';
    tco_init(&string->base, TC_TYPE_STRING, tcstring_destroy);
    string->length = length;
    string->capacity = length + 1;
    string->bytes = copy;
    return string;
}

TCString* tcstring_create(const char* text) {
    if (!text) return NULL;
    return tcstring_create_with_length(text, strlen(text));
}

TCString* tcstring_copy(const TCString* string) {
    if (!string) return NULL;
    return tcstring_create_with_length(string->bytes, string->length);
}

TCString* tcstring_retain(TCString* string) {
    return (TCString*)tco_retain((TCObject*)string);
}

void tcstring_release(TCString* string) {
    tco_release((TCObject*)string);
}

size_t tcstring_length(const TCString* string) {
    return string ? string->length : 0;
}

const char* tcstring_cstr(const TCString* string) {
    return string ? string->bytes : NULL;
}

int tcstring_equals(const TCString* left, const TCString* right) {
    if (!left || !right || left->length != right->length) return 0;
    return memcmp(left->bytes, right->bytes, left->length) == 0;
}

int tcstring_equals_cstr(const TCString* left, const char* right) {
    if (!left || !right) return 0;
    size_t length = strlen(right);
    return left->length == length &&
           memcmp(left->bytes, right, length) == 0;
}

static int tcstring_reserve(TCString* string, size_t needed) {
    if (needed <= string->capacity) return TC_OK;
    size_t capacity = string->capacity ? string->capacity : 1;
    while (capacity < needed) {
        if (capacity > (size_t)-1 / 2) {
            capacity = needed;
            break;
        }
        capacity *= 2;
    }
    char* grown = (char*)realloc(string->bytes, capacity);
    if (!grown) return TC_ERROR_NOMEM;
    string->bytes = grown;
    string->capacity = capacity;
    return TC_OK;
}

int tcstring_append(TCString* string, const char* text) {
    if (!string || !text) return TC_ERROR_INVALID;
    size_t extra = strlen(text);
    if (extra > (size_t)-1 - string->length - 1) return TC_ERROR_NOMEM;
    int result = tcstring_reserve(string, string->length + extra + 1);
    if (result != TC_OK) return result;
    memcpy(string->bytes + string->length, text, extra + 1);
    string->length += extra;
    return TC_OK;
}

int tcstring_append_string(TCString* string, const TCString* other) {
    if (!string || !other) return TC_ERROR_INVALID;
    if (other->length > (size_t)-1 - string->length - 1) return TC_ERROR_NOMEM;
    int result = tcstring_reserve(string, string->length + other->length + 1);
    if (result != TC_OK) return result;
    memcpy(string->bytes + string->length, other->bytes, other->length + 1);
    string->length += other->length;
    return TC_OK;
}

/* ----------------------------------------------------------------- TCArray */

struct TCArray {
    TCObject base;
    size_t count;
    size_t capacity;
    TCObject** items;
};

_Static_assert(__builtin_offsetof(TCArray, base) == 0,
               "TCObject must be the first member of TCArray");

static void tcarray_destroy(TCObject* object) {
    TCArray* array = (TCArray*)object;
    for (size_t i = 0; i < array->count; i++) tco_release(array->items[i]);
    free(array->items);
    free(array);
}

TCArray* tcarray_create_with_capacity(size_t capacity) {
    TCArray* array = (TCArray*)malloc(sizeof(TCArray));
    if (!array) return NULL;
    TCObject** items = NULL;
    if (capacity) {
        if (capacity > (size_t)-1 / sizeof(TCObject*)) {
            free(array);
            return NULL;
        }
        items = (TCObject**)malloc(capacity * sizeof(TCObject*));
        if (!items) {
            free(array);
            return NULL;
        }
    }
    tco_init(&array->base, TC_TYPE_ARRAY, tcarray_destroy);
    array->count = 0;
    array->capacity = capacity;
    array->items = items;
    return array;
}

TCArray* tcarray_create(void) {
    return tcarray_create_with_capacity(TC_GROWTH_MIN);
}

TCArray* tcarray_retain(TCArray* array) {
    return (TCArray*)tco_retain((TCObject*)array);
}

void tcarray_release(TCArray* array) {
    tco_release((TCObject*)array);
}

size_t tcarray_count(const TCArray* array) {
    return array ? array->count : 0;
}

size_t tcarray_capacity(const TCArray* array) {
    return array ? array->capacity : 0;
}

TCObject* tcarray_get(const TCArray* array, size_t index) {
    if (!array || index >= array->count) return NULL;
    return array->items[index];
}

int tcarray_contains(const TCArray* array, const TCObject* value) {
    if (!array || !value) return 0;
    for (size_t i = 0; i < array->count; i++)
        if (array->items[i] == value) return 1;
    return 0;
}

static int tcarray_reserve(TCArray* array, size_t needed) {
    if (needed <= array->capacity) return TC_OK;
    size_t capacity = array->capacity ? array->capacity : TC_GROWTH_MIN;
    while (capacity < needed) {
        if (capacity > (size_t)-1 / 2) {
            capacity = needed;
            break;
        }
        capacity *= 2;
    }
    if (capacity > (size_t)-1 / sizeof(TCObject*)) return TC_ERROR_NOMEM;
    TCObject** grown =
        (TCObject**)realloc(array->items, capacity * sizeof(TCObject*));
    if (!grown) return TC_ERROR_NOMEM;
    array->items = grown;
    array->capacity = capacity;
    return TC_OK;
}

int tcarray_append(TCArray* array, TCObject* value) {
    if (!array || !value) return TC_ERROR_INVALID;
    int result = tcarray_reserve(array, array->count + 1);
    if (result != TC_OK) return result;
    TCObject* retained = tco_retain(value);
    if (!retained) return TC_ERROR_INVALID;
    array->items[array->count] = retained;
    array->count++;
    return TC_OK;
}

int tcarray_insert(TCArray* array, size_t index, TCObject* value) {
    if (!array) return TC_ERROR_INVALID;
    if (index > array->count) return TC_ERROR_RANGE;
    if (!value) return TC_ERROR_INVALID;
    int result = tcarray_reserve(array, array->count + 1);
    if (result != TC_OK) return result;
    TCObject* retained = tco_retain(value);
    if (!retained) return TC_ERROR_INVALID;
    for (size_t i = array->count; i > index; i--)
        array->items[i] = array->items[i - 1];
    array->items[index] = retained;
    array->count++;
    return TC_OK;
}

int tcarray_set(TCArray* array, size_t index, TCObject* value) {
    if (!array || !value) return TC_ERROR_INVALID;
    if (index >= array->count) return TC_ERROR_RANGE;
    TCObject* retained = tco_retain(value);
    if (!retained) return TC_ERROR_INVALID;
    TCObject* previous = array->items[index];
    array->items[index] = retained;
    tco_release(previous);
    return TC_OK;
}

int tcarray_remove(TCArray* array, size_t index) {
    if (!array) return TC_ERROR_INVALID;
    if (index >= array->count) return TC_ERROR_RANGE;
    TCObject* removed = array->items[index];
    for (size_t i = index + 1; i < array->count; i++)
        array->items[i - 1] = array->items[i];
    array->count--;
    array->items[array->count] = NULL;
    tco_release(removed);
    return TC_OK;
}

int tcarray_remove_all(TCArray* array) {
    if (!array) return TC_ERROR_INVALID;
    for (size_t i = 0; i < array->count; i++) {
        tco_release(array->items[i]);
        array->items[i] = NULL;
    }
    array->count = 0;
    return TC_OK;
}

/* ------------------------------------------------------------ TCDictionary */

struct TCDictionaryEntry {
    TCString* key;
    TCObject* value;
    unsigned int hash;
    unsigned char state;
};

struct TCDictionary {
    TCObject base;
    size_t count;   /* live entries */
    size_t used;    /* live entries plus tombstones */
    size_t capacity;/* power of two */
    struct TCDictionaryEntry* entries;
};

_Static_assert(__builtin_offsetof(TCDictionary, base) == 0,
               "TCObject must be the first member of TCDictionary");

static unsigned int tcdictionary_hash(const char* key) {
    /* FNV-1a in 32-bit arithmetic: identical results on 32 and 64 bit. */
    unsigned int hash = 2166136261u;
    for (const unsigned char* cursor = (const unsigned char*)key;
         *cursor; cursor++) {
        hash ^= (unsigned int)*cursor;
        hash *= 16777619u;
    }
    return hash;
}

static void tcdictionary_destroy(TCObject* object) {
    TCDictionary* dictionary = (TCDictionary*)object;
    for (size_t i = 0; i < dictionary->capacity; i++) {
        if (dictionary->entries[i].state != TC_DICTIONARY_USED) continue;
        tcstring_release(dictionary->entries[i].key);
        tco_release(dictionary->entries[i].value);
    }
    free(dictionary->entries);
    free(dictionary);
}

TCDictionary* tcdictionary_create(void) {
    TCDictionary* dictionary = (TCDictionary*)malloc(sizeof(TCDictionary));
    if (!dictionary) return NULL;
    size_t capacity = TC_DICTIONARY_MIN_CAPACITY;
    struct TCDictionaryEntry* entries =
        (struct TCDictionaryEntry*)malloc(capacity * sizeof(*entries));
    if (!entries) {
        free(dictionary);
        return NULL;
    }
    memset(entries, 0, capacity * sizeof(*entries));
    tco_init(&dictionary->base, TC_TYPE_DICTIONARY, tcdictionary_destroy);
    dictionary->count = 0;
    dictionary->used = 0;
    dictionary->capacity = capacity;
    dictionary->entries = entries;
    return dictionary;
}

TCDictionary* tcdictionary_retain(TCDictionary* dictionary) {
    return (TCDictionary*)tco_retain((TCObject*)dictionary);
}

void tcdictionary_release(TCDictionary* dictionary) {
    tco_release((TCObject*)dictionary);
}

size_t tcdictionary_count(const TCDictionary* dictionary) {
    return dictionary ? dictionary->count : 0;
}

/* Returns the entry holding key, or the first reusable slot when the key
 * is absent. found is set to 1 only when the key exists. */
static struct TCDictionaryEntry* tcdictionary_slot(
    const TCDictionary* dictionary, const char* key, unsigned int hash,
    int* found) {
    size_t mask = dictionary->capacity - 1;
    size_t index = (size_t)hash & mask;
    struct TCDictionaryEntry* reusable = NULL;
    *found = 0;
    for (size_t probes = 0; probes < dictionary->capacity; probes++) {
        struct TCDictionaryEntry* entry = &dictionary->entries[index];
        if (entry->state == TC_DICTIONARY_EMPTY)
            return reusable ? reusable : entry;
        if (entry->state == TC_DICTIONARY_TOMBSTONE) {
            if (!reusable) reusable = entry;
        } else if (entry->hash == hash && entry->key &&
                   tcstring_equals_cstr(entry->key, key)) {
            *found = 1;
            return entry;
        }
        index = (index + 1) & mask;
    }
    return reusable;
}

static int tcdictionary_rehash(TCDictionary* dictionary, size_t capacity) {
    if (capacity > (size_t)-1 / sizeof(struct TCDictionaryEntry))
        return TC_ERROR_NOMEM;
    struct TCDictionaryEntry* entries =
        (struct TCDictionaryEntry*)malloc(capacity * sizeof(*entries));
    if (!entries) return TC_ERROR_NOMEM;
    memset(entries, 0, capacity * sizeof(*entries));
    struct TCDictionaryEntry* previous = dictionary->entries;
    size_t previous_capacity = dictionary->capacity;
    dictionary->entries = entries;
    dictionary->capacity = capacity;
    dictionary->used = dictionary->count;
    size_t mask = capacity - 1;
    for (size_t i = 0; i < previous_capacity; i++) {
        if (previous[i].state != TC_DICTIONARY_USED) continue;
        size_t index = (size_t)previous[i].hash & mask;
        while (dictionary->entries[index].state == TC_DICTIONARY_USED)
            index = (index + 1) & mask;
        dictionary->entries[index] = previous[i];
    }
    free(previous);
    return TC_OK;
}

static int tcdictionary_reserve(TCDictionary* dictionary) {
    if ((dictionary->used + 1) * 4 <= dictionary->capacity * 3) return TC_OK;
    size_t capacity = dictionary->capacity;
    if (dictionary->count * 4 >= capacity * 3) {
        if (capacity > (size_t)-1 / 2) return TC_ERROR_NOMEM;
        capacity *= 2;
    }
    return tcdictionary_rehash(dictionary, capacity);
}

int tcdictionary_set(TCDictionary* dictionary, const char* key,
                     TCObject* value) {
    if (!dictionary || !key || !value) return TC_ERROR_INVALID;
    int result = tcdictionary_reserve(dictionary);
    if (result != TC_OK) return result;
    unsigned int hash = tcdictionary_hash(key);
    int found = 0;
    struct TCDictionaryEntry* entry =
        tcdictionary_slot(dictionary, key, hash, &found);
    if (!entry) return TC_ERROR_NOMEM;
    TCObject* retained = tco_retain(value);
    if (!retained) return TC_ERROR_INVALID;
    if (found) {
        tco_release(entry->value);
        entry->value = retained;
        return TC_OK;
    }
    TCString* key_copy = tcstring_create(key);
    if (!key_copy) {
        tco_release(retained);
        return TC_ERROR_NOMEM;
    }
    if (entry->state != TC_DICTIONARY_TOMBSTONE) dictionary->used++;
    entry->key = key_copy;
    entry->value = retained;
    entry->hash = hash;
    entry->state = TC_DICTIONARY_USED;
    dictionary->count++;
    return TC_OK;
}

TCObject* tcdictionary_get(const TCDictionary* dictionary, const char* key) {
    if (!dictionary || !key) return NULL;
    int found = 0;
    struct TCDictionaryEntry* entry = tcdictionary_slot(
        dictionary, key, tcdictionary_hash(key), &found);
    return found ? entry->value : NULL;
}

int tcdictionary_contains(const TCDictionary* dictionary, const char* key) {
    return tcdictionary_get(dictionary, key) != NULL;
}

int tcdictionary_remove(TCDictionary* dictionary, const char* key) {
    if (!dictionary || !key) return TC_ERROR_INVALID;
    int found = 0;
    struct TCDictionaryEntry* entry = tcdictionary_slot(
        dictionary, key, tcdictionary_hash(key), &found);
    if (!found) return TC_ERROR_NOT_FOUND;
    tcstring_release(entry->key);
    tco_release(entry->value);
    entry->key = NULL;
    entry->value = NULL;
    entry->state = TC_DICTIONARY_TOMBSTONE;
    dictionary->count--;
    return TC_OK;
}

int tcdictionary_clear(TCDictionary* dictionary) {
    if (!dictionary) return TC_ERROR_INVALID;
    for (size_t i = 0; i < dictionary->capacity; i++) {
        if (dictionary->entries[i].state != TC_DICTIONARY_USED) continue;
        tcstring_release(dictionary->entries[i].key);
        tco_release(dictionary->entries[i].value);
    }
    memset(dictionary->entries, 0,
           dictionary->capacity * sizeof(*dictionary->entries));
    dictionary->count = 0;
    dictionary->used = 0;
    return TC_OK;
}

/* ---------------------------------------------------------------- TCRunLoop */

struct TCEventSource {
    TCObject base;
    int fd;
    unsigned int events;
    TCEventSourceCallback callback;
    void* context;
    int active;
};

struct TCTimer {
    TCObject base;
    TCTimeInterval fire_date;
    TCTimeInterval interval;
    TCTimerCallback callback;
    void* context;
    int active;
};

struct TCRunLoop {
    TCObject base;
    TCRunLoopBackend* backend;
    TCTimeInterval now;
    TCClockFunction clock;
    void* clock_context;
    int running;
    int stop_requested;
    TCArray* sources;
    TCArray* timers;
};

_Static_assert(__builtin_offsetof(TCRunLoop, base) == 0,
               "TCObject must be the first member of TCRunLoop");
_Static_assert(__builtin_offsetof(TCEventSource, base) == 0,
               "TCObject must be the first member of TCEventSource");
_Static_assert(__builtin_offsetof(TCTimer, base) == 0,
               "TCObject must be the first member of TCTimer");

/* ------------------------------------------------------- polling backend */

static int tc_polling_init(TCRunLoopBackend* backend, TCRunLoop* loop) {
    (void)backend;
    (void)loop;
    return TC_OK;
}

static void tc_polling_shutdown(TCRunLoopBackend* backend) {
    (void)backend;
}

static int tc_polling_add_source(TCRunLoopBackend* backend,
                                 TCEventSource* source) {
    (void)backend;
    (void)source;
    return TC_OK;
}

static int tc_polling_remove_source(TCRunLoopBackend* backend,
                                    TCEventSource* source) {
    (void)backend;
    (void)source;
    return TC_OK;
}

static int tc_polling_wait(TCRunLoopBackend* backend, TCEvent* events,
                           int max_events, TCTimeInterval timeout,
                           TCTimeInterval* elapsed) {
    (void)backend;
    (void)events;
    (void)max_events;
    /* Without a readiness primitive the fallback can only burn the
     * timeout and let timers fire. A forever wait would spin, so report
     * that the descriptor-only case is unsupported. */
    if (timeout == TC_TIME_FOREVER) return TC_ERROR_UNSUPPORTED;
    if (elapsed) *elapsed = timeout;
    return 0;
}

static TCRunLoopBackend g_polling_backend = {
    "polling",
    tc_polling_init,
    tc_polling_shutdown,
    tc_polling_add_source,
    tc_polling_remove_source,
    tc_polling_wait
};

/* -------------------------------------------------------- kqueue backend */

#ifdef TACH_HAVE_KQUEUE

typedef struct TCKqueueBackend {
    TCRunLoopBackend base; /* must be first */
    int queue;
} TCKqueueBackend;

_Static_assert(__builtin_offsetof(TCKqueueBackend, base) == 0,
               "TCRunLoopBackend must be the first member of TCKqueueBackend");

static int tc_kqueue_init(TCRunLoopBackend* backend, TCRunLoop* loop) {
    TCKqueueBackend* self = (TCKqueueBackend*)backend;
    (void)loop;
    self->queue = kqueue_create();
    return self->queue < 0 ? TC_ERROR_INVALID : TC_OK;
}

static void tc_kqueue_shutdown(TCRunLoopBackend* backend) {
    TCKqueueBackend* self = (TCKqueueBackend*)backend;
    if (self->queue >= 0) {
        kqueue_close(self->queue);
        self->queue = -1;
    }
}

static int tc_kqueue_change(TCRunLoopBackend* backend, TCEventSource* source,
                            __UINT16_TYPE__ flags) {
    TCKqueueBackend* self = (TCKqueueBackend*)backend;
    kevent_t changes[2];
    int count = 0;
    memset(changes, 0, sizeof(changes));
    if (source->events & TC_EVENT_READ) {
        changes[count].ident = (__UINTPTR_TYPE__)(unsigned int)source->fd;
        changes[count].filter = EVFILT_READ;
        changes[count].flags = flags;
        changes[count].udata = source;
        count++;
    }
    if (source->events & TC_EVENT_WRITE) {
        changes[count].ident = (__UINTPTR_TYPE__)(unsigned int)source->fd;
        changes[count].filter = EVFILT_WRITE;
        changes[count].flags = flags;
        changes[count].udata = source;
        count++;
    }
    if (!count) return TC_ERROR_INVALID;
    if (kevent(self->queue, changes, count, NULL, 0, NULL) < 0)
        return TC_ERROR_INVALID;
    return TC_OK;
}

static int tc_kqueue_add_source(TCRunLoopBackend* backend,
                                TCEventSource* source) {
    return tc_kqueue_change(backend, source, EV_ADD | EV_ENABLE);
}

static int tc_kqueue_remove_source(TCRunLoopBackend* backend,
                                   TCEventSource* source) {
    return tc_kqueue_change(backend, source, EV_DELETE);
}

static int tc_kqueue_wait(TCRunLoopBackend* backend, TCEvent* events,
                          int max_events, TCTimeInterval timeout,
                          TCTimeInterval* elapsed) {
    TCKqueueBackend* self = (TCKqueueBackend*)backend;
    if (elapsed) *elapsed = 0;
    if (!events || max_events <= 0) return TC_ERROR_INVALID;
    int capacity = max_events < TC_RUNLOOP_MAX_EVENTS
                       ? max_events
                       : TC_RUNLOOP_MAX_EVENTS;
    kevent_t ready[TC_RUNLOOP_MAX_EVENTS];
    memset(ready, 0, sizeof(ready));

    /* The kernel kevent() takes a struct timespec-like timeout. The two
     * long fields match the kernel layout on i686 and x86_64. */
    struct tc_kqueue_timeout {
        long seconds;
        long nanoseconds;
    } timeout_value;
    void* timeout_pointer = NULL;
    if (timeout != TC_TIME_FOREVER) {
        timeout_value.seconds = (long)(timeout / 1000u);
        timeout_value.nanoseconds = (long)((timeout % 1000u) * 1000000u);
        timeout_pointer = &timeout_value;
    }

    int count = kevent(self->queue, NULL, 0, ready, capacity, timeout_pointer);
    if (count < 0) return TC_ERROR_INVALID;
    if (count == 0 && timeout != TC_TIME_FOREVER && elapsed)
        *elapsed = timeout;

    int produced = 0;
    for (int i = 0; i < count; i++) {
        unsigned int flags = 0;
        if (ready[i].filter == EVFILT_READ) flags = TC_EVENT_READ;
        else if (ready[i].filter == EVFILT_WRITE) flags = TC_EVENT_WRITE;
        else continue;
        events[produced].source = (TCEventSource*)ready[i].udata;
        events[produced].events = flags;
        produced++;
    }
    return produced;
}

static TCKqueueBackend g_kqueue_backend = {
    {"kqueue", tc_kqueue_init, tc_kqueue_shutdown, tc_kqueue_add_source,
     tc_kqueue_remove_source, tc_kqueue_wait},
    -1
};

TCRunLoopBackend* tcrl_kqueue_backend(void) {
    return &g_kqueue_backend.base;
}

#endif /* TACH_HAVE_KQUEUE */

/* ------------------------------------------------------ event sources */

static void tceventsource_destroy(TCObject* object) {
    TCEventSource* source = (TCEventSource*)object;
    source->fd = -1;
    source->active = 0;
    free(source);
}

TCEventSource* tceventsource_create(int fd, unsigned int events,
                                    TCEventSourceCallback callback,
                                    void* context) {
    if (fd < 0) return NULL;
    if (!events || (events & ~(TC_EVENT_READ | TC_EVENT_WRITE))) return NULL;
    TCEventSource* source = (TCEventSource*)malloc(sizeof(TCEventSource));
    if (!source) return NULL;
    tco_init(&source->base, TC_TYPE_EVENT_SOURCE, tceventsource_destroy);
    source->fd = fd;
    source->events = events;
    source->callback = callback;
    source->context = context;
    source->active = 0;
    return source;
}

TCEventSource* tceventsource_retain(TCEventSource* source) {
    return (TCEventSource*)tco_retain((TCObject*)source);
}

void tceventsource_release(TCEventSource* source) {
    tco_release((TCObject*)source);
}

int tceventsource_fd(const TCEventSource* source) {
    return source ? source->fd : -1;
}

unsigned int tceventsource_events(const TCEventSource* source) {
    return source ? source->events : 0;
}

/* ---------------------------------------------------------------- timers */

static void tctimer_destroy(TCObject* object) {
    TCTimer* timer = (TCTimer*)object;
    timer->active = 0;
    free(timer);
}

TCTimer* tctimer_create(TCTimeInterval fire_date, TCTimeInterval interval,
                        TCTimerCallback callback, void* context) {
    TCTimer* timer = (TCTimer*)malloc(sizeof(TCTimer));
    if (!timer) return NULL;
    tco_init(&timer->base, TC_TYPE_TIMER, tctimer_destroy);
    timer->fire_date = fire_date;
    timer->interval = interval;
    timer->callback = callback;
    timer->context = context;
    timer->active = 0;
    return timer;
}

TCTimer* tctimer_retain(TCTimer* timer) {
    return (TCTimer*)tco_retain((TCObject*)timer);
}

void tctimer_release(TCTimer* timer) {
    tco_release((TCObject*)timer);
}

TCTimeInterval tctimer_fire_date(const TCTimer* timer) {
    return timer ? timer->fire_date : 0;
}

int tctimer_set_fire_date(TCTimer* timer, TCTimeInterval fire_date) {
    if (!timer) return TC_ERROR_INVALID;
    timer->fire_date = fire_date;
    return TC_OK;
}

/* --------------------------------------------------------------- run loop */

static void tcrl_destroy_object(TCObject* object) {
    TCRunLoop* loop = (TCRunLoop*)object;
    if (loop->sources) {
        while (tcarray_count(loop->sources) > 0) {
            size_t last = tcarray_count(loop->sources) - 1;
            TCEventSource* source =
                (TCEventSource*)tcarray_get(loop->sources, last);
            source->active = 0;
            if (loop->backend && loop->backend->remove_source)
                (void)loop->backend->remove_source(loop->backend, source);
            (void)tcarray_remove(loop->sources, last);
        }
        tcarray_release(loop->sources);
    }
    if (loop->timers) {
        while (tcarray_count(loop->timers) > 0) {
            size_t last = tcarray_count(loop->timers) - 1;
            TCTimer* timer = (TCTimer*)tcarray_get(loop->timers, last);
            timer->active = 0;
            (void)tcarray_remove(loop->timers, last);
        }
        tcarray_release(loop->timers);
    }
    if (loop->backend && loop->backend->shutdown)
        loop->backend->shutdown(loop->backend);
    free(loop);
}

TCRunLoop* tcrl_create_with_backend(TCRunLoopBackend* backend) {
    if (!backend) return NULL;
    TCRunLoop* loop = (TCRunLoop*)malloc(sizeof(TCRunLoop));
    if (!loop) return NULL;
    loop->sources = tcarray_create();
    loop->timers = tcarray_create();
    if (!loop->sources || !loop->timers) {
        if (loop->sources) tcarray_release(loop->sources);
        if (loop->timers) tcarray_release(loop->timers);
        free(loop);
        return NULL;
    }
    tco_init(&loop->base, TC_TYPE_RUN_LOOP, tcrl_destroy_object);
    loop->backend = backend;
    loop->now = 0;
    loop->clock = NULL;
    loop->clock_context = NULL;
    loop->running = 0;
    loop->stop_requested = 0;
    if (backend->init && backend->init(backend, loop) != TC_OK) {
        tcarray_release(loop->sources);
        tcarray_release(loop->timers);
        free(loop);
        return NULL;
    }
    return loop;
}

TCRunLoop* tcrl_create(void) {
    return tcrl_create_with_backend(&g_polling_backend);
}

TCRunLoop* tcrl_retain(TCRunLoop* loop) {
    return (TCRunLoop*)tco_retain((TCObject*)loop);
}

void tcrl_release(TCRunLoop* loop) {
    tco_release((TCObject*)loop);
}

void tcrl_destroy(TCRunLoop* loop) {
    tco_release((TCObject*)loop);
}

TCTimeInterval tcrl_now(const TCRunLoop* loop) {
    return loop ? loop->now : 0;
}

void tcrl_set_clock(TCRunLoop* loop, TCClockFunction clock, void* context) {
    if (!loop) return;
    loop->clock = clock;
    loop->clock_context = context;
}

void tcrl_stop(TCRunLoop* loop) {
    if (!loop) return;
    loop->stop_requested = 1;
}

/* Returns the index of object in array, or (size_t)-1. */
static size_t tcrl_find(const TCArray* array, const TCObject* object) {
    size_t count = tcarray_count(array);
    for (size_t i = 0; i < count; i++)
        if (tcarray_get(array, i) == object) return i;
    return (size_t)-1;
}

int tcrl_add_source(TCRunLoop* loop, TCEventSource* source) {
    if (!loop || !source) return TC_ERROR_INVALID;
    if (source->fd < 0) return TC_ERROR_INVALID;
    if (!source->events ||
        (source->events & ~(TC_EVENT_READ | TC_EVENT_WRITE)))
        return TC_ERROR_INVALID;
    if (source->active) return TC_ERROR_STATE;
    if (tcrl_find(loop->sources, (TCObject*)source) != (size_t)-1)
        return TC_ERROR_EXISTS;
    if (loop->backend && loop->backend->add_source) {
        int result = loop->backend->add_source(loop->backend, source);
        if (result != TC_OK) return result;
    }
    int result = tcarray_append(loop->sources, (TCObject*)source);
    if (result != TC_OK) {
        if (loop->backend && loop->backend->remove_source)
            (void)loop->backend->remove_source(loop->backend, source);
        return result;
    }
    source->active = 1;
    return TC_OK;
}

int tcrl_remove_source(TCRunLoop* loop, TCEventSource* source) {
    if (!loop || !source) return TC_ERROR_INVALID;
    size_t index = tcrl_find(loop->sources, (TCObject*)source);
    if (index == (size_t)-1) return TC_ERROR_NOT_FOUND;
    if (loop->backend && loop->backend->remove_source)
        (void)loop->backend->remove_source(loop->backend, source);
    source->active = 0;
    return tcarray_remove(loop->sources, index);
}

int tcrl_add_timer(TCRunLoop* loop, TCTimer* timer) {
    if (!loop || !timer) return TC_ERROR_INVALID;
    if (timer->active) return TC_ERROR_STATE;
    if (tcrl_find(loop->timers, (TCObject*)timer) != (size_t)-1)
        return TC_ERROR_EXISTS;
    int result = tcarray_append(loop->timers, (TCObject*)timer);
    if (result != TC_OK) return result;
    timer->active = 1;
    return TC_OK;
}

int tcrl_remove_timer(TCRunLoop* loop, TCTimer* timer) {
    if (!loop || !timer) return TC_ERROR_INVALID;
    size_t index = tcrl_find(loop->timers, (TCObject*)timer);
    if (index == (size_t)-1) return TC_ERROR_NOT_FOUND;
    timer->active = 0;
    return tcarray_remove(loop->timers, index);
}

static TCTimeInterval tcrl_next_timeout(const TCRunLoop* loop,
                                        TCTimeInterval deadline) {
    TCTimeInterval timeout = deadline;
    size_t count = tcarray_count(loop->timers);
    for (size_t i = 0; i < count; i++) {
        const TCTimer* timer = (const TCTimer*)tcarray_get(loop->timers, i);
        TCTimeInterval wait =
            timer->fire_date > loop->now ? timer->fire_date - loop->now : 0;
        if (wait < timeout) timeout = wait;
    }
    return timeout;
}

static void tcrl_fire_timers(TCRunLoop* loop) {
    TCTimer* due[TC_RUNLOOP_MAX_EVENTS];
    int count = 0;
    size_t timer_count = tcarray_count(loop->timers);
    for (size_t i = 0; i < timer_count && count < TC_RUNLOOP_MAX_EVENTS; i++) {
        TCTimer* timer = (TCTimer*)tcarray_get(loop->timers, i);
        if (timer->fire_date <= loop->now) {
            tco_retain((TCObject*)timer);
            due[count++] = timer;
        }
    }
    for (int i = 0; i < count; i++) {
        TCTimer* timer = due[i];
        /* An earlier callback may have removed this timer. */
        if (tcrl_find(loop->timers, (TCObject*)timer) == (size_t)-1) {
            tco_release((TCObject*)timer);
            continue;
        }
        int repeats = timer->interval > 0;
        if (repeats) {
            if (timer->interval > (TCTimeInterval)-1 - loop->now)
                timer->fire_date = (TCTimeInterval)-1;
            else
                timer->fire_date = loop->now + timer->interval;
        }
        if (timer->callback) timer->callback(timer, timer->context);
        if (!repeats) (void)tcrl_remove_timer(loop, timer);
        tco_release((TCObject*)timer);
        if (loop->stop_requested) break;
    }
}

static void tcrl_dispatch_events(TCRunLoop* loop, TCEvent* events,
                                 int count) {
    for (int i = 0; i < count; i++) {
        if (!events[i].source) continue;
        /* Only dispatch sources still registered: a previous callback may
         * have removed (and released) one from this batch. */
        if (tcrl_find(loop->sources, (TCObject*)events[i].source) ==
            (size_t)-1)
            continue;
        TCEventSource* source = events[i].source;
        tco_retain((TCObject*)source);
        if (source->callback)
            source->callback(source, events[i].events, source->context);
        tco_release((TCObject*)source);
        if (loop->stop_requested) break;
    }
}

static int tcrl_run_loop(TCRunLoop* loop, TCTimeInterval deadline) {
    if (!loop) return TC_ERROR_INVALID;
    if (loop->running) return TC_ERROR_STATE;
    loop->running = 1;
    loop->stop_requested = 0;
    tco_retain((TCObject*)loop);

    int result = TC_OK;
    TCEvent events[TC_RUNLOOP_MAX_EVENTS];
    for (;;) {
        if (loop->stop_requested) break;
        if (loop->clock) loop->now = loop->clock(loop->clock_context);

        tcrl_fire_timers(loop);
        if (loop->stop_requested) break;
        if (deadline != TC_TIME_FOREVER && loop->now >= deadline) break;
        if (tcarray_count(loop->sources) == 0 &&
            tcarray_count(loop->timers) == 0)
            break;

        TCTimeInterval timeout = tcrl_next_timeout(loop, deadline);
        TCTimeInterval elapsed = 0;
        int count = TC_ERROR_UNSUPPORTED;
        if (loop->backend && loop->backend->wait)
            count = loop->backend->wait(loop->backend, events,
                                        TC_RUNLOOP_MAX_EVENTS, timeout,
                                        &elapsed);
        if (count < 0) {
            result = count;
            break;
        }
        if (!loop->clock) {
            if (elapsed > (TCTimeInterval)-1 - loop->now)
                loop->now = (TCTimeInterval)-1;
            else
                loop->now += elapsed;
        }
        if (count > 0) tcrl_dispatch_events(loop, events, count);
    }

    loop->running = 0;
    tco_release((TCObject*)loop);
    return result;
}

int tcrl_run(TCRunLoop* loop) {
    return tcrl_run_loop(loop, TC_TIME_FOREVER);
}

int tcrl_run_until(TCRunLoop* loop, TCTimeInterval deadline) {
    return tcrl_run_loop(loop, deadline);
}
