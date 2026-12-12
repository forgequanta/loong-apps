/*
 * proxy/values.c -- value model, wire codec and arena for the loong64 proxy.
 *
 * Owner: T01.  Header: common/values.h (frozen, T00).
 *
 * Return convention (this file is the reference implementation; T02's
 * server/values.c and T03's generated code MUST match it):
 *
 *   - be_writer_*       0 = success, negative BE_ERR_ENCODE = buffer full.
 *   - be_reader_*       0 = success, negative BE_ERR_DECODE = truncated /
 *                       malformed input.
 *   - be_writer_ok()    nonzero while err == 0.
 *   - be_reader_ok()    nonzero while err == 0.
 *   - be_writer_value() writes one value (12-byte prefix + payload).
 *   - be_reader_value() decodes one value; storage is borrowed from the
 *                       reader buffer (see the string_array note below).
 *
 * Strings are length-delimited and binary-safe on the wire: no NUL
 * terminator, embedded NULs preserved.  f32/f64 are transported bit-exact
 * (memcpy to the integer of the same width, then little-endian).
 *
 * string_array ownership subtlety: the C representation is `const char *const *`
 * (an array of pointers), so a decoder always allocates the pointer array.
 * With an arena every item is NUL-terminated inside the arena and nothing is
 * owned.  Without an arena the items are copied (NUL-terminated) and the
 * value is flagged BE_VAL_F_OWNED so be_value_release() can free it; plain
 * STRING/BYTES values remain borrowed in that mode.
 */

#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/values.h"

/* ------------------------------------------------------------------ */
/* little-endian helpers                                               */
/* ------------------------------------------------------------------ */

static void put_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_le64(uint8_t *p, uint64_t v) {
    put_le32(p, (uint32_t)(v & 0xffffffffu));
    put_le32(p + 4, (uint32_t)(v >> 32));
}

static uint16_t get_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_le64(const uint8_t *p) {
    return (uint64_t)get_le32(p) | ((uint64_t)get_le32(p + 4) << 32);
}

/* ------------------------------------------------------------------ */
/* type token -> kind                                                  */
/* ------------------------------------------------------------------ */

int be_value_kind_from_type(const char *type) {
    if (!type) return BE_VAL_VOID;
    if (!strcmp(type, "int32") || !strcmp(type, "i32")) return BE_VAL_I32;
    if (!strcmp(type, "uint32") || !strcmp(type, "u32")) return BE_VAL_U32;
    if (!strcmp(type, "int64") || !strcmp(type, "i64")) return BE_VAL_I64;
    if (!strcmp(type, "uint64") || !strcmp(type, "u64")) return BE_VAL_U64;
    if (!strcmp(type, "bool") || !strcmp(type, "_Bool")) return BE_VAL_BOOL;
    if (!strcmp(type, "float") || !strcmp(type, "f32")) return BE_VAL_F32;
    if (!strcmp(type, "double") || !strcmp(type, "f64")) return BE_VAL_F64;
    if (!strcmp(type, "string") || !strcmp(type, "str") || !strcmp(type, "char *") ||
        !strcmp(type, "char*"))
        return BE_VAL_STRING;
    if (!strcmp(type, "bytes") || !strcmp(type, "buffer")) return BE_VAL_BYTES;
    if (!strcmp(type, "ptr") || !strcmp(type, "void*") || !strcmp(type, "void *"))
        return BE_VAL_PTR;
    if (!strcmp(type, "string_array") || !strcmp(type, "char**") ||
        !strcmp(type, "char **"))
        return BE_VAL_STRING_ARRAY;
    if (!strcmp(type, "free_str") || !strcmp(type, "FreeStr") ||
        !strcmp(type, "FreeStr<string>"))
        return BE_VAL_FREE_STR;
    return BE_VAL_VOID;
}

/* ------------------------------------------------------------------ */
/* ownership                                                           */
/* ------------------------------------------------------------------ */

void be_value_release(be_value *v) {
    if (!v) return;
    if (v->flags & BE_VAL_F_OWNED) {
        switch (v->kind) {
        case BE_VAL_STRING:
        case BE_VAL_FREE_STR:
            free((void *)v->v.str);
            break;
        case BE_VAL_BYTES:
            free((void *)v->v.bytes);
            break;
        case BE_VAL_STRING_ARRAY: {
            uint32_t i;
            if (v->v.str_array.items) {
                for (i = 0; i < v->count; i++) free((void *)v->v.str_array.items[i]);
                free((void *)v->v.str_array.items);
            }
            break;
        }
        default:
            break;
        }
    }
    memset(v, 0, sizeof(*v));
    v->kind = BE_VAL_VOID;
}

/* ------------------------------------------------------------------ */
/* arena                                                               */
/* ------------------------------------------------------------------ */

typedef struct be_arena_chunk {
    struct be_arena_chunk *next;
    size_t cap;
    size_t used;
    unsigned char data[];
} be_arena_chunk;

struct be_arena {
    be_arena_chunk *head;
    size_t chunk_min;
};

be_arena *be_arena_create(size_t initial_cap) {
    be_arena *a = (be_arena *)calloc(1, sizeof(*a));
    if (!a) return NULL;
    a->chunk_min = initial_cap < 256 ? 256 : initial_cap;
    return a;
}

void be_arena_destroy(be_arena *a) {
    if (!a) return;
    be_arena_chunk *c = a->head;
    while (c) {
        be_arena_chunk *next = c->next;
        free(c);
        c = next;
    }
    free(a);
}

static be_arena_chunk *arena_new_chunk(size_t cap) {
    be_arena_chunk *c = (be_arena_chunk *)malloc(sizeof(*c) + cap);
    if (!c) return NULL;
    c->next = NULL;
    c->cap = cap;
    c->used = 0;
    return c;
}

void *be_arena_alloc(be_arena *a, size_t size) {
    if (!a || size == 0) return NULL;
    /* round up to 8 bytes, detect overflow */
    if (size > (size_t)-1 - 7u) return NULL;
    size_t need = (size + 7u) & ~(size_t)7u;
    be_arena_chunk *c = a->head;
    if (!c || c->cap - c->used < need) {
        size_t cap = a->chunk_min;
        if (cap < need) cap = need;
        be_arena_chunk *n = arena_new_chunk(cap);
        if (!n) return NULL;
        n->next = a->head;
        a->head = n;
        c = n;
    }
    void *p = c->data + c->used;
    c->used += need;
    memset(p, 0, need);
    return p;
}

char *be_arena_strndup(be_arena *a, const char *src, uint32_t len) {
    if (!a) return NULL;
    if (len == 0) {
        char *p = (char *)be_arena_alloc(a, 1);
        if (p) p[0] = '\0';
        return p;
    }
    if (!src) return NULL;
    if ((size_t)len + 1u < (size_t)len) return NULL;
    char *p = (char *)be_arena_alloc(a, (size_t)len + 1u);
    if (!p) return NULL;
    memcpy(p, src, len);
    p[len] = '\0';
    return p;
}

const char *be_value_cstr(be_arena *a, const be_value *v) {
    if (!a || !v) return NULL;
    if (v->kind != BE_VAL_STRING && v->kind != BE_VAL_FREE_STR) return NULL;
    if (!v->v.str && v->len != 0) return NULL;
    if (!v->v.str) return be_arena_strndup(a, "", 0);
    return be_arena_strndup(a, v->v.str, v->len);
}

/* ------------------------------------------------------------------ */
/* writer                                                              */
/* ------------------------------------------------------------------ */

void be_writer_init(be_writer *w, void *buf, size_t cap) {
    if (!w) return;
    w->buf = (uint8_t *)buf;
    w->cap = cap;
    w->len = 0;
    w->err = 0;
}

void be_writer_reset(be_writer *w) {
    if (!w) return;
    w->len = 0;
    w->err = 0;
}

int be_writer_ok(const be_writer *w) { return w && w->err == 0; }

static int w_take(be_writer *w, size_t n) {
    if (!w) return BE_ERR_ENCODE;
    if (w->err != 0) return w->err;
    if (!w->buf) {
        w->err = BE_ERR_ENCODE;
        return w->err;
    }
    if (n > w->cap || w->len > w->cap - n) {
        w->err = BE_ERR_ENCODE;
        return w->err;
    }
    return 0;
}

int be_writer_u8(be_writer *w, uint8_t v) {
    int rc = w_take(w, 1);
    if (rc != 0) return rc;
    w->buf[w->len++] = v;
    return 0;
}

int be_writer_u16(be_writer *w, uint16_t v) {
    int rc = w_take(w, 2);
    if (rc != 0) return rc;
    put_le16(w->buf + w->len, v);
    w->len += 2;
    return 0;
}

int be_writer_u32(be_writer *w, uint32_t v) {
    int rc = w_take(w, 4);
    if (rc != 0) return rc;
    put_le32(w->buf + w->len, v);
    w->len += 4;
    return 0;
}

int be_writer_u64(be_writer *w, uint64_t v) {
    int rc = w_take(w, 8);
    if (rc != 0) return rc;
    put_le64(w->buf + w->len, v);
    w->len += 8;
    return 0;
}

int be_writer_i32(be_writer *w, int32_t v) { return be_writer_u32(w, (uint32_t)v); }

int be_writer_i64(be_writer *w, int64_t v) { return be_writer_u64(w, (uint64_t)v); }

int be_writer_f32(be_writer *w, float v) {
    uint32_t bits;
    memcpy(&bits, &v, sizeof(bits));
    return be_writer_u32(w, bits);
}

int be_writer_f64(be_writer *w, double v) {
    uint64_t bits;
    memcpy(&bits, &v, sizeof(bits));
    return be_writer_u64(w, bits);
}

int be_writer_bool(be_writer *w, int v) { return be_writer_u8(w, v ? 1u : 0u); }

int be_writer_bytes(be_writer *w, const void *p, uint32_t len) {
    int rc = w_take(w, len);
    if (rc != 0) return rc;
    if (len != 0) {
        if (!p) {
            w->err = BE_ERR_BAD_VALUE;
            return w->err;
        }
        memcpy(w->buf + w->len, p, len);
    }
    w->len += len;
    return 0;
}

int be_writer_str(be_writer *w, const char *s, uint32_t len) {
    return be_writer_bytes(w, s, len);
}

/* Write the 12-byte value prefix. */
static int w_prefix(be_writer *w, uint8_t kind, uint8_t flags, uint32_t count,
                    uint32_t len) {
    int rc = be_writer_u8(w, kind);
    if (rc == 0) rc = be_writer_u8(w, flags);
    if (rc == 0) rc = be_writer_u16(w, 0);
    if (rc == 0) rc = be_writer_u32(w, count);
    if (rc == 0) rc = be_writer_u32(w, len);
    return rc;
}

int be_writer_value(be_writer *w, const be_value *v) {
    if (!w) return BE_ERR_ENCODE;
    if (w->err != 0) return w->err;
    if (!v) {
        w->err = BE_ERR_ENCODE;
        return w->err;
    }

    uint8_t flags = (uint8_t)(v->flags & (BE_VAL_F_INOUT | BE_VAL_F_NULL));
    uint32_t count = 0;
    uint32_t len = 0;
    const void *payload = NULL;
    int rc;

    switch (v->kind) {
    case BE_VAL_VOID:
        return w_prefix(w, BE_VAL_VOID, flags, 0, 0);

    case BE_VAL_I32:
        rc = w_prefix(w, BE_VAL_I32, flags, 0, 0);
        return rc ? rc : be_writer_i32(w, v->v.i32);

    case BE_VAL_U32:
        rc = w_prefix(w, BE_VAL_U32, flags, 0, 0);
        return rc ? rc : be_writer_u32(w, v->v.u32);

    case BE_VAL_I64:
        rc = w_prefix(w, BE_VAL_I64, flags, 0, 0);
        return rc ? rc : be_writer_i64(w, v->v.i64);

    case BE_VAL_U64:
        rc = w_prefix(w, BE_VAL_U64, flags, 0, 0);
        return rc ? rc : be_writer_u64(w, v->v.u64);

    case BE_VAL_BOOL:
        rc = w_prefix(w, BE_VAL_BOOL, flags, 0, 0);
        return rc ? rc : be_writer_bool(w, v->v.b != 0);

    case BE_VAL_F32:
        rc = w_prefix(w, BE_VAL_F32, flags, 0, 0);
        return rc ? rc : be_writer_f32(w, v->v.f32);

    case BE_VAL_F64:
        rc = w_prefix(w, BE_VAL_F64, flags, 0, 0);
        return rc ? rc : be_writer_f64(w, v->v.f64);

    case BE_VAL_PTR: {
        uint64_t token = (uint64_t)(uintptr_t)v->v.ptr;
        rc = w_prefix(w, BE_VAL_PTR, flags, 0, 0);
        return rc ? rc : be_writer_u64(w, token);
    }

    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
        if (!v->v.str) {
            flags |= BE_VAL_F_NULL;
            return w_prefix(w, v->kind, flags, 0, 0);
        }
        len = v->len;
        payload = v->v.str;
        rc = w_prefix(w, v->kind, flags, 0, len);
        return rc ? rc : be_writer_bytes(w, payload, len);

    case BE_VAL_BYTES:
        if (!v->v.bytes) {
            flags |= BE_VAL_F_NULL;
            return w_prefix(w, BE_VAL_BYTES, flags, 0, 0);
        }
        len = v->len;
        payload = v->v.bytes;
        rc = w_prefix(w, BE_VAL_BYTES, flags, 0, len);
        return rc ? rc : be_writer_bytes(w, payload, len);

    case BE_VAL_STRING_ARRAY: {
        uint32_t i;
        if (!v->v.str_array.items) {
            flags |= BE_VAL_F_NULL;
            return w_prefix(w, BE_VAL_STRING_ARRAY, flags, 0, 0);
        }
        count = v->count;
        rc = w_prefix(w, BE_VAL_STRING_ARRAY, flags, count, 0);
        if (rc != 0) return rc;
        for (i = 0; i < count; i++) {
            const char *s = v->v.str_array.items[i];
            size_t n = s ? strlen(s) : 0;
            if (n > 0xffffffffu) n = 0xffffffffu;
            rc = be_writer_u32(w, (uint32_t)n);
            if (rc != 0) return rc;
            rc = be_writer_bytes(w, s, (uint32_t)n);
            if (rc != 0) return rc;
        }
        return 0;
    }

    default:
        w->err = BE_ERR_BAD_VALUE;
        return w->err;
    }
}

int be_writer_values(be_writer *w, const be_value *vals, uint32_t count) {
    uint32_t i;
    int rc;
    if (!w) return BE_ERR_ENCODE;
    rc = be_writer_u32(w, count);
    if (rc != 0) return rc;
    for (i = 0; i < count; i++) {
        rc = be_writer_value(w, &vals[i]);
        if (rc != 0) return rc;
    }
    return 0;
}

int be_writer_inout(be_writer *w, const be_value *v) {
    if (!v) return BE_ERR_BAD_VALUE;
    be_value tmp = *v;
    tmp.flags = (uint8_t)(tmp.flags | BE_VAL_F_INOUT);
    return be_writer_value(w, &tmp);
}

/* ------------------------------------------------------------------ */
/* reader                                                              */
/* ------------------------------------------------------------------ */

void be_reader_init(be_reader *r, const void *buf, size_t len) {
    if (!r) return;
    r->buf = (const uint8_t *)buf;
    r->len = buf ? len : 0;
    r->off = 0;
    r->err = 0;
}

int be_reader_ok(const be_reader *r) { return r && r->err == 0; }

size_t be_reader_remaining(const be_reader *r) {
    if (!r || r->off > r->len) return 0;
    return r->len - r->off;
}

static int r_take(be_reader *r, size_t n, const uint8_t **out) {
    if (!r) return BE_ERR_DECODE;
    if (r->err != 0) return r->err;
    if (n > r->len || r->off > r->len - n) {
        r->err = BE_ERR_DECODE;
        return r->err;
    }
    if (out) *out = r->buf + r->off;
    r->off += n;
    return 0;
}

int be_reader_u8(be_reader *r, uint8_t *out) {
    const uint8_t *p = NULL;
    int rc = r_take(r, 1, &p);
    if (rc != 0) return rc;
    if (out) *out = p[0];
    return 0;
}

int be_reader_u16(be_reader *r, uint16_t *out) {
    const uint8_t *p = NULL;
    int rc = r_take(r, 2, &p);
    if (rc != 0) return rc;
    if (out) *out = get_le16(p);
    return 0;
}

int be_reader_u32(be_reader *r, uint32_t *out) {
    const uint8_t *p = NULL;
    int rc = r_take(r, 4, &p);
    if (rc != 0) return rc;
    if (out) *out = get_le32(p);
    return 0;
}

int be_reader_u64(be_reader *r, uint64_t *out) {
    const uint8_t *p = NULL;
    int rc = r_take(r, 8, &p);
    if (rc != 0) return rc;
    if (out) *out = get_le64(p);
    return 0;
}

int be_reader_i32(be_reader *r, int32_t *out) {
    uint32_t v = 0;
    int rc = be_reader_u32(r, &v);
    if (rc != 0) return rc;
    if (out) *out = (int32_t)v;
    return 0;
}

int be_reader_i64(be_reader *r, int64_t *out) {
    uint64_t v = 0;
    int rc = be_reader_u64(r, &v);
    if (rc != 0) return rc;
    if (out) *out = (int64_t)v;
    return 0;
}

int be_reader_f32(be_reader *r, float *out) {
    uint32_t bits = 0;
    int rc = be_reader_u32(r, &bits);
    if (rc != 0) return rc;
    if (out) memcpy(out, &bits, sizeof(bits));
    return 0;
}

int be_reader_f64(be_reader *r, double *out) {
    uint64_t bits = 0;
    int rc = be_reader_u64(r, &bits);
    if (rc != 0) return rc;
    if (out) memcpy(out, &bits, sizeof(bits));
    return 0;
}

int be_reader_bool(be_reader *r, int *out) {
    uint8_t b = 0;
    int rc = be_reader_u8(r, &b);
    if (rc != 0) return rc;
    if (out) *out = b ? 1 : 0;
    return 0;
}

int be_reader_str(be_reader *r, const char **out, uint32_t *len) {
    uint32_t n = 0;
    int rc = be_reader_u32(r, &n);
    if (rc != 0) return rc;
    const uint8_t *p = NULL;
    rc = r_take(r, n, &p);
    if (rc != 0) return rc;
    if (out) *out = (const char *)p;
    if (len) *len = n;
    return 0;
}

int be_reader_bytes(be_reader *r, const void **out, uint32_t *len) {
    uint32_t n = 0;
    int rc = be_reader_u32(r, &n);
    if (rc != 0) return rc;
    const uint8_t *p = NULL;
    rc = r_take(r, n, &p);
    if (rc != 0) return rc;
    if (out) *out = p;
    if (len) *len = n;
    return 0;
}

/* Decode the string-array body (count already read) into an owned
 * representation (malloc + NUL-terminated copies, BE_VAL_F_OWNED). */
static int r_string_array_owned(be_reader *r, be_value *v, uint32_t count) {
    uint32_t i;
    char **items;
    if (count > 0x00ffffffu) return BE_ERR_DECODE; /* sanity: 16M items */
    items = (char **)calloc(count ? count : 1, sizeof(char *));
    if (!items) return BE_ERR_INTERNAL;
    for (i = 0; i < count; i++) {
        uint32_t n = 0;
        if (be_reader_u32(r, &n) != 0) goto fail;
        const uint8_t *p = NULL;
        if (r_take(r, n, &p) != 0) goto fail;
        char *s = (char *)malloc((size_t)n + 1u);
        if (!s) goto fail;
        if (n) memcpy(s, p, n);
        s[n] = '\0';
        items[i] = s;
    }
    v->count = count;
    v->v.str_array.items = (const char *const *)items;
    v->flags |= BE_VAL_F_OWNED;
    return 0;
fail:
    for (i = 0; i < count; i++) free(items[i]);
    free(items);
    return BE_ERR_DECODE;
}

/* Decode the string-array body into the arena (NUL-terminated items). */
static int r_string_array_arena(be_reader *r, be_value *v, uint32_t count,
                                be_arena *arena) {
    uint32_t i;
    if (count > 0x00ffffffu) return BE_ERR_DECODE;
    const char **items =
        (const char **)be_arena_alloc(arena, sizeof(char *) * (count ? count : 1));
    if (!items) return BE_ERR_INTERNAL;
    for (i = 0; i < count; i++) {
        uint32_t n = 0;
        if (be_reader_u32(r, &n) != 0) return BE_ERR_DECODE;
        const uint8_t *p = NULL;
        if (r_take(r, n, &p) != 0) return BE_ERR_DECODE;
        char *s = be_arena_strndup(arena, (const char *)p, n);
        if (!s) return BE_ERR_INTERNAL;
        items[i] = s;
    }
    v->count = count;
    v->v.str_array.items = items;
    return 0;
}

int be_reader_value_ex(be_reader *r, be_value *v, be_arena *arena) {
    if (!r || !v) return BE_ERR_DECODE;
    if (r->err != 0) return r->err;

    uint8_t kind = 0, flags = 0;
    uint16_t reserved = 0;
    uint32_t count = 0, len = 0;
    int rc;

    memset(v, 0, sizeof(*v));

    if (be_reader_u8(r, &kind) != 0) return BE_ERR_DECODE;
    if (be_reader_u8(r, &flags) != 0) return BE_ERR_DECODE;
    if (be_reader_u16(r, &reserved) != 0) return BE_ERR_DECODE;
    if (be_reader_u32(r, &count) != 0) return BE_ERR_DECODE;
    if (be_reader_u32(r, &len) != 0) return BE_ERR_DECODE;
    (void)reserved;

    v->kind = kind;
    v->flags = (uint8_t)(flags & (BE_VAL_F_INOUT | BE_VAL_F_NULL));

    switch (kind) {
    case BE_VAL_VOID:
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        return 0;

    case BE_VAL_I32:
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        return be_reader_i32(r, &v->v.i32);

    case BE_VAL_U32:
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        return be_reader_u32(r, &v->v.u32);

    case BE_VAL_I64:
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        return be_reader_i64(r, &v->v.i64);

    case BE_VAL_U64:
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        return be_reader_u64(r, &v->v.u64);

    case BE_VAL_BOOL: {
        int b = 0;
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        rc = be_reader_bool(r, &b);
        if (rc != 0) return rc;
        v->v.b = b ? 1u : 0u;
        return 0;
    }

    case BE_VAL_F32:
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        return be_reader_f32(r, &v->v.f32);

    case BE_VAL_F64:
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        return be_reader_f64(r, &v->v.f64);

    case BE_VAL_PTR: {
        uint64_t token = 0;
        if (count != 0 || len != 0) return BE_ERR_DECODE;
        rc = be_reader_u64(r, &token);
        if (rc != 0) return rc;
        v->v.ptr = (const void *)(uintptr_t)token;
        return 0;
    }

    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
    case BE_VAL_BYTES: {
        if (count != 0) return BE_ERR_DECODE;
        const uint8_t *p = NULL;
        rc = r_take(r, len, &p);
        if (rc != 0) return rc;
        v->len = len;
        if (kind == BE_VAL_BYTES)
            v->v.bytes = p;
        else
            v->v.str = (const char *)p;
        if (!p) v->flags |= BE_VAL_F_NULL;
        if (arena && kind != BE_VAL_BYTES) {
            char *tmp = be_arena_strndup(arena, (const char *)p, len);
            if (!tmp) return BE_ERR_INTERNAL;
            v->v.str = tmp;
        }
        return 0;
    }

    case BE_VAL_STRING_ARRAY:
        if (len != 0) return BE_ERR_DECODE;
        if (count == 0) {
            v->count = 0;
            v->v.str_array.items = NULL;
            return 0;
        }
        if (arena) rc = r_string_array_arena(r, v, count, arena);
        else rc = r_string_array_owned(r, v, count);
        return rc;

    default:
        return BE_ERR_BAD_VALUE;
    }
}

int be_reader_value(be_reader *r, be_value *v) {
    return be_reader_value_ex(r, v, NULL);
}

int be_reader_values(be_reader *r, be_value *vals, uint32_t count) {
    uint32_t i;
    if (!r) return BE_ERR_DECODE;
    for (i = 0; i < count; i++) {
        int rc = be_reader_value(r, &vals[i]);
        if (rc != 0) return rc;
    }
    return 0;
}

int be_reader_inout(be_reader *r, be_value *v) {
    int rc = be_reader_value(r, v);
    if (rc != 0) return rc;
    if (!(v->flags & BE_VAL_F_INOUT)) {
        be_value_release(v);
        return BE_ERR_DECODE;
    }
    return 0;
}
