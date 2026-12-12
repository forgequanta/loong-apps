/*
 * common/values.h -- FROZEN value model and wire encoding for the bridge.
 *
 * Owner: T00.  Read-only for all other tasks; changes require a protocol
 * version bump and a T00 notification (see docs/rpc-bridge/INTERFACES.md).
 *
 * A be_value is the only currency between generated wrappers, the proxy
 * runtime, the server runtime and the adapters.  It is deliberately a plain
 * tagged union: no ownership is implied by the type alone, the flags say who
 * owns heap buffers.
 *
 * Wire encoding (little-endian), per value:
 *
 *   u8  kind          be_value_kind
 *   u8  flags         BE_VAL_F_* (informational; receivers may ignore)
 *   u16 reserved      must be 0
 *   u32 count         string_array element count, otherwise 0
 *   u32 len           string/bytes byte length, otherwise 0
 *   payload:
 *     VOID            (none)
 *     I32, U32        4 bytes
 *     I64, U64        8 bytes
 *     BOOL            1 byte, 0 or 1
 *     F32             4 bytes IEEE-754
 *     F64             8 bytes IEEE-754
 *     STRING          len bytes, NO NUL terminator on the wire
 *     FREE_STR        len bytes, NO NUL terminator on the wire
 *     BYTES           len bytes
 *     PTR             8-byte unsigned token/address (0 = null)
 *     STRING_ARRAY    count * (u32 len + len bytes)
 *
 * Strings are binary-safe (length carried separately).  The server side is
 * responsible for producing NUL-terminated copies before calling the real
 * library; see be_arena / be_value_cstr().
 *
 * Inout support is explicit:
 *   - the request carries the initial value of each inout argument;
 *   - the response carries the updated value(s) in argument order;
 *   - generated wrappers copy the decoded value back into the caller's
 *     pointer (int32_t*, int64_t*, uint32_t*, bool*, double*).
 * BE_VAL_F_INOUT marks a value that participates in this round-trip.
 */

#ifndef BE_COMMON_VALUES_H
#define BE_COMMON_VALUES_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* value model                                                         */
/* ------------------------------------------------------------------ */

typedef enum be_value_kind {
    BE_VAL_VOID = 0,
    BE_VAL_I32 = 1,
    BE_VAL_U32 = 2,
    BE_VAL_I64 = 3,
    BE_VAL_U64 = 4,
    BE_VAL_BOOL = 5,
    BE_VAL_F32 = 6,
    BE_VAL_F64 = 7,
    BE_VAL_STRING = 8,
    BE_VAL_BYTES = 9,
    BE_VAL_PTR = 10,
    BE_VAL_STRING_ARRAY = 11,
    BE_VAL_FREE_STR = 12
} be_value_kind;

/* Ownership and role flags. */
enum {
    /* The pointed-to storage (str/bytes/str_array and each item) was
     * allocated with malloc by a decode function and must be released with
     * be_value_release().  Never set this on values passed into a writer:
     * writers only borrow. */
    BE_VAL_F_OWNED = 1u << 0,
    /* This value is an inout argument: request initial value, response
     * updated value. */
    BE_VAL_F_INOUT = 1u << 1,
    /* Caller explicitly passed null (string/bytes/ptr). */
    BE_VAL_F_NULL = 1u << 2
};

typedef struct be_value {
    uint8_t kind;      /* be_value_kind */
    uint8_t flags;     /* BE_VAL_F_* */
    uint16_t reserved; /* must be 0 */
    uint32_t count;    /* BE_VAL_STRING_ARRAY element count */
    uint32_t len;      /* STRING/FREE_STR/BYTES byte length */
    union {
        int32_t i32;
        uint32_t u32;
        int64_t i64;
        uint64_t u64;
        uint8_t b; /* bool: 0 or 1 */
        float f32;
        double f64;
        const char *str;          /* STRING/FREE_STR; not NUL-terminated   */
        const uint8_t *bytes;     /* BYTES                                 */
        const void *ptr;          /* PTR (always transmitted as u64)       */
        struct {
            /* count NUL-terminated C strings (koffi pointer("str") gives a
             * char** whose items are NUL-terminated).  The wire format still
             * carries an explicit length per item, so the receiver is not
             * dependent on NUL termination. */
            const char *const *items;
        } str_array;
    } v;
} be_value;

/* Static initializers.  These are header-only so generated code and tests
 * need no extra .c file.  Strings are borrowed, not copied. */
static inline be_value be_value_void(void) {
    be_value x;
    x.kind = BE_VAL_VOID; x.flags = 0; x.reserved = 0; x.count = 0; x.len = 0;
    x.v.u64 = 0;
    return x;
}
static inline be_value be_value_i32(int32_t v) {
    be_value x = be_value_void(); x.kind = BE_VAL_I32; x.v.i32 = v; return x;
}
static inline be_value be_value_u32(uint32_t v) {
    be_value x = be_value_void(); x.kind = BE_VAL_U32; x.v.u32 = v; return x;
}
static inline be_value be_value_i64(int64_t v) {
    be_value x = be_value_void(); x.kind = BE_VAL_I64; x.v.i64 = v; return x;
}
static inline be_value be_value_u64(uint64_t v) {
    be_value x = be_value_void(); x.kind = BE_VAL_U64; x.v.u64 = v; return x;
}
static inline be_value be_value_bool(int v) {
    be_value x = be_value_void(); x.kind = BE_VAL_BOOL; x.v.b = v ? 1u : 0u; return x;
}
static inline be_value be_value_f32(float v) {
    be_value x = be_value_void(); x.kind = BE_VAL_F32; x.v.f32 = v; return x;
}
static inline be_value be_value_f64(double v) {
    be_value x = be_value_void(); x.kind = BE_VAL_F64; x.v.f64 = v; return x;
}
static inline be_value be_value_str(const char *s, uint32_t len) {
    be_value x = be_value_void(); x.kind = BE_VAL_STRING;
    x.v.str = s; x.len = len; if (!s) x.flags |= BE_VAL_F_NULL;
    return x;
}
static inline be_value be_value_free_str(const char *s, uint32_t len) {
    be_value x = be_value_str(s, len); x.kind = BE_VAL_FREE_STR; return x;
}
static inline be_value be_value_bytes(const void *p, uint32_t len) {
    be_value x = be_value_void(); x.kind = BE_VAL_BYTES;
    x.v.bytes = (const uint8_t *)p; x.len = len;
    if (!p) x.flags |= BE_VAL_F_NULL;
    return x;
}
static inline be_value be_value_ptr(const void *p) {
    be_value x = be_value_void(); x.kind = BE_VAL_PTR; x.v.ptr = p;
    if (!p) x.flags |= BE_VAL_F_NULL;
    return x;
}
static inline be_value be_value_string_array(const char *const *items, uint32_t count) {
    be_value x = be_value_void(); x.kind = BE_VAL_STRING_ARRAY;
    x.v.str_array.items = items; x.count = count;
    if (!items) x.flags |= BE_VAL_F_NULL;
    return x;
}
/* inout constructors: same payload, plus the role flag. */
static inline be_value be_value_inout_i32(int32_t v) {
    be_value x = be_value_i32(v); x.flags |= BE_VAL_F_INOUT; return x;
}
static inline be_value be_value_inout_u32(uint32_t v) {
    be_value x = be_value_u32(v); x.flags |= BE_VAL_F_INOUT; return x;
}
static inline be_value be_value_inout_i64(int64_t v) {
    be_value x = be_value_i64(v); x.flags |= BE_VAL_F_INOUT; return x;
}
static inline be_value be_value_inout_bool(int v) {
    be_value x = be_value_bool(v); x.flags |= BE_VAL_F_INOUT; return x;
}
static inline be_value be_value_inout_f64(double v) {
    be_value x = be_value_f64(v); x.flags |= BE_VAL_F_INOUT; return x;
}

/* Translate a C type token used by common/api.json into be_value_kind.
 * Returns BE_VAL_VOID (-1 impossible) for unknown tokens.  Implemented in
 * each side's values.c so the mapping stays in one place. */
int be_value_kind_from_type(const char *type);

/* Release storage owned by a decoded value (BE_VAL_F_OWNED).  Safe on a
 * zeroed/borrowed value.  Does not free the be_value itself. */
void be_value_release(be_value *v);

/* ------------------------------------------------------------------ */
/* arena: NUL-terminated copies for the server side                    */
/* ------------------------------------------------------------------ */

/* Opaque bump/free-list arena.  Created per request by the server; large
 * enough for all strings decoded from one message. */
typedef struct be_arena be_arena;

be_arena *be_arena_create(size_t initial_cap);
void be_arena_destroy(be_arena *a);
void *be_arena_alloc(be_arena *a, size_t size);
/* Copy len bytes and append a NUL.  Returns NULL on OOM/overflow. */
char *be_arena_strndup(be_arena *a, const char *src, uint32_t len);

/* NUL-terminated view of a STRING/FREE_STR value, copied into the arena.
 * Returns NULL for non-string or null values.  The copy is valid until the
 * arena is destroyed. */
const char *be_value_cstr(be_arena *a, const be_value *v);

/* ------------------------------------------------------------------ */
/* writer                                                              */
/* ------------------------------------------------------------------ */

typedef struct be_writer {
    uint8_t *buf;   /* caller-provided buffer                         */
    size_t cap;     /* capacity in bytes                              */
    size_t len;     /* bytes written so far                           */
    int32_t err;    /* 0 or negative BE_ERR_* (sticky)                */
} be_writer;

void be_writer_init(be_writer *w, void *buf, size_t cap);
void be_writer_reset(be_writer *w);
int be_writer_ok(const be_writer *w);

int be_writer_u8(be_writer *w, uint8_t v);
int be_writer_u16(be_writer *w, uint16_t v);
int be_writer_u32(be_writer *w, uint32_t v);
int be_writer_u64(be_writer *w, uint64_t v);
int be_writer_i32(be_writer *w, int32_t v);
int be_writer_i64(be_writer *w, int64_t v);
int be_writer_f32(be_writer *w, float v);
int be_writer_f64(be_writer *w, double v);
int be_writer_bool(be_writer *w, int v);
int be_writer_bytes(be_writer *w, const void *p, uint32_t len);
int be_writer_str(be_writer *w, const char *s, uint32_t len);

/* Encode one value / a vector of values (vector = u32 count + values). */
int be_writer_value(be_writer *w, const be_value *v);
int be_writer_values(be_writer *w, const be_value *vals, uint32_t count);

/* Same as be_writer_value but sets BE_VAL_F_INOUT in the encoded flags. */
int be_writer_inout(be_writer *w, const be_value *v);

/* ------------------------------------------------------------------ */
/* reader                                                              */
/* ------------------------------------------------------------------ */

typedef struct be_reader {
    const uint8_t *buf;
    size_t len;
    size_t off;
    int32_t err; /* 0 or negative BE_ERR_* (sticky) */
} be_reader;

void be_reader_init(be_reader *r, const void *buf, size_t len);
int be_reader_ok(const be_reader *r);
size_t be_reader_remaining(const be_reader *r);

int be_reader_u8(be_reader *r, uint8_t *out);
int be_reader_u16(be_reader *r, uint16_t *out);
int be_reader_u32(be_reader *r, uint32_t *out);
int be_reader_u64(be_reader *r, uint64_t *out);
int be_reader_i32(be_reader *r, int32_t *out);
int be_reader_i64(be_reader *r, int64_t *out);
int be_reader_f32(be_reader *r, float *out);
int be_reader_f64(be_reader *r, double *out);
int be_reader_bool(be_reader *r, int *out);
/* Borrowed slice into the reader's buffer; no copy, no NUL terminator. */
int be_reader_str(be_reader *r, const char **out, uint32_t *len);
int be_reader_bytes(be_reader *r, const void **out, uint32_t *len);

/* Decode one value / a vector.  Without an arena, string storage is
 * borrowed from the reader buffer and BE_VAL_F_OWNED is not set.
 * With an arena, strings and string arrays are copied into it, which is
 * what the server needs before calling the real library. */
int be_reader_value(be_reader *r, be_value *v);
int be_reader_values(be_reader *r, be_value *vals, uint32_t count);
int be_reader_value_ex(be_reader *r, be_value *v, be_arena *arena);

/* Decode an inout value, requiring BE_VAL_F_INOUT in the encoded flags. */
int be_reader_inout(be_reader *r, be_value *v);

/* ------------------------------------------------------------------ */
/* scalar ABI helpers                                                  */
/* ------------------------------------------------------------------ */

/* Convert between the C scalar a generated wrapper receives and a
 * be_value.  Kept inline so no side needs an extra symbol. */
static inline int32_t be_value_as_i32(const be_value *v) {
    return v->kind == BE_VAL_I32 ? v->v.i32 : 0;
}
static inline uint32_t be_value_as_u32(const be_value *v) {
    return v->kind == BE_VAL_U32 ? v->v.u32 : 0u;
}
static inline int64_t be_value_as_i64(const be_value *v) {
    return v->kind == BE_VAL_I64 ? v->v.i64 : 0;
}
static inline uint64_t be_value_as_u64(const be_value *v) {
    return v->kind == BE_VAL_U64 ? v->v.u64 : 0u;
}
static inline int be_value_as_bool(const be_value *v) {
    return v->kind == BE_VAL_BOOL ? (v->v.b != 0) : 0;
}
static inline float be_value_as_f32(const be_value *v) {
    return v->kind == BE_VAL_F32 ? v->v.f32 : 0.0f;
}
static inline double be_value_as_f64(const be_value *v) {
    return v->kind == BE_VAL_F64 ? v->v.f64 : 0.0;
}

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_COMMON_VALUES_H */
