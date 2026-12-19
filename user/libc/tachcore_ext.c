/*
 * user/libc/tachcore_ext.c - TachCore extensions: TCData, TCNumber
 * Copyright 2026 Tervia Interactive™
 * Licensed under Apache License 2.0
 */

#define TC_TYPE_DATA    7u
#define TC_TYPE_NUMBER  8u
#define TC_OK             0
#define TC_ERROR_INVALID (-1)
#define TC_ERROR_NOMEM   (-2)

typedef struct TCData {
    unsigned int type, refcount;
    void (*release_hook)(struct TCData*);
    unsigned char* bytes;
    unsigned int length, capacity;
} TCData;

static void tcdata_dealloc(TCData* data) {
    if (data->bytes) free(data->bytes);
}

TCData* tcdata_create(const void* bytes, unsigned int length) {
    TCData* data = (TCData*)malloc(sizeof(TCData));
    if (!data) return 0;
    data->type = TC_TYPE_DATA;
    data->refcount = 1;
    data->release_hook = tcdata_dealloc;
    data->capacity = length ? length : 16;
    data->bytes = (unsigned char*)malloc(data->capacity);
    if (!data->bytes) { free(data); return 0; }
    if (bytes && length)
        for (unsigned int i = 0; i < length; i++)
            data->bytes[i] = ((const unsigned char*)bytes)[i];
    data->length = length;
    return data;
}

TCData* tcdata_retain(TCData* data) {
    if (data) data->refcount++;
    return data;
}

void tcdata_release(TCData* data) {
    if (!data) return;
    if (data->refcount > 0) data->refcount--;
    if (data->refcount == 0 && data->release_hook)
        data->release_hook(data);
}

unsigned int tcdata_length(const TCData* data) {
    return data ? data->length : 0;
}

const unsigned char* tcdata_bytes(const TCData* data) {
    return data ? data->bytes : 0;
}

int tcdata_append(TCData* data, const void* bytes, unsigned int length) {
    if (!data || (!bytes && length)) return TC_ERROR_INVALID;
    if (data->length + length > data->capacity) {
        unsigned int new_cap = data->capacity * 2;
        while (new_cap < data->length + length) new_cap *= 2;
        unsigned char* nb = (unsigned char*)malloc(new_cap);
        if (!nb) return TC_ERROR_NOMEM;
        for (unsigned int i = 0; i < data->length; i++) nb[i] = data->bytes[i];
        free(data->bytes);
        data->bytes = nb;
        data->capacity = new_cap;
    }
    for (unsigned int i = 0; i < length; i++)
        data->bytes[data->length + i] = ((const unsigned char*)bytes)[i];
    data->length += length;
    return TC_OK;
}

typedef struct TCNumber {
    unsigned int type, refcount;
    void (*release_hook)(struct TCNumber*);
    union { long long integer; double floating; } value;
    int is_floating;
} TCNumber;

TCNumber* tcnumber_create_integer(long long value) {
    TCNumber* num = (TCNumber*)malloc(sizeof(TCNumber));
    if (!num) return 0;
    num->type = TC_TYPE_NUMBER;
    num->refcount = 1;
    num->release_hook = 0;
    num->value.integer = value;
    num->is_floating = 0;
    return num;
}

TCNumber* tcnumber_create_double(double value) {
    TCNumber* num = (TCNumber*)malloc(sizeof(TCNumber));
    if (!num) return 0;
    num->type = TC_TYPE_NUMBER;
    num->refcount = 1;
    num->release_hook = 0;
    num->value.floating = value;
    num->is_floating = 1;
    return num;
}

TCNumber* tcnumber_retain(TCNumber* num) {
    if (num) num->refcount++;
    return num;
}

void tcnumber_release(TCNumber* num) {
    if (!num) return;
    if (num->refcount > 0) num->refcount--;
    if (num->refcount == 0 && num->release_hook) free(num);
}

long long tcnumber_integer_value(const TCNumber* num) {
    return num ? (num->is_floating ? (long long)num->value.floating
                                   : num->value.integer) : 0;
}

double tcnumber_double_value(const TCNumber* num) {
    return num ? (num->is_floating ? num->value.floating
                                   : (double)num->value.integer) : 0.0;
}

int tcnumber_is_floating(const TCNumber* num) {
    return num ? num->is_floating : 0;
}
