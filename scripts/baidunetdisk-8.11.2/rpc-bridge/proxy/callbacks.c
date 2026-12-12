/*
 * proxy/callbacks.c -- T04: proxy callback token registry and dispatch.
 *
 * The JS side hands koffi function pointers to the generated wrappers; a
 * wrapper calls be_callbacks_token_for(fn, proto_id) and puts the resulting
 * u64 token in the REQUEST.  The server turns the token back into a native
 * x86_64 closure and, when the library fires it, sends CALLBACK
 * {u64 token, u32 proto_id, u32 argc, values...}.
 *
 * The proxy reader thread calls be_callbacks_handle_message().  This file
 * looks the token up and invokes be_generated_callback_invoke() (T03) with the
 * original koffi function pointer.  For the single string-returning proto it
 * writes exactly one result value into the supplied writer; the reader frames
 * CALLBACK_RESULT (T01 contract).
 *
 * Threading modes
 * ---------------
 *   INLINE (default)  invoke on the reader thread.  Proven with the real
 *                     loong64 koffi runtime (tests/unit/callbacks/test_koffi.py).
 *   MAIN              queue the invocation; be_callbacks_pump_main() executes
 *                     it on the JS main thread.  String-returning callbacks
 *                     wait for the pump, pumping nested wire frames on the
 *                     reader thread meanwhile so reentrancy cannot dead-lock.
 *
 * Reentrancy
 * ----------
 *   ALLOW (default)   T01's be_client_call() detects the reader thread and
 *                     runs its nested pump, so a JS callback may synchronously
 *                     call browser_engine_* again.
 *   ERROR             T01 returns BE_ERR_REENTRANT without blocking.
 *   QUEUE             T01 also returns BE_ERR_REENTRANT (there is no safe way
 *                     to queue a nested synchronous call without blocking the
 *                     caller; documented in notes/T01.md section 6 gap 3).
 *
 * Owner: T04.
 */

#define _GNU_SOURCE 1

#include "proxy/callbacks.h"

#include <dlfcn.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/runtime.h"

/* T01 internal hooks (proxy/reader.c, proxy/runtime.c). */
int be_proxy_rt_pump(be_client *c, uint64_t request_id, uint32_t timeout_ms);
int be_proxy_rt_on_reader_thread(be_client *c);

/* ------------------------------------------------------------------ */
/* token registry                                                      */
/* ------------------------------------------------------------------ */

/* ------------------------------------------------------------------ */
/* opt-in diagnostics (BE_DEBUG=1 or BE_CALLBACK_DEBUG=1)              */
/* ------------------------------------------------------------------ */

static pthread_mutex_t g_dbg_mu = PTHREAD_MUTEX_INITIALIZER;
static _Atomic int g_dbg_state = -1; /* -1 unknown, 0 off, 1 on */
static _Atomic unsigned long long g_null_cb_count;
static _Atomic unsigned long long g_unknown_cb_count;

static int cb_debug_enabled(void) {
    int s = atomic_load(&g_dbg_state);
    if (s < 0) {
        const char *a = getenv("BE_DEBUG");
        const char *b = getenv("BE_CALLBACK_DEBUG");
        s = ((a && *a && strcmp(a, "0")) || (b && *b && strcmp(b, "0"))) ? 1 : 0;
        atomic_store(&g_dbg_state, s);
    }
    return s;
}

static void cb_dbg(const char *fmt, ...) {
    va_list ap;
    if (!cb_debug_enabled()) return;
    pthread_mutex_lock(&g_dbg_mu);
    va_start(ap, fmt);
    fputs("be-proxy: [T04 cb] ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    fflush(stderr);
    va_end(ap);
    pthread_mutex_unlock(&g_dbg_mu);
}

/* Unknown-token CALLBACKs may repeat (fire-and-forget log pseudo-tokens do).
 * Remember each token so the "unknown token" line is emitted once per token;
 * the list is capped so a hostile/buggy peer cannot grow it without bound. */
typedef struct be_cb_unknown {
    struct be_cb_unknown *next;
    uint64_t token;
} be_cb_unknown;

static pthread_mutex_t g_unknown_mu = PTHREAD_MUTEX_INITIALIZER;
static be_cb_unknown *g_unknown_tokens;
static size_t g_unknown_token_count;

#define BE_UNKNOWN_TOKEN_MAX 512u

static int cb_unknown_first(uint64_t token) {
    be_cb_unknown *e;
    pthread_mutex_lock(&g_unknown_mu);
    for (e = g_unknown_tokens; e; e = e->next) {
        if (e->token == token) {
            pthread_mutex_unlock(&g_unknown_mu);
            return 0;
        }
    }
    if (g_unknown_token_count < BE_UNKNOWN_TOKEN_MAX) {
        e = (be_cb_unknown *)malloc(sizeof(*e));
        if (e) {
            e->token = token;
            e->next = g_unknown_tokens;
            g_unknown_tokens = e;
            g_unknown_token_count++;
        }
    }
    pthread_mutex_unlock(&g_unknown_mu);
    return 1;
}

typedef struct be_cb_token {
    struct be_cb_token *next;
    be_callback_token token;
    void *fn_ptr;
    uint32_t proto_id;
} be_cb_token;

static pthread_mutex_t g_token_mu = PTHREAD_MUTEX_INITIALIZER;
static be_cb_token *g_tokens;
static size_t g_token_count;

/* Monotonic: a token is never reused, even after reset.  Generation 0 is
 * reserved (BE_CALLBACK_TOKEN_INVALID). */
static uint64_t g_token_next = 1u;

int be_callbacks_register(void *fn_ptr, uint32_t proto_id,
                          be_callback_token *out_token) {
    be_cb_token *e;
    be_callback_token token;
    int rc = 0;

    if (out_token) *out_token = BE_CALLBACK_TOKEN_INVALID;
    if (!fn_ptr) {
        unsigned long long n = atomic_fetch_add(&g_null_cb_count, 1) + 1;
        /* Rate-limited: the first three and then every 100th NULL, each line
         * names the proto that the generated wrapper tried to register. */
        if (n <= 3u || (n % 100u) == 0u) {
            cb_dbg("NULL callback pointer proto=%u (0x%08X) total_null=%llu "
                   "-> token=0 err=%d",
                   (unsigned)proto_id, (unsigned)proto_id, n, BE_ERR_CALLBACK);
        }
        return BE_ERR_CALLBACK;
    }

    pthread_mutex_lock(&g_token_mu);
    for (e = g_tokens; e; e = e->next) {
        if (e->fn_ptr == fn_ptr && e->proto_id == proto_id) {
            token = e->token;
            pthread_mutex_unlock(&g_token_mu);
            if (out_token) *out_token = token;
            cb_dbg("fn_ptr=%p proto=%u (0x%08X) -> token=%llu ok=%d (reuse)",
                   fn_ptr, (unsigned)proto_id, (unsigned)proto_id,
                   (unsigned long long)token, rc);
            return 0;
        }
    }
    e = (be_cb_token *)calloc(1, sizeof(*e));
    if (!e) {
        pthread_mutex_unlock(&g_token_mu);
        cb_dbg("fn_ptr=%p proto=%u (0x%08X) -> token=0 err=%d", fn_ptr,
               (unsigned)proto_id, (unsigned)proto_id, BE_ERR_INTERNAL);
        return BE_ERR_INTERNAL;
    }
    token = g_token_next++;
    if (token == BE_CALLBACK_TOKEN_INVALID) token = g_token_next++;
    e->token = token;
    e->fn_ptr = fn_ptr;
    e->proto_id = proto_id;
    e->next = g_tokens;
    g_tokens = e;
    g_token_count++;
    pthread_mutex_unlock(&g_token_mu);

    if (out_token) *out_token = token;
    cb_dbg("fn_ptr=%p proto=%u (0x%08X) -> token=%llu ok=%d", fn_ptr,
           (unsigned)proto_id, (unsigned)proto_id,
           (unsigned long long)token, rc);
    return 0;
}

int be_callbacks_unregister(be_callback_token token) {
    be_cb_token **pp;
    be_cb_token *found = NULL;

    if (token == BE_CALLBACK_TOKEN_INVALID) return BE_ERR_NOT_FOUND;
    pthread_mutex_lock(&g_token_mu);
    pp = &g_tokens;
    while (*pp) {
        if ((*pp)->token == token) {
            found = *pp;
            *pp = found->next;
            g_token_count--;
            break;
        }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&g_token_mu);
    if (!found) return BE_ERR_NOT_FOUND;
    free(found);
    return 0;
}

int be_callbacks_lookup(be_callback_token token, void **out_fn,
                        uint32_t *out_proto_id) {
    be_cb_token *e;
    int rc = BE_ERR_NOT_FOUND;
    if (out_fn) *out_fn = NULL;
    if (out_proto_id) *out_proto_id = 0u;
    if (token == BE_CALLBACK_TOKEN_INVALID) return rc;
    pthread_mutex_lock(&g_token_mu);
    for (e = g_tokens; e; e = e->next) {
        if (e->token == token) {
            if (out_fn) *out_fn = e->fn_ptr;
            if (out_proto_id) *out_proto_id = e->proto_id;
            rc = 0;
            break;
        }
    }
    pthread_mutex_unlock(&g_token_mu);
    return rc;
}

size_t be_callbacks_count(void) {
    size_t n;
    pthread_mutex_lock(&g_token_mu);
    n = g_token_count;
    pthread_mutex_unlock(&g_token_mu);
    return n;
}

void be_callbacks_reset(void) {
    be_cb_token *e;
    be_cb_unknown *u;
    pthread_mutex_lock(&g_token_mu);
    e = g_tokens;
    g_tokens = NULL;
    g_token_count = 0;
    pthread_mutex_unlock(&g_token_mu);
    while (e) {
        be_cb_token *next = e->next;
        free(e);
        e = next;
    }
    pthread_mutex_lock(&g_unknown_mu);
    u = g_unknown_tokens;
    g_unknown_tokens = NULL;
    g_unknown_token_count = 0;
    pthread_mutex_unlock(&g_unknown_mu);
    while (u) {
        be_cb_unknown *next = u->next;
        free(u);
        u = next;
    }
    /* g_token_next intentionally not reset: tokens are never reused. */
}

be_callback_token be_callbacks_token_for(void *fn_ptr, uint32_t proto_id) {
    be_callback_token token = BE_CALLBACK_TOKEN_INVALID;
    if (be_callbacks_register(fn_ptr, proto_id, &token) != 0)
        return BE_CALLBACK_TOKEN_INVALID;
    return token;
}

/* ------------------------------------------------------------------ */
/* threading / reentrancy knobs                                        */
/* ------------------------------------------------------------------ */

static _Atomic int g_thread_mode = BE_CB_THREAD_INLINE;
static _Atomic int g_reentrancy = BE_REENTRANCY_ALLOW;
static _Atomic int g_mode_explicit;

/* ------------------------------------------------------------------ */
/* libuv main-loop pump (Node/Electron)                                */
/* ------------------------------------------------------------------ */
/*
 * The proxy .so is not a Node addon and cannot include <uv.h> (the build only
 * has the frozen headers), but both node and the Electron binary export the
 * libuv C symbols.  When they are present we let libuv drive the MAIN pump:
 * uv_async_init() is called from a constructor (the JS thread that dlopen()ed
 * us), uv_async_send() is safe from the reader thread, and the uv callback
 * runs on the JS/Node loop thread, where koffi callbacks belong.
 *
 * uv_async_t is opaque to us; libuv only needs a caller-owned block at least
 * as large as its private struct.  A zeroed, max-aligned 1024-byte block is
 * comfortably larger than uv_async_t on every supported 64-bit target.
 */
typedef void (*be_uv_async_cb)(void *handle);

static union {
    max_align_t align;
    unsigned char bytes[1024];
} g_uv_async_storage;
static int g_uv_ready;
static int g_uv_tried;
static int (*g_uv_async_send)(void *handle);

static void be_uv_pump_thunk(void *handle) {
    (void)handle;
    (void)be_callbacks_pump_main();
}

static int be_uv_init(void) {
    typedef void *(*uv_default_loop_fn)(void);
    typedef int (*uv_async_init_fn)(void *, void *, void (*)(void *));
    uv_default_loop_fn default_loop;
    uv_async_init_fn async_init;
    void *loop;

    if (g_uv_ready) return 1;
    if (g_uv_tried) return 0;
    g_uv_tried = 1;

    default_loop = (uv_default_loop_fn)dlsym(RTLD_DEFAULT, "uv_default_loop");
    async_init = (uv_async_init_fn)dlsym(RTLD_DEFAULT, "uv_async_init");
    g_uv_async_send = (int (*)(void *))dlsym(RTLD_DEFAULT, "uv_async_send");
    if (!default_loop || !async_init || !g_uv_async_send) return 0;
    loop = default_loop();
    if (!loop) return 0;
    memset(&g_uv_async_storage, 0, sizeof(g_uv_async_storage));
    if (async_init(loop, (void *)&g_uv_async_storage, be_uv_pump_thunk) != 0)
        return 0;
    g_uv_ready = 1;
    return 1;
}

/*
 * BE_CB_THREAD_MODE=inline|main may be set by tests or the host.  Without it,
 * we promote to MAIN when libuv is available (i.e. inside node/Electron) and
 * stay INLINE in a pure C harness, where nothing would ever drive the pump.
 */
__attribute__((constructor)) static void be_cb_startup(void) {
    const char *m = getenv("BE_CB_THREAD_MODE");
    if (m && !strcmp(m, "inline")) {
        atomic_store(&g_mode_explicit, 1);
        atomic_store(&g_thread_mode, BE_CB_THREAD_INLINE);
        return;
    }
    if (m && !strcmp(m, "main")) {
        atomic_store(&g_mode_explicit, 1);
        atomic_store(&g_thread_mode, BE_CB_THREAD_MAIN);
        (void)be_uv_init();
        return;
    }
    if (be_uv_init()) atomic_store(&g_thread_mode, BE_CB_THREAD_MAIN);
}

void be_callbacks_set_thread_mode(be_callback_thread_mode mode) {
    atomic_store(&g_mode_explicit, 1);
    atomic_store(&g_thread_mode, (int)mode);
    if (mode == BE_CB_THREAD_MAIN) (void)be_uv_init();
}

be_callback_thread_mode be_callbacks_thread_mode(void) {
    return (be_callback_thread_mode)atomic_load(&g_thread_mode);
}

void be_callbacks_set_reentrancy_policy(be_reentrancy_policy policy) {
    atomic_store(&g_reentrancy, (int)policy);
}

be_reentrancy_policy be_callbacks_reentrancy_policy(void) {
    return (be_reentrancy_policy)atomic_load(&g_reentrancy);
}

static _Thread_local int g_tls_reader_thread;

/* koffi dispatches a callback to the Node/Electron JS thread and blocks the
 * proxy reader thread until the JS function returns.  A JS callback that
 * synchronously calls browser_engine_* therefore runs on a thread that is not
 * the reader thread, but the reader is provably parked inside koffi and is not
 * reading the socket.  Treat that window as "reader-equivalent" so T01's
 * reentrant nested pump is used instead of a condvar wait that could never be
 * woken.  This counter is only raised around the INLINE invocation below. */
static _Atomic int g_callback_in_flight;

void be_callbacks_mark_reader_thread(int on) {
    g_tls_reader_thread = on ? 1 : 0;
}

int be_callbacks_on_reader_thread(void) {
    if (g_tls_reader_thread) return 1;
    return atomic_load(&g_callback_in_flight) != 0;
}

/* ------------------------------------------------------------------ */
/* MAIN-thread queue                                                   */
/* ------------------------------------------------------------------ */

typedef struct be_cb_job {
    struct be_cb_job *next;
    be_callback_token token;
    uint32_t proto_id;
    void *fn;
    uint32_t argc;
    uint8_t *values; /* copy of the value area (payload + 16) */
    size_t values_len;
    uint8_t *reply_buf; /* only for the string-returning proto */
    size_t reply_cap;
    be_writer reply;
    int rc;
    int done;
    int detached; /* caller no longer waits; pump frees the job */
} be_cb_job;

static pthread_mutex_t g_queue_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_queue_cv = PTHREAD_COND_INITIALIZER;
static be_cb_job *g_queue_head;
static be_cb_job *g_queue_tail;
static be_callback_pump_fn g_main_pump;
static void *g_main_pump_user;
static _Thread_local int g_in_pump;

static void enqueue_job(be_cb_job *job) {
    job->next = NULL;
    pthread_mutex_lock(&g_queue_mu);
    if (g_queue_tail) g_queue_tail->next = job;
    else g_queue_head = job;
    g_queue_tail = job;
    pthread_cond_broadcast(&g_queue_cv);
    pthread_mutex_unlock(&g_queue_mu);
    if (g_uv_ready && g_uv_async_send) {
        (void)g_uv_async_send((void *)&g_uv_async_storage);
    }
}

static void run_job(be_cb_job *job) {
    be_reader r;
    be_writer *w = NULL;
    int rc;
    be_reader_init(&r, job->values, job->values_len);
    if (job->reply_buf) w = &job->reply;
    rc = be_generated_callback_invoke(job->proto_id, job->fn, &r, w, NULL);
    job->rc = rc;
}

int be_callbacks_pump_main(void) {
    int drained = 0;

    /* Recursion guard: a pump hook that calls back into pump_main must not
     * re-enter the same queue pop loop. */
    if (g_in_pump) return 0;
    g_in_pump = 1;

    for (;;) {
        be_cb_job *job;
        int detached;
        pthread_mutex_lock(&g_queue_mu);
        job = g_queue_head;
        if (!job) {
            pthread_mutex_unlock(&g_queue_mu);
            break;
        }
        g_queue_head = job->next;
        if (!g_queue_head) g_queue_tail = NULL;
        pthread_mutex_unlock(&g_queue_mu);

        run_job(job);
        drained++;

        pthread_mutex_lock(&g_queue_mu);
        job->done = 1;
        detached = job->detached;
        pthread_cond_broadcast(&g_queue_cv);
        pthread_mutex_unlock(&g_queue_mu);

        if (detached) {
            free(job->values);
            free(job->reply_buf);
            free(job);
        }
    }

    /* Optional T05/Electron hook: run it after the internal queue is empty.
     * It must not call be_callbacks_pump_main() again (guarded above). */
    if (g_main_pump) {
        int rc = g_main_pump(g_main_pump_user);
        if (rc > 0) drained += rc;
    }

    g_in_pump = 0;
    return drained;
}

int be_callbacks_set_main_pump(be_callback_pump_fn pump, void *user) {
    pthread_mutex_lock(&g_queue_mu);
    g_main_pump = pump;
    g_main_pump_user = user;
    pthread_mutex_unlock(&g_queue_mu);
    return 0;
}

/* Wait for a queued string callback to run.  The reader thread must keep
 * servicing the socket while it waits: the JS main thread may synchronously
 * call browser_engine_* inside the callback, and that nested RESPONSE arrives
 * on this same socket.  T01's pump does exactly one reader's job at a time. */
static int wait_job(be_cb_job *job) {
    struct timespec start, now, wake;
    be_client *client = be_client_default();

    clock_gettime(CLOCK_MONOTONIC, &start);
    for (;;) {
        int done;
        pthread_mutex_lock(&g_queue_mu);
        done = job->done;
        if (!done) {
            clock_gettime(CLOCK_MONOTONIC, &wake);
            wake.tv_nsec += 5 * 1000 * 1000L;
            if (wake.tv_nsec >= 1000000000L) {
                wake.tv_sec += 1;
                wake.tv_nsec -= 1000000000L;
            }
            (void)pthread_cond_timedwait(&g_queue_cv, &g_queue_mu, &wake);
        }
        pthread_mutex_unlock(&g_queue_mu);
        if (done) return 0;

        if (client && be_callbacks_on_reader_thread()) {
            /* Service nested frames for a short slice, then re-check. */
            (void)be_proxy_rt_pump(client, 0u, 20u);
        }
        clock_gettime(CLOCK_MONOTONIC, &now);
        if ((now.tv_sec - start.tv_sec) >= (time_t)(BE_DEFAULT_TIMEOUT_MS / 1000u)) {
            return BE_ERR_TIMEOUT;
        }
    }
}

/* ------------------------------------------------------------------ */
/* dispatch                                                            */
/* ------------------------------------------------------------------ */

#define BE_PROTO_PLAYER_BUF 0x6075E4E2u

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

int be_callbacks_handle_message(const be_msg_header *h, const uint8_t *payload,
                                size_t len, be_writer *reply) {
    be_callback_token token;
    uint32_t proto_id;
    uint32_t argc;
    void *fn = NULL;
    uint32_t stored_proto = 0u;
    const uint8_t *values;
    size_t values_len;
    be_reader r;

    (void)h;
    if (!payload || len < 16u) return BE_ERR_DECODE;

    token = rd_le64(payload);
    proto_id = rd_le32(payload + 8);
    argc = rd_le32(payload + 12);
    values = payload + 16u;
    values_len = len - 16u;

    if (be_callbacks_lookup(token, &fn, &stored_proto) != 0 || !fn) {
        /* Not ours (a fire-and-forget log/event pseudo-token or a callback the
         * JS side already dropped).  Never answer with a negative status: the
         * reader would send a transport-fatal ERROR for a harmless frame.
         * The line is emitted once per token so repeated log callbacks do not
         * flood BE_LOG. */
        if (cb_unknown_first(token)) {
            unsigned long long total =
                atomic_fetch_add(&g_unknown_cb_count, 1) + 1;
            fprintf(stderr,
                    "be-proxy: CALLBACK for unknown token %llu (proto 0x%08X, "
                    "argc=%u) ignored (once per token; total distinct=%llu)\n",
                    (unsigned long long)token, (unsigned)proto_id,
                    (unsigned)argc, total);
        }
        return BE_CALLBACK_NO_REPLY;
    }
    if (stored_proto != proto_id) {
        fprintf(stderr,
                "be-proxy: CALLBACK proto 0x%08X does not match token %llu "
                "(registered 0x%08X)\n",
                (unsigned)proto_id, (unsigned long long)token,
                (unsigned)stored_proto);
        return BE_ERR_CALLBACK;
    }

    if (be_callbacks_thread_mode() == BE_CB_THREAD_MAIN) {
        be_cb_job *job = (be_cb_job *)calloc(1, sizeof(*job));
        if (!job) return BE_ERR_INTERNAL;
        job->token = token;
        job->proto_id = proto_id;
        job->fn = fn;
        job->argc = argc;
        job->values_len = values_len;
        if (values_len) {
            job->values = (uint8_t *)malloc(values_len);
            if (!job->values) {
                free(job);
                return BE_ERR_INTERNAL;
            }
            memcpy(job->values, values, values_len);
        }
        if (proto_id == BE_PROTO_PLAYER_BUF && reply && reply->buf) {
            job->reply_cap = reply->cap;
            job->reply_buf = (uint8_t *)malloc(job->reply_cap ? job->reply_cap : 1u);
            if (!job->reply_buf) {
                free(job->values);
                free(job);
                return BE_ERR_INTERNAL;
            }
            be_writer_init(&job->reply, job->reply_buf, job->reply_cap);
            enqueue_job(job);
            {
                int rc = wait_job(job);
                if (rc != 0 || !job->done) {
                    /* The pump never ran (or timed out).  Hand ownership to the
                     * queue: a late pump executes it and frees the job.  Freeing
                     * here could race with a pump that already popped it. */
                    pthread_mutex_lock(&g_queue_mu);
                    job->detached = 1;
                    pthread_mutex_unlock(&g_queue_mu);
                    return BE_CALLBACK_NO_REPLY;
                }
                if (job->rc < 0) {
                    rc = job->rc;
                } else if (job->rc == 1 && reply) {
                    if (!be_writer_ok(reply) ||
                        reply->len + job->reply.len > reply->cap) {
                        rc = BE_ERR_ENCODE;
                    } else {
                        memcpy(reply->buf + reply->len, job->reply.buf,
                               job->reply.len);
                        reply->len += job->reply.len;
                        rc = BE_CALLBACK_REPLY;
                    }
                } else {
                    rc = BE_CALLBACK_NO_REPLY;
                }
                free(job->values);
                free(job->reply_buf);
                free(job);
                return rc;
            }
        }
        /* Fire-and-forget callback: let the pump run it later. */
        job->detached = 1;
        enqueue_job(job);
        return BE_CALLBACK_NO_REPLY;
    }

    /* INLINE: run on the reader thread, lowest latency (default).  While koffi
     * may park the reader and run the JS function on another thread, mark the
     * window reader-equivalent for nested calls (see above). */
    be_reader_init(&r, values, values_len);
    atomic_fetch_add(&g_callback_in_flight, 1);
    {
        int rc = be_generated_callback_invoke(proto_id, fn, &r, reply, NULL);
        atomic_fetch_sub(&g_callback_in_flight, 1);
        return rc;
    }
}
