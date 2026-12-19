/* tach - TachCore array */
/* Ordered, growable array of refcounted TachCore objects. */

#ifndef TACH_CORE_TC_ARRAY_H
#define TACH_CORE_TC_ARRAY_H

#include "TCObject.h"

typedef struct TCArray TCArray;

/* Creates an empty array. The capacity variant preallocates storage. */
TCArray* tcarray_create(void);
TCArray* tcarray_create_with_capacity(size_t capacity);

TCArray* tcarray_retain(TCArray* array);
void tcarray_release(TCArray* array);

size_t tcarray_count(const TCArray* array);
size_t tcarray_capacity(const TCArray* array);

/* Borrowed element pointer; NULL for NULL array or out-of-range index. */
TCObject* tcarray_get(const TCArray* array, size_t index);
int tcarray_contains(const TCArray* array, const TCObject* value);

/* Elements are retained by the array. Append/insert/set return TC_OK or
 * an error code and leave the array unchanged on failure. */
int tcarray_append(TCArray* array, TCObject* value);
int tcarray_insert(TCArray* array, size_t index, TCObject* value);
/* Replaces the element at index, releasing the previous one. */
int tcarray_set(TCArray* array, size_t index, TCObject* value);
int tcarray_remove(TCArray* array, size_t index);
/* Releases every element but keeps the allocated capacity. */
int tcarray_remove_all(TCArray* array);

#endif /* TACH_CORE_TC_ARRAY_H */
