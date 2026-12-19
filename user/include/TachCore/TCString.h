/* tach - TachCore string */
/* Growable, NUL-terminated byte string. */

#ifndef TACH_CORE_TC_STRING_H
#define TACH_CORE_TC_STRING_H

#include "TCObject.h"

typedef struct TCString TCString;

/* Creates a string from a NUL-terminated C string. Returns NULL when the
 * text is NULL or the allocation fails. */
TCString* tcstring_create(const char* text);

/* Creates a string from an explicit byte range; the result is always NUL
 * terminated. bytes may be NULL only when length is zero. */
TCString* tcstring_create_with_length(const char* bytes, size_t length);

/* Creates an independent copy of another string. */
TCString* tcstring_copy(const TCString* string);

TCString* tcstring_retain(TCString* string);
void tcstring_release(TCString* string);

/* Length excludes the terminator; returns 0 for NULL. */
size_t tcstring_length(const TCString* string);

/* Borrowed pointer to the NUL-terminated bytes; NULL for NULL. */
const char* tcstring_cstr(const TCString* string);

/* Byte-wise equality. NULL compares unequal; returns 1 or 0. */
int tcstring_equals(const TCString* left, const TCString* right);
int tcstring_equals_cstr(const TCString* left, const char* right);

/* Appends text in place, growing the buffer when needed. Returns TC_OK or
 * TC_ERROR_INVALID/TC_ERROR_NOMEM; the string is unchanged on failure.
 * text must not point into this string's own buffer; use
 * tcstring_append_string() for self-appends. */
int tcstring_append(TCString* string, const char* text);
int tcstring_append_string(TCString* string, const TCString* other);

#endif /* TACH_CORE_TC_STRING_H */
