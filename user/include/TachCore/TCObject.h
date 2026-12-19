/* tach - TachCore base object */
/* Refcounted object header shared by every TachCore type. */

#ifndef TACH_CORE_TC_OBJECT_H
#define TACH_CORE_TC_OBJECT_H

#include <tach.h>

/* Result codes shared by all TachCore APIs. Functions that return a
 * pointer report errors with NULL; functions that return int use these. */
#define TC_OK 0
#define TC_ERROR_INVALID (-1)   /* NULL or malformed argument */
#define TC_ERROR_NOMEM (-2)     /* allocator failure */
#define TC_ERROR_RANGE (-3)     /* index out of range */
#define TC_ERROR_NOT_FOUND (-4) /* key or object not present */
#define TC_ERROR_EXISTS (-5)    /* object already present */
#define TC_ERROR_TYPE (-6)      /* wrong type identifier */
#define TC_ERROR_STATE (-7)     /* operation invalid in this state */
#define TC_ERROR_UNSUPPORTED (-8)

/* Stable type identifiers. The numeric values are part of the ABI and
 * must never be reordered. */
typedef unsigned int TCTypeID;

#define TC_TYPE_NONE 0u
#define TC_TYPE_STRING 1u
#define TC_TYPE_ARRAY 2u
#define TC_TYPE_DICTIONARY 3u
#define TC_TYPE_RUN_LOOP 4u
#define TC_TYPE_EVENT_SOURCE 5u
#define TC_TYPE_TIMER 6u

/* Common header of every TachCore object. It is always the first member
 * of a concrete object, so a pointer to any object can be cast to
 * TCObject* and back without changing its value. */
typedef struct TCObject {
    TCTypeID type;
    unsigned int refcount;
    void (*release_hook)(struct TCObject* object);
} TCObject;

/* Initializes an object header with a refcount of one. The release hook
 * is the destructor for the concrete type and runs when the last
 * reference is dropped. */
void tco_init(TCObject* object, TCTypeID type,
              void (*release_hook)(TCObject* object));

TCTypeID tco_type(const TCObject* object);
unsigned int tco_refcount(const TCObject* object);
int tco_is_type(const TCObject* object, TCTypeID type);

/* Adds one reference. Returns the same object, or NULL when the object is
 * NULL or already fully released. */
TCObject* tco_retain(TCObject* object);

/* Drops one reference; the type's release hook runs at zero. Safe on
 * NULL and on an already released object header. */
void tco_release(TCObject* object);

#endif /* TACH_CORE_TC_OBJECT_H */
