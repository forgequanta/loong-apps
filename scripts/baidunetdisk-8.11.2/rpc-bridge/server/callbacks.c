/*
 * server/callbacks.c -- T04: server-side callback closure registry and the
 * CALLBACK / CALLBACK_RESULT exchange.
 *
 * A callback argument arrives as a u64 token.  be_callbacks_token_to_fn()
 * turns it into a native function pointer (server/ffi_closure.c builds a
 * libffi closure with the exact prototype) and caches token -> pointer.
 * The real library may call that pointer from any thread; the closure body
 * converts the C arguments to be_value[] and calls be_callbacks_send().
 *
 * Wire layout (frozen, common/protocol.h):
 *   CALLBACK         u64 token + u32 proto_id + u32 argc + argc values
 *                     header.fn_id = token low 32 bits
 *                     header.flags = BE_FLAG_CALLBACK_RESULT_WANTED for the
 *                     single string-returning proto
 *   CALLBACK_RESULT  u64 token + i32 status + one result value
 *
 * All socket writes go through T02's be_server_conn_send() (it owns the write
 * mutex and the server-wire trace).  For a string result we wait through
 * be_server_wait_callback_result(); when the caller is the server loop thread
 * that helper pumps nested REQUESTs, so a JS callback may call back into the
 * library without dead-locking.  From a non-loop thread the loop thread keeps
 * reading and wakes us through a condition variable.
 *
 * Owner: T04.
 */

#define _GNU_SOURCE 1

#include "server/callbacks.h"

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "common/values.h"

/* T02 hooks (server/rpc_server.c); declared here because the frozen headers
 * expose them only as an informal hook surface.  The 6-argument form is the
 * landed T02 API; it owns the frame write mutex and emits server-wire trace. */
extern int be_server_conn_active(void);
extern int be_server_conn_fd(void);
extern int be_server_conn_send(uint16_t type, uint32_t flags,
                               uint64_t request_id, uint32_t fn_id,
                               const void *payload, uint32_t len);
extern int be_server_wait_callback_result(uint64_t token, uint32_t timeout_ms,
                                          be_value *out);

/* server/ffi_closure.c */
extern void be_ffi_closure_release(void *fn);

/* ------------------------------------------------------------------ */
/* closure registry                                                    */
/* ------------------------------------------------------------------ */

typedef struct be_cb_entry {
    struct be_cb_entry *next;
    uint64_t token;
    uint32_t proto_id;
    void *fn;
} be_cb_entry;

static pthread_mutex_t g_cb_mu = PTHREAD_MUTEX_INITIALIZER;
static be_cb_entry *g_cb_entries;
static size_t g_cb_count;

int be_callbacks_token_to_fn(uint64_t token, uint32_t proto_id, void **out_fn) {
    be_cb_entry *e;
    void *fn = NULL;
    int rc = 0;

    if (out_fn) *out_fn = NULL;
    if (!out_fn || token == 0u) return BE_ERR_CALLBACK;

    pthread_mutex_lock(&g_cb_mu);
    for (e = g_cb_entries; e; e = e->next) {
        if (e->token == token) {
            if (e->proto_id != proto_id) {
                rc = BE_ERR_CALLBACK;
            } else {
                fn = e->fn;
            }
            break;
        }
    }
    pthread_mutex_unlock(&g_cb_mu);
    if (rc != 0) return rc;
    if (fn) {
        *out_fn = fn;
        return 0;
    }

    /* Build outside the registry lock: ffi_prep_cif/dlopen can be slow and
     * another token should not wait for it.  A concurrent race that creates
     * two closures for one token is resolved below by keeping the first and
     * releasing the loser. */
    rc = be_generated_make_closure(token, proto_id, NULL, &fn);
    if (rc != 0 || !fn) return rc != 0 ? rc : BE_ERR_CALLBACK;

    pthread_mutex_lock(&g_cb_mu);
    for (e = g_cb_entries; e; e = e->next) {
        if (e->token == token) break;
    }
    if (e) {
        /* Another thread won the race.  Copy what we need before unlocking;
         * the winner may be released concurrently right after. */
        void *winner = e->fn;
        uint32_t winner_proto = e->proto_id;
        pthread_mutex_unlock(&g_cb_mu);
        be_ffi_closure_release(fn);
        if (winner_proto != proto_id) return BE_ERR_CALLBACK;
        *out_fn = winner;
        return 0;
    }
    e = (be_cb_entry *)malloc(sizeof(*e));
    if (!e) {
        pthread_mutex_unlock(&g_cb_mu);
        be_ffi_closure_release(fn);
        return BE_ERR_INTERNAL;
    }
    e->token = token;
    e->proto_id = proto_id;
    e->fn = fn;
    e->next = g_cb_entries;
    g_cb_entries = e;
    g_cb_count++;
    pthread_mutex_unlock(&g_cb_mu);

    *out_fn = fn;
    return 0;
}

int be_callbacks_release(uint64_t token) {
    be_cb_entry **pp;
    be_cb_entry *found = NULL;
    void *fn = NULL;

    if (token == 0u) return BE_ERR_NOT_FOUND;
    pthread_mutex_lock(&g_cb_mu);
    pp = &g_cb_entries;
    while (*pp) {
        if ((*pp)->token == token) {
            found = *pp;
            *pp = found->next;
            g_cb_count--;
            fn = found->fn;
            break;
        }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&g_cb_mu);

    if (!found) return BE_ERR_NOT_FOUND;
    free(found);
    be_ffi_closure_release(fn);
    return 0;
}

size_t be_callbacks_count(void) {
    size_t n;
    pthread_mutex_lock(&g_cb_mu);
    n = g_cb_count;
    pthread_mutex_unlock(&g_cb_mu);
    return n;
}

void be_callbacks_reset(void) {
    be_cb_entry *e;
    pthread_mutex_lock(&g_cb_mu);
    e = g_cb_entries;
    g_cb_entries = NULL;
    g_cb_count = 0;
    pthread_mutex_unlock(&g_cb_mu);
    while (e) {
        be_cb_entry *next = e->next;
        be_ffi_closure_release(e->fn);
        free(e);
        e = next;
    }
}

/* ------------------------------------------------------------------ */
/* outgoing CALLBACK                                                   */
/* ------------------------------------------------------------------ */

static pthread_mutex_t g_send_mu = PTHREAD_MUTEX_INITIALIZER;
static uint64_t g_cb_request_id;

static uint64_t next_cb_request_id(void) {
    uint64_t id;
    pthread_mutex_lock(&g_send_mu);
    id = ++g_cb_request_id;
    if (id == 0u) id = ++g_cb_request_id;
    pthread_mutex_unlock(&g_send_mu);
    return id;
}

/* Borrowed value -> encoded size, enough to size the CALLBACK buffer. */
static size_t cb_value_size(const be_value *v) {
    size_t n = 12u;
    if (!v) return n;
    switch (v->kind) {
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
    case BE_VAL_BYTES:
        n += v->len;
        break;
    case BE_VAL_STRING_ARRAY:
        n += (size_t)v->count * 4u;
        if (v->v.str_array.items) {
            uint32_t i;
            for (i = 0; i < v->count; i++) {
                const char *s = v->v.str_array.items[i];
                n += s ? strlen(s) : 0u;
            }
        }
        break;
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
    default:
        break;
    }
    return n;
}

/* Thread-local NUL-terminated copy handed to the callback closure.  It is
 * valid until the next string-returning callback on the same thread, which is
 * exactly the frozen ownership rule in INTERFACES.md section 7. */
static _Thread_local char *tls_result;
static _Thread_local size_t tls_result_cap;

static int tls_copy_string(const be_value *src, be_value *out) {
    size_t need;
    char *p;
    if (!src || (src->kind != BE_VAL_STRING && src->kind != BE_VAL_FREE_STR) ||
        !src->v.str) {
        *out = be_value_void();
        return 0;
    }
    need = (size_t)src->len + 1u;
    if (need > tls_result_cap) {
        p = (char *)realloc(tls_result, need);
        if (!p) {
            *out = be_value_void();
            return BE_ERR_INTERNAL;
        }
        tls_result = p;
        tls_result_cap = need;
    }
    if (src->len) memcpy(tls_result, src->v.str, src->len);
    tls_result[src->len] = '\0';
    *out = be_value_str(tls_result, src->len);
    return 0;
}

int be_callbacks_send_timeout(uint64_t token, uint32_t proto_id,
                              const be_value *args, uint32_t argc,
                              int want_result, be_value *result,
                              uint32_t timeout_ms) {
    size_t cap = 16u;
    uint8_t *buf;
    be_writer w;
    uint32_t i;
    uint32_t flags = want_result ? BE_FLAG_CALLBACK_RESULT_WANTED : 0u;
    int rc;

    if (result) *result = be_value_void();
    if (token == 0u) return BE_ERR_CALLBACK;
    if (argc && !args) return BE_ERR_BAD_VALUE;
    if (argc > 4096u) return BE_ERR_TOO_MANY_ARGS;
    if (!be_server_conn_active()) return BE_ERR_NOT_CONNECTED;

    for (i = 0; i < argc; i++) cap += cb_value_size(&args[i]);
    if (cap > BE_MAX_MESSAGE) return BE_ERR_MSG_TOO_LARGE;

    buf = (uint8_t *)malloc(cap);
    if (!buf) return BE_ERR_INTERNAL;
    be_writer_init(&w, buf, cap);
    be_writer_u64(&w, token);
    be_writer_u32(&w, proto_id);
    be_writer_u32(&w, argc);
    for (i = 0; i < argc; i++) be_writer_value(&w, &args[i]);
    if (!be_writer_ok(&w)) {
        free(buf);
        return BE_ERR_ENCODE;
    }

    rc = be_server_conn_send(BE_MSG_CALLBACK, flags, next_cb_request_id(),
                             (uint32_t)(token & 0xffffffffu), buf,
                             (uint32_t)w.len);
    free(buf);
    if (rc != 0) return rc;
    if (!want_result) return 0;

    if (timeout_ms == 0u) timeout_ms = BE_DEFAULT_TIMEOUT_MS;
    {
        be_value owned = be_value_void();
        be_value scratch = be_value_void();
        be_value *dst = result ? result : &scratch;
        rc = be_server_wait_callback_result(token, timeout_ms, &owned);
        if (rc == 0) {
            rc = tls_copy_string(&owned, dst);
            be_value_release(&owned);
        } else {
            *dst = be_value_void();
        }
        return rc;
    }
}

int be_callbacks_send(uint64_t token, uint32_t proto_id, const be_value *args,
                      uint32_t argc, int want_result, be_value *result) {
    return be_callbacks_send_timeout(token, proto_id, args, argc, want_result,
                                     result, 0u);
}

/* ------------------------------------------------------------------ */
/* global_init logging trampolines                                     */
/* ------------------------------------------------------------------ */

/* The proto ids are the frozen api.json values for the two global_init
 * callbacks.  The proxy has no live token for these pseudo-tokens, so its
 * handle_message() treats them as fire-and-forget (CALLBACK with a token it
 * does not know is ignored, never an ERROR).  stderr is the fallback. */
#define BE_PROTO_INTERNAL_LOG 0xEC0D20B9u
#define BE_PROTO_COMMON_EVENT 0x142D788Bu

void be_server_on_log(uint32_t level, const char *message) {
    be_value args[2];
    int rc;
    if (!be_server_conn_active()) {
        fprintf(stderr, "[lib-log %u] %s\n", (unsigned)level,
                message ? message : "");
        return;
    }
    args[0] = be_value_u32(level);
    args[1] = be_value_str(message, message ? (uint32_t)strlen(message) : 0u);
    rc = be_callbacks_send(BE_SERVER_TOKEN_LOG, BE_PROTO_INTERNAL_LOG, args, 2u,
                           0, NULL);
    if (rc != 0) {
        fprintf(stderr, "[lib-log %u] %s\n", (unsigned)level,
                message ? message : "");
    }
}

void be_server_on_event(int32_t type, const char *message, int32_t code) {
    be_value args[3];
    int rc;
    if (!be_server_conn_active()) {
        fprintf(stderr, "[lib-event %d/%d] %s\n", (int)type, (int)code,
                message ? message : "");
        return;
    }
    args[0] = be_value_i32(type);
    args[1] = be_value_str(message, message ? (uint32_t)strlen(message) : 0u);
    args[2] = be_value_i32(code);
    rc = be_callbacks_send(BE_SERVER_TOKEN_EVENT, BE_PROTO_COMMON_EVENT, args,
                           3u, 0, NULL);
    if (rc != 0) {
        fprintf(stderr, "[lib-event %d/%d] %s\n", (int)type, (int)code,
                message ? message : "");
    }
}
