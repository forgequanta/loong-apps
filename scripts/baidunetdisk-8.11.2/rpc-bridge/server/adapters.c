/*
 * server/adapters.c -- special-type adapters on the x86_64 server side.
 *
 * Owner: T06.  Interface: server/adapters.h (frozen, T00).
 *
 * The request arena owns every NUL-terminated buffer we create, so the real
 * library may keep a char* for the duration of the call.  Return values are
 * the opposite direction:
 *
 *   FreeStr  -> write the bytes, then free() the library allocation in this
 *               process (it belongs to the x86_64 libc).
 *   string   -> write the bytes, never free (usually static/borrowed).
 *   char*[]  -> symmetric encoder for the string[] argument shape.
 *
 * All writer helpers are safe on NULL and never leave a library allocation
 * behind on an error path.
 */

#include "server/adapters.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "server/special.h"

/* ------------------------------------------------------------------ */
/* debug switch: void* reconstruction                                  */
/* ------------------------------------------------------------------ */

static atomic_int g_allow_void_ptr = 0;

void be_server_set_allow_void_ptr(int allow) {
    atomic_store_explicit(&g_allow_void_ptr, allow ? 1 : 0,
                          memory_order_relaxed);
}

int be_server_allow_void_ptr(void) {
    return atomic_load_explicit(&g_allow_void_ptr, memory_order_relaxed) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* decoded arguments -> C shapes                                       */
/* ------------------------------------------------------------------ */

const char *be_server_cstr(be_arena *arena, const be_value *v) {
    if (!arena || !v) return NULL;
    if (v->kind != BE_VAL_STRING && v->kind != BE_VAL_FREE_STR) return NULL;
    if (v->v.str == NULL) return NULL;
    /* Length-delimited copy + NUL: binary safe even if the payload has
     * embedded NULs; the C string simply stops at the first one. */
    return be_arena_strndup(arena, v->v.str, v->len);
}

const char **be_server_string_array(be_arena *arena, const be_value *v,
                                    uint32_t *out_count) {
    char **arr;
    uint32_t n;
    uint32_t i;

    if (out_count) *out_count = 0u;
    if (!arena || !v || v->kind != BE_VAL_STRING_ARRAY) return NULL;
    if (v->v.str_array.items == NULL || v->count == 0u) return NULL;

    n = v->count;
    arr = (char **)be_arena_alloc(arena, ((size_t)n + 1u) * sizeof(char *));
    if (!arr) return NULL;
    for (i = 0; i < n; i++) {
        const char *item = v->v.str_array.items[i];
        arr[i] = be_arena_strndup(arena, item ? item : "",
                                  item ? (uint32_t)strlen(item) : 0u);
    }
    arr[n] = NULL; /* C convenience; *out_count stays authoritative */
    if (out_count) *out_count = n;
    return (const char **)arr;
}

void *be_server_void_ptr(const be_value *v) {
    if (!be_server_allow_void_ptr() || v == NULL) return NULL;
    switch (v->kind) {
    case BE_VAL_PTR:
        return (void *)v->v.ptr;
    case BE_VAL_U64:
        return (void *)(uintptr_t)v->v.u64;
    case BE_VAL_I64:
        return (void *)(uintptr_t)v->v.i64;
    default:
        return NULL;
    }
}

/* ------------------------------------------------------------------ */
/* return values -> wire                                               */
/* ------------------------------------------------------------------ */

int be_server_take_free_str(be_writer *w, char *value) {
    be_value v;
    int rc;
    size_t n;

    if (!w) {
        free(value); /* we own it; never leak on the error path */
        return BE_ERR_INTERNAL;
    }
    if (value == NULL) {
        /* NULL FreeStr: encode an empty string and free nothing. */
        v = be_value_free_str("", 0u);
        return be_writer_value(w, &v);
    }
    n = strlen(value);
    if (n > (size_t)UINT32_MAX) {
        free(value);
        return BE_ERR_MSG_TOO_LARGE;
    }
    v = be_value_free_str(value, (uint32_t)n);
    rc = be_writer_value(w, &v); /* copies the bytes out first */
    free(value);                 /* then release the x86_64 libc allocation */
    return rc;
}

int be_server_encode_string(be_writer *w, const char *value) {
    be_value v;
    size_t n;
    if (!w) return BE_ERR_INTERNAL;
    if (value == NULL) {
        v = be_value_str("", 0u);
        return be_writer_value(w, &v);
    }
    n = strlen(value);
    if (n > (size_t)UINT32_MAX) return BE_ERR_MSG_TOO_LARGE;
    v = be_value_str(value, (uint32_t)n);
    return be_writer_value(w, &v); /* borrowed: never freed */
}

#define BE_SERVER_STR_ARRAY_MAX 65536u

int be_server_encode_string_array(be_writer *w, const char *const *items,
                                  uint32_t count) {
    be_value v;
    uint32_t n = 0u;

    if (!w) return BE_ERR_INTERNAL;
    if (items == NULL || count == 0u) {
        v = be_value_string_array(items, 0u);
        return be_writer_value(w, &v);
    }
    if (count > BE_SERVER_STR_ARRAY_MAX) count = 0u;
    while (n < count && items[n] != NULL) n++;
    v = be_value_string_array(items, n);
    return be_writer_value(w, &v);
}

/* ------------------------------------------------------------------ */
/* argument checks (generated dispatch, debug builds)                  */
/* ------------------------------------------------------------------ */

int be_server_check_arg(const be_value *v, be_value_kind expected) {
    if (!v) return BE_ERR_BAD_VALUE;
    if (v->kind != (uint8_t)expected) return BE_ERR_BAD_VALUE;
    return 0;
}

int be_server_check_inout_arg(const be_value *v, be_value_kind expected) {
    if (be_server_check_arg(v, expected) != 0) return BE_ERR_BAD_VALUE;
    if ((v->flags & BE_VAL_F_INOUT) == 0u) return BE_ERR_BAD_VALUE;
    return 0;
}

/* ------------------------------------------------------------------ */
/* inout response builders                                             */
/* ------------------------------------------------------------------ */

be_value be_server_inout_i32(int32_t value) {
    return be_value_inout_i32(value);
}

be_value be_server_inout_u32(uint32_t value) {
    return be_value_inout_u32(value);
}

be_value be_server_inout_i64(int64_t value) {
    return be_value_inout_i64(value);
}

be_value be_server_inout_bool(int value) {
    return be_value_inout_bool(value); /* normalizes to 0/1, 1 byte on wire */
}

be_value be_server_inout_f64(double value) {
    return be_value_inout_f64(value);
}

/* ------------------------------------------------------------------ */
/* browser_engine_free guard (server side)                             */
/* ------------------------------------------------------------------ */

/*
 * A pointer that crosses the RPC boundary is never a library allocation:
 * be_server_cstr() copies request bytes into the per-request arena.  Calling
 * the real browser_engine_free() on such a copy aborts inside glibc
 * ("free(): invalid pointer").  Bridged FreeStr pointers are freed by the
 * proxy (proxy/adapters.c intercepts browser_engine_free), so a REQUEST for
 * this fn_id is always a bridge bug.
 *
 * server/library.c consults be_special_try_call() BEFORE
 * be_dispatch_generated(), so this handler makes the invalid call impossible
 * on the real server path: we return BE_ERR_BAD_VALUE and never touch the
 * library symbol.  Calls that legitimately originate *inside* the x86_64
 * library do not go through be_lib_call()/this registry and are unaffected.
 */
static int be_server_free_guard(be_value *args, uint32_t argc, be_value *ret,
                                void *user) {
    (void)args;
    (void)argc;
    (void)user;
    if (ret) *ret = be_value_u32(0u);
    return BE_ERR_BAD_VALUE; /* refuse; the real free() must never run */
}

BE_REGISTER_SPECIAL("browser_engine_free", be_server_free_guard);

