/*
 * proxy/adapters.c -- special-type adapters on the loong64 proxy side.
 *
 * Owner: T06.  Interface: proxy/adapters.h (frozen, T00).
 *
 * The generated wrappers hand us decoded be_values coming from
 * be_client_call().  Everything here is about translating those values into
 * the C shapes koffi/JS expects without leaking and without ever freeing
 * memory the other side owns:
 *
 *   FreeStr return      -> malloc'd copy owned by the app; every copy is
 *                          registered so browser_engine_free() can free it
 *                          locally (be_adapter_take_free_str /
 *                          be_adapter_free_str_owned).
 *   plain string return -> per-thread cache; decoded storage released, the
 *                          returned pointer is never meant to be freed by
 *                          the caller (be_adapter_string).
 *   browser_engine_free -> proxy-side special handler: tracked copies are
 *                          freed here, everything else is ignored, and the
 *                          call never reaches the x86_64 server.
 *   string[] argument   -> count-aware, stops at a NULL element.
 *   void* argument      -> always NULL unless the test switch is enabled.
 *   inout scalars       -> decoded response value into the caller's C
 *                          variable, with the exact C type (bool = 1 byte).
 *
 * The thread-local string cache uses a pthread key with a destructor so a
 * thread that exits does not leak its buffer (the T01 reader thread and
 * Electron worker threads come and go).  When pthread_key_create() fails
 * (practically never) a plain _Thread_local pointer is used as a fallback.
 */

#include "proxy/adapters.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "proxy/special.h"

#if defined(__unix__) || defined(__APPLE__)
#include <pthread.h>
#define BE_ADAPTER_HAVE_PTHREAD 1
#else
#define BE_ADAPTER_HAVE_PTHREAD 0
#endif

/* ------------------------------------------------------------------ */
/* debug switch: void* forwarding                                      */
/* ------------------------------------------------------------------ */

static atomic_int g_allow_void_ptr = 0;

void be_adapter_set_allow_void_ptr(int allow) {
    atomic_store_explicit(&g_allow_void_ptr, allow ? 1 : 0,
                          memory_order_relaxed);
}

int be_adapter_allow_void_ptr(void) {
    return atomic_load_explicit(&g_allow_void_ptr, memory_order_relaxed) ? 1 : 0;
}

/* ------------------------------------------------------------------ */
/* FreeStr ownership registry                                          */
/* ------------------------------------------------------------------ */

/*
 * Every pointer handed to koffi by be_adapter_take_free_str() is recorded
 * here.  The real app frees those pointers through
 * browser_engine_free(const char*) -- a library function that, before this
 * registry existed, was forwarded to the x86_64 server and called free() on
 * an arena copy (glibc: "free(): invalid pointer").  browser_engine_free is
 * now a proxy-side special handler: it frees tracked pointers locally and
 * never reaches the wire.
 *
 * Entries carry the allocation size and a monotonically increasing
 * generation.  A bare address is not a stable identity: after free(),
 * malloc may hand the same address to a later FreeStr.  Every registration
 * therefore gets a fresh generation and is never merged with an older entry;
 * lookups always reason about the newest registration.  (A stale pointer
 * value retained by the caller that aliases a newer allocation cannot be
 * distinguished through a plain `void *`; see docs/rpc-bridge/notes/T06.md.)
 *
 * The table is a chained hash map: O(1) insert/lookup/remove, protected by
 * one mutex.  The string copy itself is allocated by the caller before the
 * pointer is registered; if registration fails (OOM) the copy is freed and
 * NULL is returned, so an untracked buffer can never escape to koffi.
 */

typedef struct be_owned_str {
    struct be_owned_str *next;
    void *ptr;
    size_t size;
    uint64_t gen;
} be_owned_str;

#if BE_ADAPTER_HAVE_PTHREAD
static pthread_mutex_t g_owned_mu = PTHREAD_MUTEX_INITIALIZER;
#define BE_OWNED_LOCK() pthread_mutex_lock(&g_owned_mu)
#define BE_OWNED_UNLOCK() pthread_mutex_unlock(&g_owned_mu)
#else
#define BE_OWNED_LOCK() ((void)0)
#define BE_OWNED_UNLOCK() ((void)0)
#endif

#define BE_OWNED_INITIAL_BUCKETS 64u

static be_owned_str **g_owned_buckets;
static size_t g_owned_nbuckets;
static size_t g_owned_count;
static uint64_t g_owned_gen;

static size_t be_owned_hash(const void *p) {
    uintptr_t x = (uintptr_t)p;
    x ^= x >> 33;
    x *= (uintptr_t)0xff51afd7ed558ccdull;
    x ^= x >> 33;
    x *= (uintptr_t)0xc4ceb9fe1a85ec53ull;
    x ^= x >> 33;
    return (size_t)x;
}

/* Caller holds the lock.  Rehash when the chain load factor reaches 2. */
static void be_owned_grow_locked(void) {
    size_t new_n = g_owned_nbuckets ? g_owned_nbuckets * 2u : BE_OWNED_INITIAL_BUCKETS;
    be_owned_str **nb;
    size_t i;

    nb = (be_owned_str **)calloc(new_n, sizeof(*nb));
    if (!nb) return; /* keep the existing (possibly longer) chains */
    for (i = 0; i < g_owned_nbuckets; i++) {
        be_owned_str *e = g_owned_buckets[i];
        while (e) {
            be_owned_str *next = e->next;
            size_t h = be_owned_hash(e->ptr) & (new_n - 1u);
            e->next = nb[h];
            nb[h] = e;
            e = next;
        }
    }
    free(g_owned_buckets);
    g_owned_buckets = nb;
    g_owned_nbuckets = new_n;
}

/* Returns 0 on success, -1 on OOM (pointer is not tracked). */
static int be_owned_track(void *p, size_t size) {
    size_t h;
    be_owned_str *e;

    if (!p) return 0;
    BE_OWNED_LOCK();
    if (g_owned_nbuckets == 0u ||
        g_owned_count >= g_owned_nbuckets * 2u) {
        be_owned_grow_locked();
    }
    if (g_owned_nbuckets == 0u) {
        BE_OWNED_UNLOCK();
        return -1;
    }
    h = be_owned_hash(p) & (g_owned_nbuckets - 1u);
    for (e = g_owned_buckets[h]; e; e = e->next) {
        if (e->ptr == p) {
            /* The same live address cannot be registered twice; refresh the
             * generation so callers looking at the entry see the newest one. */
            e->size = size;
            e->gen = ++g_owned_gen;
            BE_OWNED_UNLOCK();
            return 0;
        }
    }
    e = (be_owned_str *)malloc(sizeof(*e));
    if (!e) {
        BE_OWNED_UNLOCK();
        return -1;
    }
    e->ptr = p;
    e->size = size;
    e->gen = ++g_owned_gen;
    e->next = g_owned_buckets[h];
    g_owned_buckets[h] = e;
    g_owned_count++;
    BE_OWNED_UNLOCK();
    return 0;
}

/* Pre-allocate the registry buckets at load time so the first
 * browser_engine_free()/FreeStr call does not change the process's live
 * allocation set (tests assert zero growth across 10k cycles). */
static void be_owned_preallocate(void) BE_CONSTRUCTOR;
static void be_owned_preallocate(void) {
    BE_OWNED_LOCK();
    if (g_owned_nbuckets == 0u) be_owned_grow_locked();
    BE_OWNED_UNLOCK();
}

/* Internal helper (declared in this file; not part of the frozen header):
 * 1 if p was a FreeStr copy handed to koffi by this module and has now been
 * freed here; 0 for NULL, an untracked pointer, or an already-freed one. */
int be_adapter_free_str_owned(void *p) {
    size_t h;
    be_owned_str *e;
    be_owned_str *prev = NULL;

    if (!p) return 0;
    BE_OWNED_LOCK();
    if (g_owned_nbuckets == 0u) {
        BE_OWNED_UNLOCK();
        return 0;
    }
    h = be_owned_hash(p) & (g_owned_nbuckets - 1u);
    for (e = g_owned_buckets[h]; e; prev = e, e = e->next) {
        if (e->ptr != p) continue;
        if (prev) prev->next = e->next;
        else g_owned_buckets[h] = e->next;
        g_owned_count--;
        free(e);
        BE_OWNED_UNLOCK();
        free(p); /* only ever a copy this module malloc'd */
        return 1;
    }
    BE_OWNED_UNLOCK();
    return 0;
}

/* ------------------------------------------------------------------ */
/* browser_engine_free: proxy-side special handler                     */
/* ------------------------------------------------------------------ */

static atomic_int g_untracked_free_logged = 0;

static int be_adapter_debug_enabled(void) {
    static atomic_int cached = -1;
    int v = atomic_load_explicit(&cached, memory_order_relaxed);
    if (v < 0) {
        const char *env = getenv("BE_DEBUG");
        v = (env && *env && strcmp(env, "0") != 0) ? 1 : 0;
        atomic_store_explicit(&cached, v, memory_order_relaxed);
    }
    return v;
}

/*
 * The generated proxy wrapper calls be_special_try_call() first; returning 0
 * here means "handled", so be_client_call() is never invoked and this
 * function never crosses the wire.
 *
 *  - tracked pointer (a FreeStr copy from this module): free locally, ret 0.
 *  - NULL: ret 0.
 *  - anything else (e.g. browser_engine_get_version()'s TLS cache, a stack
 *    buffer, or a double free): leave it alone, ret 0, log once at BE_DEBUG.
 */
static int be_proxy_free_handler(be_value *args, uint32_t argc, be_value *ret,
                                 void *user) {
    (void)user;
    if (ret) *ret = be_value_u32(0u);
    if (argc != 1u || args == NULL) return 0; /* claim it, never forward */

    if (args[0].v.str != NULL &&
        !be_adapter_free_str_owned((void *)args[0].v.str)) {
        if (be_adapter_debug_enabled() &&
            !atomic_exchange_explicit(&g_untracked_free_logged, 1,
                                      memory_order_relaxed)) {
            fprintf(stderr,
                    "[be-proxy] browser_engine_free: untracked pointer %p "
                    "ignored (not a FreeStr copy)\n",
                    (const void *)args[0].v.str);
        }
    }
    return 0;
}

BE_REGISTER_SPECIAL("browser_engine_free", be_proxy_free_handler);

/* ------------------------------------------------------------------ */
/* FreeStr                                                             */
/* ------------------------------------------------------------------ */

/*
 * The decoded value owns malloc'd storage (BE_VAL_F_OWNED) whose length is
 * ret->len and which T01 already NUL-terminated.  The returned char* must be
 * a *separate* allocation: if we returned ret->v.str directly,
 * be_value_release() (and the app) would both free it.  We copy, then reset
 * ret through be_value_release() so the original storage is freed here
 * exactly once.
 *
 * The copy is registered in the ownership table before it is returned.  The
 * real app releases FreeStr results with browser_engine_free(), which is
 * intercepted in this file and calls be_adapter_free_str_owned(); the
 * pointer must never be sent to the x86_64 server.
 */
char *be_adapter_take_free_str(be_value *ret) {
    char *out = NULL;
    const char *src;
    uint32_t len;

    if (!ret) return NULL;

    if ((ret->kind == BE_VAL_FREE_STR || ret->kind == BE_VAL_STRING) &&
        ret->v.str != NULL) {
        src = ret->v.str;
        len = ret->len;
        out = (char *)malloc((size_t)len + 1u);
        if (out) {
            if (len) memcpy(out, src, (size_t)len);
            out[len] = '\0';
            /* From here on the pointer belongs to the JS/app side; it must be
             * remembered so browser_engine_free() can be served locally.  If
             * the registry cannot record it, fail the allocation instead of
             * handing out a pointer nobody can safely free. */
            if (be_owned_track(out, (size_t)len + 1u) != 0) {
                free(out);
                out = NULL;
            }
        }
    }
    /* Frees the decoded storage (if owned) and resets ret to BE_VAL_VOID.
     * On malloc failure this is what keeps the error path leak-free. */
    be_value_release(ret);
    return out;
}

/* ------------------------------------------------------------------ */
/* plain string: thread-local cache                                    */
/* ------------------------------------------------------------------ */

typedef struct be_tls_str {
    size_t cap;      /* bytes available in data[] (including the NUL) */
    char data[];     /* NUL-terminated copy handed back to the caller  */
} be_tls_str;

#if BE_ADAPTER_HAVE_PTHREAD
static pthread_key_t g_tls_key;
static pthread_once_t g_tls_once = PTHREAD_ONCE_INIT;
static int g_tls_key_ok = 0;

static void be_tls_str_destroy(void *p) {
    free(p);
}

static void be_tls_str_make_key(void) {
    if (pthread_key_create(&g_tls_key, be_tls_str_destroy) == 0) {
        g_tls_key_ok = 1;
    }
}
#endif

static _Thread_local char *g_tls_fallback;

static char *be_tls_reserve(size_t need) {
#if BE_ADAPTER_HAVE_PTHREAD
    be_tls_str *s;

    if (pthread_once(&g_tls_once, be_tls_str_make_key) == 0 && g_tls_key_ok) {
        s = (be_tls_str *)pthread_getspecific(g_tls_key);
        if (s == NULL || s->cap < need) {
            be_tls_str *n = (be_tls_str *)realloc(
                s, offsetof(be_tls_str, data) + need);
            if (!n) return NULL;
            n->cap = need;
            if (pthread_setspecific(g_tls_key, n) != 0) {
                /* Extremely unlikely; keep the buffer (leaked at thread
                 * exit at worst) rather than returning a dangling pointer. */
                s = n;
                s->cap = need;
            } else {
                s = n;
            }
        }
        return s->data;
    }
#endif
    /* Fallback: plain thread-local pointer, never freed at thread exit. */
    {
        char *n = (char *)realloc(g_tls_fallback, need);
        if (!n) return NULL;
        g_tls_fallback = n;
        return n;
    }
}

/*
 * Returns a NUL-terminated copy valid until the next call on this thread.
 * A null string / non-string value yields "".  The decoded value is always
 * released (the pointer we return is our own buffer, never the decoded one,
 * so the caller must not free it).
 */
const char *be_adapter_string(be_value *ret) {
    const char *src = NULL;
    uint32_t len = 0u;
    char *buf;

    if (ret && (ret->kind == BE_VAL_STRING || ret->kind == BE_VAL_FREE_STR) &&
        ret->v.str != NULL) {
        src = ret->v.str;
        len = ret->len;
    }
    buf = be_tls_reserve((size_t)len + 1u);
    if (!buf) {
        be_value_release(ret);
        return "";
    }
    if (len && src) memcpy(buf, src, (size_t)len);
    buf[len] = '\0';
    be_value_release(ret);
    return buf;
}

/* ------------------------------------------------------------------ */
/* bytes                                                               */
/* ------------------------------------------------------------------ */

const void *be_adapter_bytes(const be_value *ret, uint32_t *out_len) {
    if (out_len) *out_len = 0u;
    if (!ret || ret->kind != BE_VAL_BYTES || ret->v.bytes == NULL) return NULL;
    if (out_len) *out_len = ret->len;
    return ret->v.bytes; /* borrowed: caller still owns ret */
}

/* ------------------------------------------------------------------ */
/* string arrays                                                       */
/* ------------------------------------------------------------------ */

/* Refuse absurd counts before touching items[].  koffi's pointer("str")
 * arrays come with the JS-supplied count; a truncated/NULL-terminated array
 * is also handled by stopping at the first NULL. */
#define BE_ADAPTER_STR_ARRAY_MAX 65536u

be_value be_adapter_string_array(const char *const *items, uint32_t count) {
    uint32_t n;

    if (items == NULL || count == 0u) {
        /* items may be NULL only when count == 0.  Encoding a phantom count
         * would make the server read past the caller's array. */
        return be_value_string_array(items, 0u);
    }
    if (count > BE_ADAPTER_STR_ARRAY_MAX) {
        return be_value_string_array(items, 0u);
    }
    /* Treat a NULL element as the terminator so a defensive C array cannot
     * cause an over-read; the wire still carries an explicit count. */
    n = 0u;
    while (n < count && items[n] != NULL) n++;
    return be_value_string_array(items, n);
}

/* ------------------------------------------------------------------ */
/* void *                                                              */
/* ------------------------------------------------------------------ */

void *be_adapter_void_ptr(const be_value *v) {
    if (!be_adapter_allow_void_ptr() || v == NULL) return NULL;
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
/* inout response -> caller's C scalar                                 */
/* ------------------------------------------------------------------ */

int be_adapter_inout_i32(const be_value *v, int32_t *out) {
    if (!v || !out || v->kind != BE_VAL_I32) return BE_ERR_BAD_VALUE;
    *out = v->v.i32;
    return 0;
}

int be_adapter_inout_u32(const be_value *v, uint32_t *out) {
    if (!v || !out || v->kind != BE_VAL_U32) return BE_ERR_BAD_VALUE;
    *out = v->v.u32;
    return 0;
}

int be_adapter_inout_i64(const be_value *v, int64_t *out) {
    if (!v || !out || v->kind != BE_VAL_I64) return BE_ERR_BAD_VALUE;
    *out = v->v.i64;
    return 0;
}

/*
 * bool is C _Bool: exactly one byte.  Never widen through uint64_t; the
 * caller's bool* must only see a 0/1 store, and never a 4/8-byte write into
 * an adjacent variable.
 */
int be_adapter_inout_bool(const be_value *v, bool *out) {
    if (!v || !out || v->kind != BE_VAL_BOOL) return BE_ERR_BAD_VALUE;
    *out = (v->v.b != 0u) ? true : false;
    return 0;
}

int be_adapter_inout_f64(const be_value *v, double *out) {
    if (!v || !out || v->kind != BE_VAL_F64) return BE_ERR_BAD_VALUE;
    *out = v->v.f64; /* IEEE-754 payload preserved bit for bit */
    return 0;
}

/* ------------------------------------------------------------------ */
/* validation / release                                                */
/* ------------------------------------------------------------------ */

static int be_adapter_value_valid(const be_value *v) {
    if (!v) return 0;
    if (v->reserved != 0u) return 0;
    switch (v->kind) {
    case BE_VAL_VOID:
    case BE_VAL_I32:
    case BE_VAL_U32:
    case BE_VAL_I64:
    case BE_VAL_U64:
    case BE_VAL_F32:
    case BE_VAL_F64:
    case BE_VAL_PTR:
        return 1;
    case BE_VAL_BOOL:
        return v->v.b <= 1u;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR:
        return v->v.str != NULL || v->len == 0u;
    case BE_VAL_BYTES:
        return v->v.bytes != NULL || v->len == 0u;
    case BE_VAL_STRING_ARRAY:
        if (v->v.str_array.items == NULL) return v->count == 0u;
        return v->count <= BE_ADAPTER_STR_ARRAY_MAX;
    default:
        return 0;
    }
}

int be_adapter_validate_args(const be_value *args, uint32_t argc) {
    uint32_t i;
    if (argc == 0u) return 0;
    if (!args) return BE_ERR_BAD_VALUE;
    for (i = 0; i < argc; i++) {
        if (!be_adapter_value_valid(&args[i])) return BE_ERR_BAD_VALUE;
    }
    return 0;
}

void be_adapter_release(be_value *v) {
    be_value_release(v);
}
