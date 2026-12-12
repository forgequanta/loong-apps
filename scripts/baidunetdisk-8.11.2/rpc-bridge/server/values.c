/*
 * server/values.c -- T02: value model, arena, wire codec and JSONL trace for
 * the x86_64 be-server.
 *
 * Owner: T02 (this file).  The wire format is frozen in common/values.h; the
 * trace schema is frozen in docs/rpc-bridge/INTERFACES.md section 8.
 *
 * Notes
 * -----
 *  - All integer reads/writes are done byte-by-byte little-endian so the same
 *    code would still be correct if the server target ever stopped being LE.
 *  - Strings are binary-safe: the length always comes from the wire and the
 *    arena copy appends exactly one NUL so a C callee (and the real library)
 *    can use it as a char*.  Embedded NULs are preserved on the wire.
 *  - A request-scoped be_arena owns every decoded string; be_value_release()
 *    only frees values flagged BE_VAL_F_OWNED (which the arena never sets).
 *  - FreeStr returns are the one value the server must free() itself, inside
 *    the x86 process, after the bytes are on the wire (see adapters.h and
 *    INTERFACES.md section 4.4).  T02 keeps the ownership flag on such values
 *    so the request loop can release them at the right moment.
 */

#include "server/runtime.h"

#include <errno.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------------ */
/* little-endian primitives                                            */
/* ------------------------------------------------------------------ */

static void put_u16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
}

static void put_u32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void put_u64(uint8_t *p, uint64_t v) {
    put_u32(p, (uint32_t)(v & 0xffffffffu));
    put_u32(p + 4, (uint32_t)(v >> 32));
}

static uint16_t get_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t get_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t get_u64(const uint8_t *p) {
    return (uint64_t)get_u32(p) | ((uint64_t)get_u32(p + 4) << 32);
}

/* ------------------------------------------------------------------ */
/* arena                                                               */
/* ------------------------------------------------------------------ */

typedef struct be_arena_block {
    struct be_arena_block *next;
    size_t used;
    size_t cap;
    unsigned char data[];
} be_arena_block;

struct be_arena {
    be_arena_block *head;
    size_t block_size;
};

#define BE_ARENA_ALIGN 16u
#define BE_ARENA_DEFAULT_BLOCK 4096u
/* A single decoded string may be nearly BE_MAX_MESSAGE bytes, so the arena
 * must be able to back one allocation of that size. */
#define BE_ARENA_MAX_BLOCK ((size_t)BE_MAX_MESSAGE + 4096u)

static size_t align_up(size_t n) {
    return (n + (BE_ARENA_ALIGN - 1u)) & ~(size_t)(BE_ARENA_ALIGN - 1u);
}

be_arena *be_arena_create(size_t initial_cap) {
    be_arena *a = (be_arena *)calloc(1u, sizeof(*a));
    if (!a) return NULL;
    if (initial_cap < BE_ARENA_DEFAULT_BLOCK) initial_cap = BE_ARENA_DEFAULT_BLOCK;
    if (initial_cap > BE_ARENA_MAX_BLOCK) initial_cap = BE_ARENA_MAX_BLOCK;
    a->block_size = initial_cap;
    return a;
}

void be_arena_destroy(be_arena *a) {
    be_arena_block *b;
    if (!a) return;
    b = a->head;
    while (b) {
        be_arena_block *n = b->next;
        free(b);
        b = n;
    }
    free(a);
}

void *be_arena_alloc(be_arena *a, size_t size) {
    be_arena_block *b;
    size_t need;
    void *p;
    if (!a) return NULL;
    if (size == 0u) size = 1u;
    if (size > BE_ARENA_MAX_BLOCK) return NULL;
    need = align_up(size);
    b = a->head;
    if (!b || b->cap - b->used < need) {
        size_t cap = a->block_size;
        if (cap < need) cap = need;
        if (cap > BE_ARENA_MAX_BLOCK) cap = BE_ARENA_MAX_BLOCK;
        if (cap < need) return NULL;
        b = (be_arena_block *)malloc(sizeof(*b) + cap);
        if (!b) return NULL;
        b->next = a->head;
        b->used = 0;
        b->cap = cap;
        a->head = b;
    }
    p = b->data + b->used;
    b->used += need;
    return p;
}

char *be_arena_strndup(be_arena *a, const char *src, uint32_t len) {
    char *out;
    if (!a || !src) return NULL;
    out = (char *)be_arena_alloc(a, (size_t)len + 1u);
    if (!out) return NULL;
    if (len) memcpy(out, src, len);
    out[len] = '\0';
    return out;
}

const char *be_value_cstr(be_arena *a, const be_value *v) {
    if (!a || !v) return NULL;
    if (v->kind != BE_VAL_STRING && v->kind != BE_VAL_FREE_STR) return NULL;
    if (!v->v.str) return NULL;
    return be_arena_strndup(a, v->v.str, v->len);
}

/* ------------------------------------------------------------------ */
/* type token mapping (common/api.json -> be_value_kind)               */
/* ------------------------------------------------------------------ */

int be_value_kind_from_type(const char *type) {
    if (!type) return BE_VAL_VOID;
    if (!strcmp(type, "void")) return BE_VAL_VOID;
    if (!strcmp(type, "i32") || !strcmp(type, "int32")) return BE_VAL_I32;
    if (!strcmp(type, "u32") || !strcmp(type, "uint32")) return BE_VAL_U32;
    if (!strcmp(type, "i64") || !strcmp(type, "int64")) return BE_VAL_I64;
    if (!strcmp(type, "u64") || !strcmp(type, "uint64")) return BE_VAL_U64;
    if (!strcmp(type, "bool")) return BE_VAL_BOOL;
    if (!strcmp(type, "f32") || !strcmp(type, "float")) return BE_VAL_F32;
    if (!strcmp(type, "f64") || !strcmp(type, "double")) return BE_VAL_F64;
    if (!strcmp(type, "string") || !strcmp(type, "char*")) return BE_VAL_STRING;
    if (!strcmp(type, "bytes")) return BE_VAL_BYTES;
    if (!strcmp(type, "ptr") || !strcmp(type, "void*")) return BE_VAL_PTR;
    if (!strcmp(type, "string_array")) return BE_VAL_STRING_ARRAY;
    if (!strcmp(type, "free_str") || !strcmp(type, "FreeStr")) return BE_VAL_FREE_STR;
    return BE_VAL_VOID;
}

/* ------------------------------------------------------------------ */
/* release                                                             */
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
            free((void *)(uintptr_t)v->v.bytes);
            break;
        case BE_VAL_STRING_ARRAY: {
            uint32_t i;
            if (v->v.str_array.items) {
                for (i = 0; i < v->count; i++) {
                    free((void *)v->v.str_array.items[i]);
                }
                free((void *)(uintptr_t)v->v.str_array.items);
            }
            break;
        }
        default:
            break;
        }
    }
    *v = be_value_void();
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

int be_writer_ok(const be_writer *w) {
    return w && w->err == 0;
}

static int w_reserve(be_writer *w, size_t n) {
    if (!w || w->err) return w ? w->err : BE_ERR_INTERNAL;
    if (n > w->cap - w->len) {
        w->err = BE_ERR_ENCODE;
        return w->err;
    }
    return 0;
}

int be_writer_u8(be_writer *w, uint8_t v) {
    if (w_reserve(w, 1u)) return w->err;
    w->buf[w->len++] = v;
    return 0;
}

int be_writer_u16(be_writer *w, uint16_t v) {
    if (w_reserve(w, 2u)) return w->err;
    put_u16(w->buf + w->len, v);
    w->len += 2u;
    return 0;
}

int be_writer_u32(be_writer *w, uint32_t v) {
    if (w_reserve(w, 4u)) return w->err;
    put_u32(w->buf + w->len, v);
    w->len += 4u;
    return 0;
}

int be_writer_u64(be_writer *w, uint64_t v) {
    if (w_reserve(w, 8u)) return w->err;
    put_u64(w->buf + w->len, v);
    w->len += 8u;
    return 0;
}

int be_writer_i32(be_writer *w, int32_t v) {
    return be_writer_u32(w, (uint32_t)v);
}

int be_writer_i64(be_writer *w, int64_t v) {
    return be_writer_u64(w, (uint64_t)v);
}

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

int be_writer_bool(be_writer *w, int v) {
    return be_writer_u8(w, v ? 1u : 0u);
}

int be_writer_bytes(be_writer *w, const void *p, uint32_t len) {
    if (len && !p) {
        if (w) w->err = BE_ERR_ENCODE; /* never deref NULL */
        return BE_ERR_ENCODE;
    }
    if (w_reserve(w, len)) return w->err;
    if (len) memcpy(w->buf + w->len, p, len);
    w->len += len;
    return 0;
}

int be_writer_str(be_writer *w, const char *s, uint32_t len) {
    return be_writer_bytes(w, s, len);
}

static int w_value_prefix(be_writer *w, const be_value *v, uint8_t flags) {
    uint32_t count = 0;
    uint32_t len = 0;
    if (!v) return BE_ERR_INTERNAL;
    switch (v->kind) {
    case BE_VAL_VOID:
    case BE_VAL_I32:
    case BE_VAL_U32:
    case BE_VAL_I64:
    case BE_VAL_U64:
    case BE_VAL_BOOL:
    case BE_VAL_F32:
    case BE_VAL_F64:
    case BE_VAL_PTR:
        break;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
    case BE_VAL_BYTES:
        len = v->v.str ? v->len : 0u;
        if (!v->v.str) flags |= BE_VAL_F_NULL;
        break;
    case BE_VAL_STRING_ARRAY:
        count = v->v.str_array.items ? v->count : 0u;
        if (!v->v.str_array.items) flags |= BE_VAL_F_NULL;
        break;
    default:
        return BE_ERR_ENCODE;
    }
    if (be_writer_u8(w, v->kind)) return w->err;
    if (be_writer_u8(w, (uint8_t)(flags | (uint8_t)(v->flags & ~BE_VAL_F_OWNED)))) {
        return w->err;
    }
    if (be_writer_u16(w, 0u)) return w->err;
    if (be_writer_u32(w, count)) return w->err;
    if (be_writer_u32(w, len)) return w->err;
    return 0;
}

int be_writer_value(be_writer *w, const be_value *v) {
    uint8_t flags;
    if (!v) return BE_ERR_INTERNAL;
    flags = (uint8_t)(v->flags & ~(uint8_t)BE_VAL_F_OWNED);
    if (w_value_prefix(w, v, flags)) return w->err;
    switch (v->kind) {
    case BE_VAL_VOID:
        break;
    case BE_VAL_I32:
        if (be_writer_i32(w, v->v.i32)) return w->err;
        break;
    case BE_VAL_U32:
        if (be_writer_u32(w, v->v.u32)) return w->err;
        break;
    case BE_VAL_I64:
        if (be_writer_i64(w, v->v.i64)) return w->err;
        break;
    case BE_VAL_U64:
        if (be_writer_u64(w, v->v.u64)) return w->err;
        break;
    case BE_VAL_BOOL:
        if (be_writer_bool(w, v->v.b != 0)) return w->err;
        break;
    case BE_VAL_F32:
        if (be_writer_f32(w, v->v.f32)) return w->err;
        break;
    case BE_VAL_F64:
        if (be_writer_f64(w, v->v.f64)) return w->err;
        break;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
        if (be_writer_str(w, v->v.str, v->v.str ? v->len : 0u)) return w->err;
        break;
    case BE_VAL_BYTES:
        if (be_writer_bytes(w, v->v.bytes, v->v.bytes ? v->len : 0u)) return w->err;
        break;
    case BE_VAL_PTR:
        if (be_writer_u64(w, (uint64_t)(uintptr_t)v->v.ptr)) return w->err;
        break;
    case BE_VAL_STRING_ARRAY: {
        uint32_t i;
        if (!v->v.str_array.items) break;
        for (i = 0; i < v->count; i++) {
            const char *item = v->v.str_array.items[i];
            uint32_t n = item ? (uint32_t)strlen(item) : 0u;
            if (be_writer_u32(w, n)) return w->err;
            if (be_writer_str(w, item, n)) return w->err;
        }
        break;
    }
    default:
        w->err = BE_ERR_ENCODE;
        break;
    }
    return w->err;
}

int be_writer_inout(be_writer *w, const be_value *v) {
    uint8_t flags;
    if (!v) return BE_ERR_INTERNAL;
    flags = (uint8_t)((v->flags | BE_VAL_F_INOUT) & ~(uint8_t)BE_VAL_F_OWNED);
    if (w_value_prefix(w, v, flags)) return w->err;
    switch (v->kind) {
    case BE_VAL_VOID:
        break;
    case BE_VAL_I32:
        return be_writer_i32(w, v->v.i32);
    case BE_VAL_U32:
        return be_writer_u32(w, v->v.u32);
    case BE_VAL_I64:
        return be_writer_i64(w, v->v.i64);
    case BE_VAL_U64:
        return be_writer_u64(w, v->v.u64);
    case BE_VAL_BOOL:
        return be_writer_bool(w, v->v.b != 0);
    case BE_VAL_F32:
        return be_writer_f32(w, v->v.f32);
    case BE_VAL_F64:
        return be_writer_f64(w, v->v.f64);
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
        return be_writer_str(w, v->v.str, v->v.str ? v->len : 0u);
    case BE_VAL_BYTES:
        return be_writer_bytes(w, v->v.bytes, v->v.bytes ? v->len : 0u);
    case BE_VAL_PTR:
        return be_writer_u64(w, (uint64_t)(uintptr_t)v->v.ptr);
    default:
        w->err = BE_ERR_ENCODE;
        return w->err;
    }
    return 0;
}

int be_writer_values(be_writer *w, const be_value *vals, uint32_t count) {
    uint32_t i;
    if (be_writer_u32(w, count)) return w->err;
    if (!count || !vals) return 0;
    for (i = 0; i < count; i++) {
        if (be_writer_value(w, &vals[i])) return w->err;
    }
    return 0;
}

/* Exact size of an encoded value.  Used by the request loop to allocate the
 * RESPONSE body without guessing.  Not part of the frozen interface; it is
 * declared locally by server/rpc_server.c. */
size_t be_value_wire_size(const be_value *v) {
    size_t n = 12u;
    if (!v) return n;
    switch (v->kind) {
    case BE_VAL_I32:
    case BE_VAL_U32:
    case BE_VAL_F32:
        n += 4u;
        break;
    case BE_VAL_I64:
    case BE_VAL_U64:
    case BE_VAL_F64:
    case BE_VAL_PTR:
        n += 8u;
        break;
    case BE_VAL_BOOL:
        n += 1u;
        break;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
        if (v->v.str) n += v->len;
        break;
    case BE_VAL_BYTES:
        if (v->v.bytes) n += v->len;
        break;
    case BE_VAL_STRING_ARRAY:
        if (v->v.str_array.items) {
            uint32_t i;
            for (i = 0; i < v->count; i++) {
                const char *item = v->v.str_array.items[i];
                n += 4u + (item ? strlen(item) : 0u);
            }
        }
        break;
    default:
        break;
    }
    return n;
}

/* ------------------------------------------------------------------ */
/* reader                                                              */
/* ------------------------------------------------------------------ */

void be_reader_init(be_reader *r, const void *buf, size_t len) {
    if (!r) return;
    r->buf = (const uint8_t *)buf;
    r->len = len;
    r->off = 0;
    r->err = 0;
}

int be_reader_ok(const be_reader *r) { return r && r->err == 0; }

size_t be_reader_remaining(const be_reader *r) {
    if (!r || r->off >= r->len) return 0;
    return r->len - r->off;
}

static int r_need(be_reader *r, size_t n) {
    if (!r) return BE_ERR_INTERNAL;
    if (r->err) return r->err;
    if (n > r->len - r->off) {
        r->err = BE_ERR_DECODE;
        return r->err;
    }
    return 0;
}

int be_reader_u8(be_reader *r, uint8_t *out) {
    if (r_need(r, 1u)) return r->err;
    if (out) *out = r->buf[r->off];
    r->off += 1u;
    return 0;
}

int be_reader_u16(be_reader *r, uint16_t *out) {
    if (r_need(r, 2u)) return r->err;
    if (out) *out = get_u16(r->buf + r->off);
    r->off += 2u;
    return 0;
}

int be_reader_u32(be_reader *r, uint32_t *out) {
    if (r_need(r, 4u)) return r->err;
    if (out) *out = get_u32(r->buf + r->off);
    r->off += 4u;
    return 0;
}

int be_reader_u64(be_reader *r, uint64_t *out) {
    if (r_need(r, 8u)) return r->err;
    if (out) *out = get_u64(r->buf + r->off);
    r->off += 8u;
    return 0;
}

int be_reader_i32(be_reader *r, int32_t *out) {
    uint32_t u = 0;
    if (be_reader_u32(r, &u)) return r->err;
    if (out) *out = (int32_t)u;
    return 0;
}

int be_reader_i64(be_reader *r, int64_t *out) {
    uint64_t u = 0;
    if (be_reader_u64(r, &u)) return r->err;
    if (out) *out = (int64_t)u;
    return 0;
}

int be_reader_f32(be_reader *r, float *out) {
    uint32_t bits = 0;
    float f;
    if (be_reader_u32(r, &bits)) return r->err;
    memcpy(&f, &bits, sizeof(f));
    if (out) *out = f;
    return 0;
}

int be_reader_f64(be_reader *r, double *out) {
    uint64_t bits = 0;
    double d;
    if (be_reader_u64(r, &bits)) return r->err;
    memcpy(&d, &bits, sizeof(d));
    if (out) *out = d;
    return 0;
}

int be_reader_bool(be_reader *r, int *out) {
    uint8_t b = 0;
    if (be_reader_u8(r, &b)) return r->err;
    if (out) *out = b ? 1 : 0;
    return 0;
}

int be_reader_str(be_reader *r, const char **out, uint32_t *len) {
    uint32_t n = 0;
    if (be_reader_u32(r, &n)) return r->err;
    if (r_need(r, n)) return r->err;
    if (out) *out = (const char *)(r->buf + r->off);
    if (len) *len = n;
    r->off += n;
    return 0;
}

int be_reader_bytes(be_reader *r, const void **out, uint32_t *len) {
    uint32_t n = 0;
    if (be_reader_u32(r, &n)) return r->err;
    if (r_need(r, n)) return r->err;
    if (out) *out = r->buf + r->off;
    if (len) *len = n;
    r->off += n;
    return 0;
}

#define BE_MAX_STRING_ARRAY_ITEMS (1u << 20)

static int r_string_array_with_arena(be_reader *r, be_value *v, be_arena *arena) {
    uint32_t i;
    const char **items;
    char **writable;
    items = (const char **)be_arena_alloc(
        arena, (size_t)(v->count + 1u) * sizeof(char *));
    if (!items) return BE_ERR_DECODE;
    writable = (char **)(uintptr_t)items;
    for (i = 0; i < v->count; i++) {
        uint32_t n = 0;
        if (be_reader_u32(r, &n)) return r->err;
        if (r_need(r, n)) return r->err;
        writable[i] = be_arena_strndup(arena, (const char *)(r->buf + r->off), n);
        if (!writable[i]) return BE_ERR_DECODE;
        r->off += n;
    }
    writable[v->count] = NULL;
    v->v.str_array.items = items;
    return 0;
}

static int r_string_array_owned(be_reader *r, be_value *v) {
    uint32_t i;
    char **items;
    items = (char **)calloc((size_t)v->count + 1u, sizeof(char *));
    if (!items) return BE_ERR_DECODE;
    for (i = 0; i < v->count; i++) {
        uint32_t n = 0;
        if (be_reader_u32(r, &n) || r_need(r, n)) {
            uint32_t j;
            for (j = 0; j < i; j++) free(items[j]);
            free(items);
            return r->err ? r->err : BE_ERR_DECODE;
        }
        items[i] = (char *)malloc((size_t)n + 1u);
        if (!items[i]) {
            uint32_t j;
            for (j = 0; j < i; j++) free(items[j]);
            free(items);
            return BE_ERR_DECODE;
        }
        if (n) memcpy(items[i], r->buf + r->off, n);
        items[i][n] = '\0';
        r->off += n;
    }
    v->v.str_array.items = (const char *const *)items;
    v->flags |= BE_VAL_F_OWNED;
    return 0;
}

int be_reader_value_ex(be_reader *r, be_value *v, be_arena *arena) {
    uint8_t kind, flags;
    uint16_t reserved;
    uint32_t count, len;
    if (!r || !v) return BE_ERR_INTERNAL;
    *v = be_value_void();
    if (be_reader_u8(r, &kind) || be_reader_u8(r, &flags) ||
        be_reader_u16(r, &reserved) || be_reader_u32(r, &count) ||
        be_reader_u32(r, &len)) {
        return r->err;
    }
    (void)reserved;
    v->kind = kind;
    v->flags = (uint8_t)(flags & (BE_VAL_F_INOUT | BE_VAL_F_NULL));
    switch (kind) {
    case BE_VAL_VOID:
        break;
    case BE_VAL_I32:
        if (be_reader_i32(r, &v->v.i32)) return r->err;
        break;
    case BE_VAL_U32:
        if (be_reader_u32(r, &v->v.u32)) return r->err;
        break;
    case BE_VAL_I64:
        if (be_reader_i64(r, &v->v.i64)) return r->err;
        break;
    case BE_VAL_U64:
        if (be_reader_u64(r, &v->v.u64)) return r->err;
        break;
    case BE_VAL_BOOL: {
        int b = 0;
        if (be_reader_bool(r, &b)) return r->err;
        v->v.b = (uint8_t)(b ? 1 : 0);
        break;
    }
    case BE_VAL_F32:
        if (be_reader_f32(r, &v->v.f32)) return r->err;
        break;
    case BE_VAL_F64:
        if (be_reader_f64(r, &v->v.f64)) return r->err;
        break;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR: {
        const char *s;
        /* The value prefix already carried the byte length, so this is a
         * raw slice, not another length-prefixed be_reader_str(). */
        if (r_need(r, len)) return r->err;
        s = (const char *)(r->buf + r->off);
        r->off += len;
        v->len = len;
        if (arena) {
            char *copy = be_arena_strndup(arena, s, len);
            if (!copy) return BE_ERR_DECODE;
            v->v.str = copy;
        } else {
            v->v.str = s;
        }
        break;
    }
    case BE_VAL_BYTES: {
        const void *p;
        if (r_need(r, len)) return r->err;
        p = r->buf + r->off;
        r->off += len;
        v->len = len;
        if (arena) {
            void *copy = be_arena_alloc(arena, (size_t)len + 1u);
            if (!copy) return BE_ERR_DECODE;
            if (len) memcpy(copy, p, len);
            ((uint8_t *)copy)[len] = 0u;
            v->v.bytes = (const uint8_t *)copy;
        } else {
            v->v.bytes = (const uint8_t *)p;
        }
        break;
    }
    case BE_VAL_PTR: {
        uint64_t u = 0;
        if (be_reader_u64(r, &u)) return r->err;
        v->v.ptr = (const void *)(uintptr_t)u;
        if (!u) v->flags |= BE_VAL_F_NULL;
        break;
    }
    case BE_VAL_STRING_ARRAY:
        if (count > BE_MAX_STRING_ARRAY_ITEMS) return BE_ERR_DECODE;
        v->count = count;
        if (arena) {
            if (r_string_array_with_arena(r, v, arena)) return BE_ERR_DECODE;
        } else {
            if (r_string_array_owned(r, v)) return BE_ERR_DECODE;
        }
        break;
    default:
        return BE_ERR_DECODE;
    }
    return 0;
}

int be_reader_value(be_reader *r, be_value *v) {
    return be_reader_value_ex(r, v, NULL);
}

int be_reader_values(be_reader *r, be_value *vals, uint32_t count) {
    uint32_t i;
    if (!r || !vals) return BE_ERR_INTERNAL;
    for (i = 0; i < count; i++) {
        if (be_reader_value_ex(r, &vals[i], NULL)) return r->err;
    }
    return 0;
}

int be_reader_inout(be_reader *r, be_value *v) {
    int rc = be_reader_value(r, v);
    if (rc) return rc;
    if (!(v->flags & BE_VAL_F_INOUT)) return BE_ERR_BAD_VALUE;
    return 0;
}

/* ------------------------------------------------------------------ */
/* trace: JSONL, layer server-wire / server-c (INTERFACES.md section 8) */
/* ------------------------------------------------------------------ */

/* Minimal SHA-256 (FIPS 180-4) used only to fingerprint large byte buffers
 * in trace output, as required by the frozen trace schema. */
typedef struct be_sha256 {
    uint32_t h[8];
    uint64_t total;
    uint8_t buf[64];
    size_t used;
} be_sha256;

static const uint32_t be_sha_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu,
    0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u, 0xd807aa98u, 0x12835b01u,
    0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u,
    0xc19bf174u, 0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu,
    0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau, 0x983e5152u,
    0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u,
    0x06ca6351u, 0x14292967u, 0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu,
    0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u,
    0xd6990624u, 0xf40e3585u, 0x106aa070u, 0x19a4c116u, 0x1e376c08u,
    0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu,
    0x682e6ff3u, 0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u,
    0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u};

#define ROTR32(x, n) (((x) >> (n)) | ((x) << (32 - (n))))

static void be_sha256_block(be_sha256 *s, const uint8_t *p) {
    uint32_t w[64], a, b, c, d, e, f, g, h;
    int i;
    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    }
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ROTR32(w[i - 15], 7) ^ ROTR32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ROTR32(w[i - 2], 17) ^ ROTR32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    a = s->h[0]; b = s->h[1]; c = s->h[2]; d = s->h[3];
    e = s->h[4]; f = s->h[5]; g = s->h[6]; h = s->h[7];
    for (i = 0; i < 64; i++) {
        uint32_t S1 = ROTR32(e, 6) ^ ROTR32(e, 11) ^ ROTR32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t t1 = h + S1 + ch + be_sha_k[i] + w[i];
        uint32_t S0 = ROTR32(a, 2) ^ ROTR32(a, 13) ^ ROTR32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t t2 = S0 + maj;
        h = g; g = f; f = e; e = d + t1;
        d = c; c = b; b = a; a = t1 + t2;
    }
    s->h[0] += a; s->h[1] += b; s->h[2] += c; s->h[3] += d;
    s->h[4] += e; s->h[5] += f; s->h[6] += g; s->h[7] += h;
}

static void be_sha256_init(be_sha256 *s) {
    static const uint32_t iv[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u,
                                   0xa54ff53au, 0x510e527fu, 0x9b05688cu,
                                   0x1f83d9abu, 0x5be0cd19u};
    memcpy(s->h, iv, sizeof(iv));
    s->total = 0;
    s->used = 0;
}

static void be_sha256_update(be_sha256 *s, const void *data, size_t n) {
    const uint8_t *p = (const uint8_t *)data;
    s->total += n;
    while (n) {
        size_t take = 64u - s->used;
        if (take > n) take = n;
        memcpy(s->buf + s->used, p, take);
        s->used += take;
        p += take;
        n -= take;
        if (s->used == 64u) {
            be_sha256_block(s, s->buf);
            s->used = 0;
        }
    }
}

static void be_sha256_final(be_sha256 *s, uint8_t out[32]) {
    uint64_t bits = s->total * 8u;
    int i;
    s->buf[s->used++] = 0x80u;
    if (s->used > 56u) {
        while (s->used < 64u) s->buf[s->used++] = 0u;
        be_sha256_block(s, s->buf);
        s->used = 0;
    }
    while (s->used < 56u) s->buf[s->used++] = 0u;
    for (i = 7; i >= 0; i--) s->buf[s->used++] = (uint8_t)(bits >> (i * 8));
    be_sha256_block(s, s->buf);
    for (i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(s->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(s->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(s->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)s->h[i];
    }
}

static FILE *g_trace_fp;
static int g_trace_owned;
static int g_trace_active;
static pthread_mutex_t g_trace_mu = PTHREAD_MUTEX_INITIALIZER;

const char *be_trace_layer_name(be_trace_layer layer) {
    switch (layer) {
    case BE_TRACE_LAYER_PROXY_WIRE: return "proxy-wire";
    case BE_TRACE_LAYER_PROXY_C: return "proxy-c";
    case BE_TRACE_LAYER_SERVER_WIRE: return "server-wire";
    case BE_TRACE_LAYER_SERVER_C: return "server-c";
    default: return "unknown";
    }
}

const char *be_msg_type_name(uint16_t type) {
    switch (type) {
    case BE_MSG_REQUEST: return "REQUEST";
    case BE_MSG_RESPONSE: return "RESPONSE";
    case BE_MSG_CALLBACK: return "CALLBACK";
    case BE_MSG_CALLBACK_RESULT: return "CALLBACK_RESULT";
    case BE_MSG_ERROR: return "ERROR";
    default: return "UNKNOWN";
    }
}

const char *be_status_name(int32_t status) {
    switch (status) {
    case BE_OK: return "BE_OK";
    case BE_ERR_PROTOCOL: return "BE_ERR_PROTOCOL";
    case BE_ERR_BAD_MAGIC: return "BE_ERR_BAD_MAGIC";
    case BE_ERR_VERSION: return "BE_ERR_VERSION";
    case BE_ERR_MSG_TOO_LARGE: return "BE_ERR_MSG_TOO_LARGE";
    case BE_ERR_DECODE: return "BE_ERR_DECODE";
    case BE_ERR_ENCODE: return "BE_ERR_ENCODE";
    case BE_ERR_IO: return "BE_ERR_IO";
    case BE_ERR_TIMEOUT: return "BE_ERR_TIMEOUT";
    case BE_ERR_DISCONNECTED: return "BE_ERR_DISCONNECTED";
    case BE_ERR_UNKNOWN_FN: return "BE_ERR_UNKNOWN_FN";
    case BE_ERR_LIB_SYMBOL: return "BE_ERR_LIB_SYMBOL";
    case BE_ERR_UNSUPPORTED: return "BE_ERR_UNSUPPORTED";
    case BE_ERR_BUSY: return "BE_ERR_BUSY";
    case BE_ERR_CALLBACK: return "BE_ERR_CALLBACK";
    case BE_ERR_INTERNAL: return "BE_ERR_INTERNAL";
    case BE_ERR_NO_SERVER: return "BE_ERR_NO_SERVER";
    case BE_ERR_PEER_CRED: return "BE_ERR_PEER_CRED";
    case BE_ERR_CANCELLED: return "BE_ERR_CANCELLED";
    case BE_ERR_NOT_CONNECTED: return "BE_ERR_NOT_CONNECTED";
    case BE_ERR_TOO_MANY_ARGS: return "BE_ERR_TOO_MANY_ARGS";
    case BE_ERR_BAD_VALUE: return "BE_ERR_BAD_VALUE";
    case BE_ERR_REENTRANT: return "BE_ERR_REENTRANT";
    case BE_ERR_DUPLICATE: return "BE_ERR_DUPLICATE";
    case BE_ERR_NOT_FOUND: return "BE_ERR_NOT_FOUND";
    default: return "UNKNOWN_STATUS";
    }
}

int be_trace_enabled(void) { return g_trace_active; }

int be_trace_set_path(const char *path) {
    FILE *fp = NULL;
    int owned = 0;
    if (path && *path) {
        if (!strcmp(path, "-")) {
            fp = stderr;
        } else {
            fp = fopen(path, "ae"); /* 'e' = O_CLOEXEC: no fd leak into helpers */
            if (!fp) return BE_ERR_IO;
            owned = 1;
        }
    }
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_fp && g_trace_owned) fclose(g_trace_fp);
    g_trace_fp = fp;
    g_trace_owned = owned;
    g_trace_active = fp != NULL;
    pthread_mutex_unlock(&g_trace_mu);
    return 0;
}

void be_trace_init(void) {
    const char *file = getenv("BE_TRACE_FILE");
    const char *on = getenv("BE_TRACE");
    if (file && *file) {
        (void)be_trace_set_path(file);
        return;
    }
    if (on && *on && strcmp(on, "0") != 0) {
        (void)be_trace_set_path("-");
    }
}

void be_trace_shutdown(void) {
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_fp && g_trace_owned) fclose(g_trace_fp);
    g_trace_fp = NULL;
    g_trace_owned = 0;
    g_trace_active = 0;
    pthread_mutex_unlock(&g_trace_mu);
}

static uint64_t be_trace_ts_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_REALTIME, &ts) != 0) return 0;
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)(ts.tv_nsec / 1000);
}

static void trace_json_string(FILE *fp, const char *s, uint32_t len) {
    uint32_t i;
    fputc('"', fp);
    for (i = 0; i < len; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"': fputs("\\\"", fp); break;
        case '\\': fputs("\\\\", fp); break;
        case '\b': fputs("\\b", fp); break;
        case '\f': fputs("\\f", fp); break;
        case '\n': fputs("\\n", fp); break;
        case '\r': fputs("\\r", fp); break;
        case '\t': fputs("\\t", fp); break;
        default:
            if (c < 0x20u) {
                fprintf(fp, "\\u%04x", (unsigned)c);
            } else {
                fputc((int)c, fp);
            }
            break;
        }
    }
    fputc('"', fp);
}

static void trace_hex(FILE *fp, const uint8_t *p, uint32_t len) {
    uint32_t i;
    static const char *hex = "0123456789abcdef";
    for (i = 0; i < len; i++) {
        fputc(hex[(p[i] >> 4) & 0xfu], fp);
        fputc(hex[p[i] & 0xfu], fp);
    }
}

static const char *trace_kind_name(uint8_t kind) {
    switch (kind) {
    case BE_VAL_VOID: return "void";
    case BE_VAL_I32: return "i32";
    case BE_VAL_U32: return "u32";
    case BE_VAL_I64: return "i64";
    case BE_VAL_U64: return "u64";
    case BE_VAL_BOOL: return "bool";
    case BE_VAL_F32: return "f32";
    case BE_VAL_F64: return "f64";
    case BE_VAL_STRING: return "string";
    case BE_VAL_BYTES: return "bytes";
    case BE_VAL_PTR: return "ptr";
    case BE_VAL_STRING_ARRAY: return "string_array";
    case BE_VAL_FREE_STR: return "free_str";
    default: return "unknown";
    }
}

#define BE_TRACE_BYTES_HASH_AT 64u

static void trace_value(FILE *fp, const be_value *v) {
    if (!v) {
        fputs("{\"kind\":\"void\"}", fp);
        return;
    }
    fprintf(fp, "{\"kind\":\"%s\"", trace_kind_name(v->kind));
    switch (v->kind) {
    case BE_VAL_VOID:
        break;
    case BE_VAL_I32:
        fprintf(fp, ",\"v\":%d", (int)v->v.i32);
        break;
    case BE_VAL_U32:
        fprintf(fp, ",\"v\":%u", (unsigned)v->v.u32);
        break;
    case BE_VAL_I64:
        fprintf(fp, ",\"v\":%lld", (long long)v->v.i64);
        break;
    case BE_VAL_U64:
        fprintf(fp, ",\"v\":%llu", (unsigned long long)v->v.u64);
        break;
    case BE_VAL_BOOL:
        fprintf(fp, ",\"v\":%d", v->v.b ? 1 : 0);
        break;
    case BE_VAL_F32:
        fprintf(fp, ",\"v\":%.9g", (double)v->v.f32);
        break;
    case BE_VAL_F64:
        fprintf(fp, ",\"v\":%.17g", v->v.f64);
        break;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
        fprintf(fp, ",\"len\":%u,\"v\":", (unsigned)v->len);
        if (v->v.str) {
            trace_json_string(fp, v->v.str, v->len);
        } else {
            fputs("null", fp);
        }
        break;
    case BE_VAL_BYTES: {
        uint32_t len = v->v.bytes ? v->len : 0u;
        fprintf(fp, ",\"len\":%u", (unsigned)len);
        if (!v->v.bytes) {
            fputs(",\"sha256\":null", fp);
        } else if (len > BE_TRACE_BYTES_HASH_AT) {
            be_sha256 s;
            uint8_t digest[32];
            char hexbuf[65];
            int i;
            be_sha256_init(&s);
            be_sha256_update(&s, v->v.bytes, len);
            be_sha256_final(&s, digest);
            for (i = 0; i < 32; i++) {
                static const char *h = "0123456789abcdef";
                hexbuf[i * 2] = h[(digest[i] >> 4) & 0xf];
                hexbuf[i * 2 + 1] = h[digest[i] & 0xf];
            }
            hexbuf[64] = '\0';
            fprintf(fp, ",\"sha256\":\"%s\"", hexbuf);
        } else {
            fputs(",\"v\":\"", fp);
            trace_hex(fp, v->v.bytes, len);
            fputs("\"", fp);
        }
        break;
    }
    case BE_VAL_PTR:
        fprintf(fp, ",\"v\":\"0x%llx\"",
                (unsigned long long)(uintptr_t)v->v.ptr);
        break;
    case BE_VAL_STRING_ARRAY: {
        uint32_t i;
        fprintf(fp, ",\"count\":%u,\"items\":[", (unsigned)v->count);
        for (i = 0; i < v->count; i++) {
            const char *item = v->v.str_array.items ? v->v.str_array.items[i] : NULL;
            uint32_t n = item ? (uint32_t)strlen(item) : 0u;
            if (i) fputc(',', fp);
            fprintf(fp, "{\"kind\":\"string\",\"len\":%u,\"v\":", (unsigned)n);
            if (item) {
                trace_json_string(fp, item, n);
            } else {
                fputs("null", fp);
            }
            fputc('}', fp);
        }
        fputc(']', fp);
        break;
    }
    default:
        break;
    }
    fputc('}', fp);
}

static void trace_values(FILE *fp, const be_value *vals, uint32_t argc) {
    uint32_t i;
    fputc('[', fp);
    for (i = 0; i < argc; i++) {
        if (i) fputc(',', fp);
        trace_value(fp, &vals[i]);
    }
    fputc(']', fp);
}

static void trace_begin(FILE *fp, be_trace_layer layer) {
    fprintf(fp, "{\"ts_us\":%llu,\"layer\":\"%s\"",
            (unsigned long long)be_trace_ts_us(), be_trace_layer_name(layer));
}

static void trace_end(FILE *fp) {
    fputs("}\n", fp);
    fflush(fp);
}

void be_trace_wire(be_server_trace_layer layer, int dir_tx, uint16_t msg_type,
                   uint64_t request_id, uint32_t fn_id, uint64_t token,
                   uint32_t flags, size_t payload_len) {
    FILE *fp;
    if (!g_trace_active) return;
    pthread_mutex_lock(&g_trace_mu);
    fp = g_trace_fp;
    if (!fp) {
        pthread_mutex_unlock(&g_trace_mu);
        return;
    }
    trace_begin(fp, layer);
    fprintf(fp, ",\"dir\":\"%s\",\"msg\":\"%s\",\"request_id\":%llu,"
                "\"fn_id\":%u,\"token\":%llu,\"payload_len\":%llu,\"flags\":%u",
            dir_tx ? "tx" : "rx", be_msg_type_name(msg_type),
            (unsigned long long)request_id, (unsigned)fn_id,
            (unsigned long long)token, (unsigned long long)payload_len,
            (unsigned)flags);
    trace_end(fp);
    pthread_mutex_unlock(&g_trace_mu);
}

static void trace_call_common(be_server_trace_layer layer, uint32_t fn_id,
                              const char *fn_name, const be_value *args,
                              uint32_t argc, const be_value *ret, int32_t status,
                              uint64_t request_id) {
    FILE *fp;
    if (!g_trace_active) return;
    pthread_mutex_lock(&g_trace_mu);
    fp = g_trace_fp;
    if (!fp) {
        pthread_mutex_unlock(&g_trace_mu);
        return;
    }
    trace_begin(fp, layer);
    fprintf(fp, ",\"dir\":\"tx\",\"request_id\":%llu,\"fn_id\":%u,\"fn\":",
            (unsigned long long)request_id, (unsigned)fn_id);
    if (fn_name) {
        trace_json_string(fp, fn_name, (uint32_t)strlen(fn_name));
    } else {
        fputs("null", fp);
    }
    fputs(",\"args\":", fp);
    trace_values(fp, args, argc);
    fputs(",\"ret\":", fp);
    trace_value(fp, ret);
    fprintf(fp, ",\"status\":%d", (int)status);
    trace_end(fp);
    pthread_mutex_unlock(&g_trace_mu);
}

void be_trace_call(be_server_trace_layer layer, uint32_t fn_id,
                   const char *fn_name, const be_value *args, uint32_t argc,
                   const be_value *ret, int32_t status, uint64_t request_id) {
    trace_call_common(layer, fn_id, fn_name, args, argc, ret, status,
                      request_id);
}

void be_trace_call_ex(be_server_trace_layer layer, uint32_t fn_id,
                      const char *fn_name, const char *symbol,
                      const be_value *args, uint32_t argc, const be_value *ret,
                      int32_t status, uint64_t request_id, int32_t lib_status) {
    FILE *fp;
    if (!g_trace_active) return;
    pthread_mutex_lock(&g_trace_mu);
    fp = g_trace_fp;
    if (!fp) {
        pthread_mutex_unlock(&g_trace_mu);
        return;
    }
    trace_begin(fp, layer);
    fprintf(fp, ",\"dir\":\"tx\",\"request_id\":%llu,\"fn_id\":%u,\"fn\":",
            (unsigned long long)request_id, (unsigned)fn_id);
    if (fn_name) {
        trace_json_string(fp, fn_name, (uint32_t)strlen(fn_name));
    } else {
        fputs("null", fp);
    }
    fputs(",\"symbol\":", fp);
    if (symbol) {
        trace_json_string(fp, symbol, (uint32_t)strlen(symbol));
    } else {
        fputs("null", fp);
    }
    fputs(",\"args\":", fp);
    trace_values(fp, args, argc);
    fputs(",\"ret\":", fp);
    trace_value(fp, ret);
    fprintf(fp, ",\"status\":%d,\"lib_status\":%d", (int)status, (int)lib_status);
    trace_end(fp);
    pthread_mutex_unlock(&g_trace_mu);
}

void be_trace_callback(be_server_trace_layer layer, int dir_tx, uint64_t token,
                       const char *proto_name, uint32_t proto_id,
                       int32_t status) {
    FILE *fp;
    if (!g_trace_active) return;
    pthread_mutex_lock(&g_trace_mu);
    fp = g_trace_fp;
    if (!fp) {
        pthread_mutex_unlock(&g_trace_mu);
        return;
    }
    trace_begin(fp, layer);
    fprintf(fp, ",\"dir\":\"%s\",\"token\":%llu,\"proto_id\":%u,\"proto\":",
            dir_tx ? "tx" : "rx", (unsigned long long)token, (unsigned)proto_id);
    if (proto_name) {
        trace_json_string(fp, proto_name, (uint32_t)strlen(proto_name));
    } else {
        fputs("null", fp);
    }
    fprintf(fp, ",\"status\":%d", (int)status);
    trace_end(fp);
    pthread_mutex_unlock(&g_trace_mu);
}
