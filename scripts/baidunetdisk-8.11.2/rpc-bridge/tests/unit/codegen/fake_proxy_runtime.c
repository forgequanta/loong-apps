/*
 * tests/unit/codegen/fake_proxy_runtime.c -- T03 codegen test harness.
 *
 * A deliberately tiny stand-in for the T01/T04 runtime + the T06 adapters.
 * It exists so tests can link generated/proxy_exports.c with
 *   -Wl,--no-undefined
 * and prove that the generated code depends only on the frozen interface:
 *
 *   - T01: be_client_default/be_client_call/be_client_last_request_id/
 *          be_value_release/be_trace_call, the be_arena_* and be_reader_* /
 *          be_writer_* helpers used by the callback invokers;
 *   - T04: be_callbacks_token_for (strong here, overriding the weak stub);
 *   - T01: be_special_try_call (strong here, overriding the weak stub).
 *
 * It also exposes be_test_* knobs so the C driver can assert what the
 * generated wrappers encoded/decoded.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/runtime.h"
#include "proxy/callbacks.h"

/* ------------------------------------------------------------------ */
/* knobs + observations                                               */
/* ------------------------------------------------------------------ */

int be_test_client_calls;
int be_test_client_status;
int be_test_special_calls;
int be_test_special_mode;
uint32_t be_test_special_value;
int be_test_release_count;
int be_test_trace_calls;
uint32_t be_test_last_fn_id;
uint32_t be_test_last_argc;
be_value be_test_last_args[16];
int be_test_ret_kind;
uint32_t be_test_ret_u32;
int32_t be_test_ret_i32;
uint64_t be_test_ret_u64;
const char *be_test_ret_string;
char *be_test_ret_free_string;
int64_t be_test_inout_out;
uint64_t be_test_cb_token;
uint32_t be_test_cb_proto;
uintptr_t be_test_cb_fn;
int be_test_arena_live;

struct be_client {
    int unused;
};

static struct be_client g_fake_client;

/* ------------------------------------------------------------------ */
/* arena                                                              */
/* ------------------------------------------------------------------ */

struct be_arena_chunk {
    struct be_arena_chunk *next;
    size_t cap;
    size_t used;
    unsigned char data[];
};

struct be_arena {
    struct be_arena_chunk *head;
    size_t initial_cap;
};

static size_t be_test_align(size_t n)
{
    return (n + 15u) & ~(size_t)15u;
}

be_arena *be_arena_create(size_t initial_cap)
{
    be_arena *a = (be_arena *)calloc(1u, sizeof(*a));
    if (!a) return NULL;
    a->initial_cap = initial_cap ? initial_cap : 1024u;
    be_test_arena_live++;
    return a;
}

void be_arena_destroy(be_arena *a)
{
    struct be_arena_chunk *c;
    if (!a) return;
    c = a->head;
    while (c) {
        struct be_arena_chunk *next = c->next;
        free(c);
        c = next;
    }
    free(a);
    be_test_arena_live--;
}

void *be_arena_alloc(be_arena *a, size_t size)
{
    struct be_arena_chunk *c;
    size_t need;
    if (!a) return NULL;
    need = be_test_align(size ? size : 1u);
    for (c = a->head; c; c = c->next) {
        if (c->cap - c->used >= need) {
            void *p = c->data + c->used;
            c->used += need;
            return p;
        }
    }
    {
        size_t cap = need > a->initial_cap ? need : a->initial_cap;
        c = (struct be_arena_chunk *)malloc(sizeof(*c) + cap);
        if (!c) return NULL;
        c->cap = cap;
        c->used = need;
        c->next = a->head;
        a->head = c;
        return c->data;
    }
}

char *be_arena_strndup(be_arena *a, const char *src, uint32_t len)
{
    char *p;
    if (!a) return NULL;
    p = (char *)be_arena_alloc(a, (size_t)len + 1u);
    if (!p) return NULL;
    if (src && len) memcpy(p, src, len);
    p[len] = '\0';
    return p;
}

/* ------------------------------------------------------------------ */
/* value release                                                      */
/* ------------------------------------------------------------------ */

void be_value_release(be_value *v)
{
    if (!v) return;
    if ((v->flags & BE_VAL_F_OWNED) != 0u &&
        (v->kind == BE_VAL_STRING || v->kind == BE_VAL_FREE_STR) && v->v.str) {
        free((void *)v->v.str);
        be_test_release_count++;
    }
    *v = be_value_void();
}

/* ------------------------------------------------------------------ */
/* client                                                             */
/* ------------------------------------------------------------------ */

be_client *be_client_default(void)
{
    return &g_fake_client;
}

int be_client_call(be_client *c, uint32_t fn_id, be_value *args, uint32_t argc,
                   be_value *ret)
{
    uint32_t i;
    (void)c;
    be_test_client_calls++;
    be_test_last_fn_id = fn_id;
    be_test_last_argc = argc;
    for (i = 0; i < argc && i < 16u; ++i) be_test_last_args[i] = args[i];
    if (be_test_client_status != 0) return be_test_client_status;

    if (ret) {
        switch (be_test_ret_kind) {
        case BE_VAL_U32: *ret = be_value_u32(be_test_ret_u32); break;
        case BE_VAL_I32: *ret = be_value_i32(be_test_ret_i32); break;
        case BE_VAL_U64: *ret = be_value_u64(be_test_ret_u64); break;
        case BE_VAL_BOOL: *ret = be_value_bool(be_test_ret_u32 != 0u); break;
        case BE_VAL_STRING:
            *ret = be_value_str(be_test_ret_string,
                                be_test_ret_string
                                    ? (uint32_t)strlen(be_test_ret_string) : 0u);
            break;
        case BE_VAL_FREE_STR: {
            char *p = be_test_ret_free_string;
            be_test_ret_free_string = NULL;
            *ret = be_value_free_str(p, p ? (uint32_t)strlen(p) : 0u);
            if (p) ret->flags |= BE_VAL_F_OWNED;
            break;
        }
        default: *ret = be_value_void(); break;
        }
    }

    for (i = 0; i < argc; ++i) {
        if ((args[i].flags & BE_VAL_F_INOUT) == 0u) continue;
        switch (args[i].kind) {
        case BE_VAL_I32: args[i] = be_value_inout_i32((int32_t)be_test_inout_out); break;
        case BE_VAL_U32: args[i] = be_value_inout_u32((uint32_t)be_test_inout_out); break;
        case BE_VAL_I64: args[i] = be_value_inout_i64(be_test_inout_out); break;
        case BE_VAL_BOOL: args[i] = be_value_inout_bool(be_test_inout_out != 0); break;
        case BE_VAL_F64: args[i] = be_value_inout_f64((double)be_test_inout_out); break;
        default: break;
        }
    }
    return 0;
}

uint64_t be_client_last_request_id(const be_client *c)
{
    (void)c;
    return (uint64_t)be_test_client_calls;
}

/* ------------------------------------------------------------------ */
/* special registry (strong; overrides the generated weak stub)       */
/* ------------------------------------------------------------------ */

int be_special_try_call(uint32_t fn_id, const char *fn_name, be_value *args,
                        uint32_t argc, be_value *ret)
{
    (void)fn_id; (void)fn_name; (void)args; (void)argc;
    be_test_special_calls++;
    if (!be_test_special_mode) return 0;
    if (ret) *ret = be_value_u32(be_test_special_value);
    return 1;
}

/* ------------------------------------------------------------------ */
/* callback tokens (strong; overrides the generated weak stub)        */
/* ------------------------------------------------------------------ */

be_callback_token be_callbacks_token_for(void *fn_ptr, uint32_t proto_id)
{
    be_test_cb_fn = 0u;
    memcpy(&be_test_cb_fn, &fn_ptr, sizeof(fn_ptr) < sizeof(be_test_cb_fn)
                                     ? sizeof(fn_ptr) : sizeof(be_test_cb_fn));
    be_test_cb_proto = proto_id;
    return be_test_cb_token;
}

/* ------------------------------------------------------------------ */
/* trace                                                              */
/* ------------------------------------------------------------------ */

void be_trace_call(be_trace_layer layer, uint32_t fn_id, const char *fn_name,
                   const be_value *args, uint32_t argc, const be_value *ret,
                   int32_t status, uint64_t request_id)
{
    (void)layer; (void)fn_id; (void)fn_name; (void)args; (void)argc;
    (void)ret; (void)status; (void)request_id;
    be_test_trace_calls++;
}

/* ------------------------------------------------------------------ */
/* reader / writer (subset used by be_generated_callback_invoke)      */
/* ------------------------------------------------------------------ */

static int be_test_rd(be_reader *r, void *dst, size_t n)
{
    if (r->err) return r->err;
    if (r->off + n > r->len) { r->err = BE_ERR_DECODE; return r->err; }
    memcpy(dst, r->buf + r->off, n);
    r->off += n;
    return 0;
}

int be_reader_value_ex(be_reader *r, be_value *v, be_arena *arena)
{
    uint8_t kind = 0u, flags = 0u;
    uint16_t reserved = 0u;
    uint32_t count = 0u, len = 0u;
    if (!r || !v) return BE_ERR_BAD_VALUE;
    if (be_test_rd(r, &kind, 1u) || be_test_rd(r, &flags, 1u) ||
        be_test_rd(r, &reserved, 2u) || be_test_rd(r, &count, 4u) ||
        be_test_rd(r, &len, 4u)) {
        return r->err;
    }
    (void)reserved;
    *v = be_value_void();
    v->kind = kind;
    v->flags = (uint8_t)(flags & (uint8_t)~BE_VAL_F_OWNED);
    v->count = count;
    v->len = len;
    switch (kind) {
    case BE_VAL_VOID: break;
    case BE_VAL_I32: return be_test_rd(r, &v->v.i32, 4u);
    case BE_VAL_U32: return be_test_rd(r, &v->v.u32, 4u);
    case BE_VAL_I64: return be_test_rd(r, &v->v.i64, 8u);
    case BE_VAL_U64: return be_test_rd(r, &v->v.u64, 8u);
    case BE_VAL_PTR: return be_test_rd(r, &v->v.u64, 8u);
    case BE_VAL_BOOL: return be_test_rd(r, &v->v.b, 1u);
    case BE_VAL_F32: return be_test_rd(r, &v->v.f32, 4u);
    case BE_VAL_F64: return be_test_rd(r, &v->v.f64, 8u);
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR: {
        const char *src;
        if (r->off + len > r->len) { r->err = BE_ERR_DECODE; return r->err; }
        src = (const char *)(r->buf + r->off);
        v->v.str = arena ? be_arena_strndup(arena, src, len) : src;
        if (!v->v.str && len != 0u) { r->err = BE_ERR_DECODE; return r->err; }
        if (!v->v.str) v->v.str = "";
        r->off += len;
        return 0;
    }
    default:
        r->err = BE_ERR_UNSUPPORTED;
        return r->err;
    }
    return r->err ? r->err : 0;
}

static int be_test_wr(be_writer *w, const void *src, size_t n)
{
    if (w->err) return w->err;
    if (w->len + n > w->cap) { w->err = BE_ERR_ENCODE; return w->err; }
    if (n) memcpy(w->buf + w->len, src, n);
    w->len += n;
    return 0;
}

int be_writer_value(be_writer *w, const be_value *v)
{
    uint8_t hdr[12];
    uint32_t count, len;
    if (!w || !v) return BE_ERR_BAD_VALUE;
    count = v->count;
    len = v->len;
    hdr[0] = v->kind;
    hdr[1] = v->flags;
    hdr[2] = 0u; hdr[3] = 0u;
    memcpy(hdr + 4, &count, 4u);
    memcpy(hdr + 8, &len, 4u);
    if (be_test_wr(w, hdr, sizeof(hdr))) return w->err;
    switch (v->kind) {
    case BE_VAL_VOID: return 0;
    case BE_VAL_I32: return be_test_wr(w, &v->v.i32, 4u);
    case BE_VAL_U32: return be_test_wr(w, &v->v.u32, 4u);
    case BE_VAL_I64: return be_test_wr(w, &v->v.i64, 8u);
    case BE_VAL_U64: return be_test_wr(w, &v->v.u64, 8u);
    case BE_VAL_PTR: return be_test_wr(w, &v->v.u64, 8u);
    case BE_VAL_BOOL: return be_test_wr(w, &v->v.b, 1u);
    case BE_VAL_F32: return be_test_wr(w, &v->v.f32, 4u);
    case BE_VAL_F64: return be_test_wr(w, &v->v.f64, 8u);
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
        if (len) return be_test_wr(w, v->v.str, len);
        return 0;
    default:
        w->err = BE_ERR_UNSUPPORTED;
        return w->err;
    }
}
