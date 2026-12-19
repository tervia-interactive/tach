/* tach - TachCore dictionary */
/* Hash table mapping C-string keys to refcounted TachCore objects. */

#ifndef TACH_CORE_TC_DICTIONARY_H
#define TACH_CORE_TC_DICTIONARY_H

#include "TCObject.h"

typedef struct TCDictionary TCDictionary;

TCDictionary* tcdictionary_create(void);

TCDictionary* tcdictionary_retain(TCDictionary* dictionary);
void tcdictionary_release(TCDictionary* dictionary);

size_t tcdictionary_count(const TCDictionary* dictionary);
int tcdictionary_contains(const TCDictionary* dictionary, const char* key);

/* Stores value under key, copying the key and retaining the value. An
 * existing key keeps its slot and releases the old value. Returns TC_OK
 * or an error code; the dictionary is unchanged on failure. */
int tcdictionary_set(TCDictionary* dictionary, const char* key,
                     TCObject* value);

/* Borrowed value pointer, or NULL when the key is absent or the
 * dictionary is NULL. */
TCObject* tcdictionary_get(const TCDictionary* dictionary, const char* key);

int tcdictionary_remove(TCDictionary* dictionary, const char* key);
/* Releases every entry but keeps the allocated table. */
int tcdictionary_clear(TCDictionary* dictionary);

#endif /* TACH_CORE_TC_DICTIONARY_H */
