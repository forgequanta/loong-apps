/*
 * tests/unit/adapters/fake_proxy_runtime.c -- minimal proxy runtime for T06.
 *
 * Owner: T06.  Lets the real generated/proxy_exports.c link without T01/T02/
 * T04/T05 and lets the adapter test decide what be_client_call() returns.
 *
 * Ownership mirrors T01: a decoded string return is malloc'd, NUL-terminated
 * and marked BE_VAL_F_OWNED.  Inout arguments are overwritten in place with
 * a deterministic mutation so the wrapper's be_adapter_inout_*() call can be
 * observed from the caller's C variable.
 */

#include "adapter_test.h"

#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "generated/fn_ids.h"
#include "proxy/callbacks.h"
#include "proxy/runtime.h"
#include "proxy/special.h"

struct be_client {
    int unused;
};

static struct be_client g_fake_client;

int be_fake_mode = BE_FAKE_FREE_STR;
_Thread_local unsigned be_fake_calls = 0;
static atomic_uint g_free_fn_calls;

static _Thread_local uint32_t g_last_fn;
static _Thread_local uint32_t g_last_argc;
static _Thread_local be_value g_last_args[16];

static char *dup_bytes(const char *src, uint32_t len) {
    char *p = (char *)malloc((size_t)len + 1u);
    if (!p) return NULL;
    if (len && src) memcpy(p, src, (size_t)len);
    p[len] = '\0';
    return p;
}

be_client *be_client_default(void) {
    return &g_fake_client;
}

uint64_t be_client_last_request_id(const be_client *c) {
    (void)c;
    return 1u;
}

static void mutate_inout(be_value *v) {
    if (!v) return;
    switch (v->kind) {
    case BE_VAL_I32:
        v->v.i32 = (int32_t)(v->v.i32 + 7);
        break;
    case BE_VAL_U32:
        v->v.u32 = v->v.u32 + 9u;
        break;
    case BE_VAL_I64:
        v->v.i64 = v->v.i64 - 11;
        break;
    case BE_VAL_U64:
        v->v.u64 = v->v.u64 ^ 0xA5A5A5A5A5A5A5A5ull;
        break;
    case BE_VAL_BOOL:
        v->v.b = (uint8_t)(v->v.b ? 0u : 1u);
        break;
    case BE_VAL_F64: {
        uint64_t bits;
        memcpy(&bits, &v->v.f64, 8);
        bits ^= 0x0101010101010101ull;
        memcpy(&v->v.f64, &bits, 8);
        break;
    }
    case BE_VAL_F32: {
        uint32_t bits;
        memcpy(&bits, &v->v.f32, 4);
        bits ^= 0x01010101u;
        memcpy(&v->v.f32, &bits, 4);
        break;
    }
    default:
        break;
    }
}

int be_client_call(be_client *c, uint32_t fn_id, be_value *args, uint32_t argc,
                   be_value *ret) {
    uint32_t i;

    (void)c;
    be_fake_calls++;
    if (fn_id == BE_FN_BROWSER_ENGINE_FREE) {
        atomic_fetch_add_explicit(&g_free_fn_calls, 1u, memory_order_relaxed);
    }
    g_last_fn = fn_id;
    g_last_argc = argc < 16u ? argc : 16u;
    for (i = 0; i < g_last_argc; i++) {
        g_last_args[i] = args[i];
    }

    /* The server mutates inout arguments; the wrapper copies them back with
     * be_adapter_inout_*(). */
    for (i = 0; i < argc; i++) {
        if (args[i].flags & BE_VAL_F_INOUT) mutate_inout(&args[i]);
    }

    if (!ret) return 0;

    /* browser_engine_get_version() is the single plain-string return: keep it
     * stable regardless of the mode the test selected. */
    if (fn_id == BE_FN_BROWSER_ENGINE_GET_VERSION) {
        static const char text[] = "plain-string:8.11.2";
        uint32_t n = (uint32_t)(sizeof(text) - 1u);
        char *p = dup_bytes(text, n);
        *ret = be_value_str(p, p ? n : 0u);
        if (p) ret->flags |= BE_VAL_F_OWNED;
        return 0;
    }

    switch (be_fake_mode) {
    case BE_FAKE_FREE_STR: {
        char text[32];
        uint32_t n = (uint32_t)snprintf(text, sizeof(text), "fs:%08x", fn_id);
        char *p = dup_bytes(text, n);
        *ret = be_value_free_str(p, p ? n : 0u);
        if (p) ret->flags |= BE_VAL_F_OWNED;
        break;
    }
    case BE_FAKE_STRING: {
        static const char text[] = "plain-string:8.11.2";
        uint32_t n = (uint32_t)(sizeof(text) - 1u);
        char *p = dup_bytes(text, n);
        *ret = be_value_str(p, p ? n : 0u);
        if (p) ret->flags |= BE_VAL_F_OWNED;
        break;
    }
    case BE_FAKE_U32:
        *ret = be_value_u32(0xC0DE0000u | (fn_id & 0xFFFFu));
        break;
    case BE_FAKE_I32:
        *ret = be_value_i32((int32_t)(0x12340000u | (fn_id & 0xFFFFu)));
        break;
    case BE_FAKE_U64: {
        uint64_t bits = 0x3FF0000000000001ull;
        double d;
        memcpy(&d, &bits, 8);
        *ret = be_value_f64(d);
        break;
    }
    case BE_FAKE_VOID:
    default:
        *ret = be_value_void();
        break;
    }
    return 0;
}

uint32_t be_fake_last_fn(void) { return g_last_fn; }
uint32_t be_fake_last_argc(void) { return g_last_argc; }
const be_value *be_fake_last_args(void) { return g_last_args; }

unsigned be_fake_free_fn_calls(void) {
    return atomic_load_explicit(&g_free_fn_calls, memory_order_relaxed);
}

/* Strong definitions replacing the generated weak fallbacks. */
be_callback_token be_callbacks_token_for(void *fn_ptr, uint32_t proto_id) {
    (void)fn_ptr;
    return (be_callback_token)(0x9000000000000000ull | proto_id);
}
