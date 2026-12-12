/*
 * proxy/runtime.c -- loong64 proxy runtime: client state, framing I/O,
 * pending table, trace (JSONL), the special-function registry and the
 * wave-1 weak fallbacks for symbols owned by T03/T04/T05.
 *
 * Owner: T01.  Frozen headers: proxy/runtime.h, proxy/special.h,
 * proxy/callbacks.h, common/protocol.h, common/values.h.
 *
 * Split of the T01 sources
 * ------------------------
 *   runtime.c     this file: struct be_client, connect/close, frame send,
 *                 pending table + wait, dispatch, trace, special registry,
 *                 weak symbols.
 *   rpc_client.c  be_client_call*(): value encode/decode, handshake, ping,
 *                 callback release.
 *   reader.c      the reader thread loop and the reentrant "nested pump".
 *   values.c      value wire codec + arena (common/values.h).
 *
 * Cross-translation-unit functions in this file use the be_proxy_rt_ prefix;
 * they are T01 internals, not part of the frozen interface.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <math.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/un.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/adapters.h"
#include "proxy/callbacks.h"
#include "proxy/runtime.h"
#include "proxy/special.h"

/* ------------------------------------------------------------------ */
/* cross-TU (T01 internal) declarations                                */
/* ------------------------------------------------------------------ */

/* implemented in reader.c */
void *be_proxy_rt_reader_main(void *arg);
int be_proxy_rt_pump(be_client *c, uint64_t request_id, uint32_t timeout_ms);

/* implemented here, used by rpc_client.c / reader.c */
int be_proxy_rt_transact(be_client *c, uint32_t type, uint32_t flags,
                         uint32_t fn_id, const void *payload, uint32_t len,
                         uint32_t timeout_ms, uint8_t **out_payload,
                         uint32_t *out_len, uint32_t *out_header_flags,
                         uint64_t *out_request_id);
int be_proxy_rt_send_frame(be_client *c, uint32_t type, uint32_t flags,
                           uint64_t request_id, uint32_t fn_id,
                           const void *payload, uint32_t len);
int be_proxy_rt_fd(be_client *c);
int be_proxy_rt_reader_should_stop(be_client *c);
void be_proxy_rt_reader_exit(be_client *c, int32_t status);
int be_proxy_rt_dispatch(be_client *c, const be_msg_header *h, uint8_t *payload,
                         uint32_t len);
int be_proxy_rt_pending_done(be_client *c, uint64_t request_id);
int be_proxy_rt_ensure_connected(be_client *c);
int be_proxy_rt_on_reader_thread(be_client *c);

/* ------------------------------------------------------------------ */
/* growable string buffer (trace lines)                                */
/* ------------------------------------------------------------------ */

typedef struct sbuf {
    char *p;
    size_t len;
    size_t cap;
    int err;
} sbuf;

static void sb_init(sbuf *b) {
    b->p = NULL;
    b->len = 0;
    b->cap = 0;
    b->err = 0;
}

static void sb_free(sbuf *b) {
    free(b->p);
    b->p = NULL;
    b->len = b->cap = 0;
}

static int sb_reserve(sbuf *b, size_t extra) {
    if (b->err) return -1;
    if (extra > (size_t)-1 - b->len - 1u) {
        b->err = 1;
        return -1;
    }
    size_t need = b->len + extra + 1u;
    if (need <= b->cap) return 0;
    size_t cap = b->cap ? b->cap : 256u;
    while (cap < need) {
        if (cap > ((size_t)-1) / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    char *np = (char *)realloc(b->p, cap);
    if (!np) {
        b->err = 1;
        return -1;
    }
    b->p = np;
    b->cap = cap;
    return 0;
}

static void sb_put(sbuf *b, const char *s, size_t n) {
    if (sb_reserve(b, n) != 0) return;
    memcpy(b->p + b->len, s, n);
    b->len += n;
    b->p[b->len] = '\0';
}

static void sb_puts(sbuf *b, const char *s) { sb_put(b, s, strlen(s)); }

static void sb_putc(sbuf *b, char c) { sb_put(b, &c, 1); }

__attribute__((format(printf, 2, 3))) static void sb_printf(sbuf *b, const char *fmt,
                                                           ...) {
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n < 0) {
        b->err = 1;
        return;
    }
    if ((size_t)n < sizeof(tmp)) {
        sb_put(b, tmp, (size_t)n);
        return;
    }
    if (sb_reserve(b, (size_t)n) != 0) return;
    va_start(ap, fmt);
    vsnprintf(b->p + b->len, (size_t)n + 1u, fmt, ap);
    va_end(ap);
    b->len += (size_t)n;
}

/* JSON string body (no quotes).  Control characters are escaped, bytes
 * >= 0x20 are passed through so valid UTF-8 stays readable.  Output is
 * truncated after `cap` bytes (deterministic for both sides). */
static void sb_json_body(sbuf *b, const char *s, uint32_t len, uint32_t cap,
                         int *out_truncated) {
    uint32_t i;
    uint32_t n = len;
    if (out_truncated) *out_truncated = 0;
    if (n > cap) {
        n = cap;
        if (out_truncated) *out_truncated = 1;
    }
    for (i = 0; i < n; i++) {
        unsigned char c = (unsigned char)s[i];
        switch (c) {
        case '"':
            sb_puts(b, "\\\"");
            break;
        case '\\':
            sb_puts(b, "\\\\");
            break;
        case '\n':
            sb_puts(b, "\\n");
            break;
        case '\r':
            sb_puts(b, "\\r");
            break;
        case '\t':
            sb_puts(b, "\\t");
            break;
        case '\b':
            sb_puts(b, "\\b");
            break;
        case '\f':
            sb_puts(b, "\\f");
            break;
        default:
            if (c < 0x20u) sb_printf(b, "\\u%04x", (unsigned)c);
            else sb_putc(b, (char)c);
            break;
        }
    }
}

/* ------------------------------------------------------------------ */
/* SHA-256 (bytes values are hashed in traces, never dumped)           */
/* ------------------------------------------------------------------ */

typedef struct sha256_ctx {
    uint32_t h[8];
    uint64_t total;
    uint8_t buf[64];
    size_t used;
} sha256_ctx;

static uint32_t ror32(uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); }

static void sha256_block(sha256_ctx *c, const uint8_t *p) {
    static const uint32_t k[64] = {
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
    uint32_t w[64];
    uint32_t i;
    for (i = 0; i < 16; i++) {
        w[i] = ((uint32_t)p[i * 4] << 24) | ((uint32_t)p[i * 4 + 1] << 16) |
               ((uint32_t)p[i * 4 + 2] << 8) | (uint32_t)p[i * 4 + 3];
    }
    for (i = 16; i < 64; i++) {
        uint32_t s0 = ror32(w[i - 15], 7) ^ ror32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = ror32(w[i - 2], 17) ^ ror32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = c->h[0], b = c->h[1], cc = c->h[2], d = c->h[3];
    uint32_t e = c->h[4], f = c->h[5], g = c->h[6], h = c->h[7];
    for (i = 0; i < 64; i++) {
        uint32_t s1 = ror32(e, 6) ^ ror32(e, 11) ^ ror32(e, 25);
        uint32_t ch = (e & f) ^ (~e & g);
        uint32_t t1 = h + s1 + ch + k[i] + w[i];
        uint32_t s0 = ror32(a, 2) ^ ror32(a, 13) ^ ror32(a, 22);
        uint32_t maj = (a & b) ^ (a & cc) ^ (b & cc);
        uint32_t t2 = s0 + maj;
        h = g;
        g = f;
        f = e;
        e = d + t1;
        d = cc;
        cc = b;
        b = a;
        a = t1 + t2;
    }
    c->h[0] += a;
    c->h[1] += b;
    c->h[2] += cc;
    c->h[3] += d;
    c->h[4] += e;
    c->h[5] += f;
    c->h[6] += g;
    c->h[7] += h;
}

static void sha256_init(sha256_ctx *c) {
    c->h[0] = 0x6a09e667u;
    c->h[1] = 0xbb67ae85u;
    c->h[2] = 0x3c6ef372u;
    c->h[3] = 0xa54ff53au;
    c->h[4] = 0x510e527fu;
    c->h[5] = 0x9b05688cu;
    c->h[6] = 0x1f83d9abu;
    c->h[7] = 0x5be0cd19u;
    c->total = 0;
    c->used = 0;
}

static void sha256_update(sha256_ctx *c, const uint8_t *p, size_t n) {
    c->total += (uint64_t)n;
    while (n > 0) {
        size_t take = 64u - c->used;
        if (take > n) take = n;
        memcpy(c->buf + c->used, p, take);
        c->used += take;
        p += take;
        n -= take;
        if (c->used == 64u) {
            sha256_block(c, c->buf);
            c->used = 0;
        }
    }
}

static void sha256_final(sha256_ctx *c, uint8_t out[32]) {
    uint64_t bits = c->total * 8u;
    uint8_t pad = 0x80u;
    sha256_update(c, &pad, 1);
    uint8_t zero = 0;
    while (c->used != 56u) sha256_update(c, &zero, 1);
    uint8_t lenbuf[8];
    int i;
    for (i = 0; i < 8; i++) lenbuf[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha256_update(c, lenbuf, 8);
    for (i = 0; i < 8; i++) {
        out[i * 4] = (uint8_t)(c->h[i] >> 24);
        out[i * 4 + 1] = (uint8_t)(c->h[i] >> 16);
        out[i * 4 + 2] = (uint8_t)(c->h[i] >> 8);
        out[i * 4 + 3] = (uint8_t)(c->h[i]);
    }
}

/* ------------------------------------------------------------------ */
/* trace                                                               */
/* ------------------------------------------------------------------ */

static pthread_mutex_t g_trace_mu = PTHREAD_MUTEX_INITIALIZER;
static int g_trace_fd = -1;    /* -1 = disabled */
static int g_trace_owned = 0;  /* 1 = we opened it and must close it */
static int g_trace_explicit = 0; /* be_trace_set_path() was called */

const char *be_trace_layer_name(be_trace_layer layer) {
    switch (layer) {
    case BE_TRACE_LAYER_PROXY_WIRE:
        return "proxy-wire";
    case BE_TRACE_LAYER_PROXY_C:
        return "proxy-c";
    case BE_TRACE_LAYER_SERVER_WIRE:
        return "server-wire";
    case BE_TRACE_LAYER_SERVER_C:
        return "server-c";
    default:
        return "unknown";
    }
}

const char *be_msg_type_name(uint16_t type) {
    switch (type) {
    case BE_MSG_REQUEST:
        return "REQUEST";
    case BE_MSG_RESPONSE:
        return "RESPONSE";
    case BE_MSG_CALLBACK:
        return "CALLBACK";
    case BE_MSG_CALLBACK_RESULT:
        return "CALLBACK_RESULT";
    case BE_MSG_ERROR:
        return "ERROR";
    default:
        return "UNKNOWN";
    }
}

const char *be_status_name(int32_t status) {
    switch (status) {
    case BE_OK:
        return "BE_OK";
    case BE_ERR_PROTOCOL:
        return "BE_ERR_PROTOCOL";
    case BE_ERR_BAD_MAGIC:
        return "BE_ERR_BAD_MAGIC";
    case BE_ERR_VERSION:
        return "BE_ERR_VERSION";
    case BE_ERR_MSG_TOO_LARGE:
        return "BE_ERR_MSG_TOO_LARGE";
    case BE_ERR_DECODE:
        return "BE_ERR_DECODE";
    case BE_ERR_ENCODE:
        return "BE_ERR_ENCODE";
    case BE_ERR_IO:
        return "BE_ERR_IO";
    case BE_ERR_TIMEOUT:
        return "BE_ERR_TIMEOUT";
    case BE_ERR_DISCONNECTED:
        return "BE_ERR_DISCONNECTED";
    case BE_ERR_UNKNOWN_FN:
        return "BE_ERR_UNKNOWN_FN";
    case BE_ERR_LIB_SYMBOL:
        return "BE_ERR_LIB_SYMBOL";
    case BE_ERR_UNSUPPORTED:
        return "BE_ERR_UNSUPPORTED";
    case BE_ERR_BUSY:
        return "BE_ERR_BUSY";
    case BE_ERR_CALLBACK:
        return "BE_ERR_CALLBACK";
    case BE_ERR_INTERNAL:
        return "BE_ERR_INTERNAL";
    case BE_ERR_NO_SERVER:
        return "BE_ERR_NO_SERVER";
    case BE_ERR_PEER_CRED:
        return "BE_ERR_PEER_CRED";
    case BE_ERR_CANCELLED:
        return "BE_ERR_CANCELLED";
    case BE_ERR_NOT_CONNECTED:
        return "BE_ERR_NOT_CONNECTED";
    case BE_ERR_TOO_MANY_ARGS:
        return "BE_ERR_TOO_MANY_ARGS";
    case BE_ERR_BAD_VALUE:
        return "BE_ERR_BAD_VALUE";
    case BE_ERR_REENTRANT:
        return "BE_ERR_REENTRANT";
    case BE_ERR_DUPLICATE:
        return "BE_ERR_DUPLICATE";
    case BE_ERR_NOT_FOUND:
        return "BE_ERR_NOT_FOUND";
    default:
        return "BE_ERR_UNKNOWN";
    }
}

static int64_t now_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000000 + (int64_t)(ts.tv_nsec / 1000);
}

static void trace_write_locked(const sbuf *b) {
    if (g_trace_fd < 0 || b->err || b->len == 0) return;
    size_t off = 0;
    while (off < b->len) {
        ssize_t n = write(g_trace_fd, b->p + off, b->len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return;
        }
        if (n == 0) return;
        off += (size_t)n;
    }
}

void be_trace_init(void) {
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_fd < 0 && !g_trace_explicit) {
        const char *path = getenv("BE_TRACE_FILE");
        const char *flag = getenv("BE_TRACE");
        if (path && *path) {
            int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
            if (fd >= 0) {
                g_trace_fd = fd;
                g_trace_owned = 1;
            }
        } else if (flag && *flag && strcmp(flag, "0") != 0) {
            g_trace_fd = 2; /* stderr, not owned */
            g_trace_owned = 0;
        }
    }
    pthread_mutex_unlock(&g_trace_mu);
}

void be_trace_shutdown(void) {
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_fd >= 0 && g_trace_owned) close(g_trace_fd);
    g_trace_fd = -1;
    g_trace_owned = 0;
    pthread_mutex_unlock(&g_trace_mu);
}

int be_trace_enabled(void) {
    int on;
    pthread_mutex_lock(&g_trace_mu);
    on = g_trace_fd >= 0;
    pthread_mutex_unlock(&g_trace_mu);
    return on;
}

int be_trace_set_path(const char *path) {
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_fd >= 0 && g_trace_owned) close(g_trace_fd);
    g_trace_fd = -1;
    g_trace_owned = 0;
    g_trace_explicit = 1;
    if (!path) {
        pthread_mutex_unlock(&g_trace_mu);
        return 0;
    }
    if (!strcmp(path, "-")) {
        g_trace_fd = 2;
        pthread_mutex_unlock(&g_trace_mu);
        return 0;
    }
    int fd = open(path, O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd < 0) {
        pthread_mutex_unlock(&g_trace_mu);
        return BE_ERR_IO;
    }
    g_trace_fd = fd;
    g_trace_owned = 1;
    pthread_mutex_unlock(&g_trace_mu);
    return 0;
}

static const char *value_kind_name(uint8_t kind) {
    switch (kind) {
    case BE_VAL_VOID:
        return "void";
    case BE_VAL_I32:
        return "i32";
    case BE_VAL_U32:
        return "u32";
    case BE_VAL_I64:
        return "i64";
    case BE_VAL_U64:
        return "u64";
    case BE_VAL_BOOL:
        return "bool";
    case BE_VAL_F32:
        return "f32";
    case BE_VAL_F64:
        return "f64";
    case BE_VAL_STRING:
        return "string";
    case BE_VAL_BYTES:
        return "bytes";
    case BE_VAL_PTR:
        return "ptr";
    case BE_VAL_STRING_ARRAY:
        return "string_array";
    case BE_VAL_FREE_STR:
        return "free_str";
    default:
        return "unknown";
    }
}

#define BE_TRACE_STR_CAP 4096u

static void trace_value(sbuf *b, const be_value *v) {
    const char *io = (v->flags & BE_VAL_F_INOUT) ? ",\"inout\":true" : "";
    switch (v->kind) {
    case BE_VAL_VOID:
        sb_puts(b, "{\"kind\":\"void\"}");
        return;
    case BE_VAL_I32:
        sb_printf(b, "{\"kind\":\"i32\",\"v\":%d%s}", (int)v->v.i32, io);
        return;
    case BE_VAL_U32:
        sb_printf(b, "{\"kind\":\"u32\",\"v\":%lu%s}", (unsigned long)v->v.u32, io);
        return;
    case BE_VAL_I64:
        sb_printf(b, "{\"kind\":\"i64\",\"v\":%lld%s}", (long long)v->v.i64, io);
        return;
    case BE_VAL_U64:
        sb_printf(b, "{\"kind\":\"u64\",\"v\":%llu%s}", (unsigned long long)v->v.u64,
                  io);
        return;
    case BE_VAL_BOOL:
        sb_printf(b, "{\"kind\":\"bool\",\"v\":%d%s}", v->v.b ? 1 : 0, io);
        return;
    case BE_VAL_F32: {
        float f = v->v.f32;
        if (!isfinite((double)f)) {
            uint32_t bits;
            memcpy(&bits, &f, sizeof(bits));
            sb_printf(b, "{\"kind\":\"f32\",\"v\":null,\"bits\":\"0x%08lx\"%s}",
                      (unsigned long)bits, io);
        } else {
            sb_printf(b, "{\"kind\":\"f32\",\"v\":%.9g%s}", (double)f, io);
        }
        return;
    }
    case BE_VAL_F64: {
        double d = v->v.f64;
        if (!isfinite(d)) {
            uint64_t bits;
            memcpy(&bits, &d, sizeof(bits));
            sb_printf(b,
                      "{\"kind\":\"f64\",\"v\":null,\"bits\":\"0x%016llx\"%s}",
                      (unsigned long long)bits, io);
        } else {
            sb_printf(b, "{\"kind\":\"f64\",\"v\":%.17g%s}", d, io);
        }
        return;
    }
    case BE_VAL_PTR:
        sb_printf(b, "{\"kind\":\"ptr\",\"v\":\"0x%llx\"%s}",
                  (unsigned long long)(uintptr_t)v->v.ptr, io);
        return;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR: {
        int truncated = 0;
        sb_printf(b, "{\"kind\":\"%s\",\"len\":%lu,\"v\":\"",
                  value_kind_name(v->kind), (unsigned long)v->len);
        if (v->v.str && v->len) sb_json_body(b, v->v.str, v->len, BE_TRACE_STR_CAP,
                                             &truncated);
        sb_putc(b, '"');
        if (truncated) sb_puts(b, ",\"truncated\":true");
        if (io[0]) sb_puts(b, io);
        sb_putc(b, '}');
        return;
    }
    case BE_VAL_BYTES: {
        sha256_ctx ctx;
        uint8_t digest[32];
        char hex[65];
        uint32_t i;
        sha256_init(&ctx);
        if (v->v.bytes && v->len) sha256_update(&ctx, v->v.bytes, v->len);
        sha256_final(&ctx, digest);
        for (i = 0; i < 32; i++) snprintf(hex + i * 2, 3, "%02x", digest[i]);
        sb_printf(b, "{\"kind\":\"bytes\",\"len\":%lu,\"sha256\":\"%s\"%s}",
                  (unsigned long)v->len, hex, io);
        return;
    }
    case BE_VAL_STRING_ARRAY: {
        uint32_t i;
        sb_printf(b, "{\"kind\":\"string_array\",\"count\":%lu,\"items\":[",
                  (unsigned long)v->count);
        for (i = 0; i < v->count; i++) {
            const char *s = v->v.str_array.items ? v->v.str_array.items[i] : NULL;
            int truncated = 0;
            if (i) sb_putc(b, ',');
            sb_putc(b, '"');
            if (s) sb_json_body(b, s, (uint32_t)strlen(s), BE_TRACE_STR_CAP,
                                &truncated);
            sb_putc(b, '"');
            if (truncated) sb_puts(b, ",\"truncated\":true");
        }
        sb_puts(b, "]");
        if (io[0]) sb_puts(b, io);
        sb_putc(b, '}');
        return;
    }
    default:
        sb_printf(b, "{\"kind\":\"unknown\",\"kind_id\":%u}", (unsigned)v->kind);
        return;
    }
}

static void trace_emit(sbuf *b) {
    pthread_mutex_lock(&g_trace_mu);
    if (g_trace_fd < 0) {
        pthread_mutex_unlock(&g_trace_mu);
        return;
    }
    sb_putc(b, '\n');
    trace_write_locked(b);
    pthread_mutex_unlock(&g_trace_mu);
}

void be_trace_wire(be_trace_layer layer, int dir_tx, uint16_t msg_type,
                   uint64_t request_id, uint32_t fn_id, uint64_t token,
                   uint32_t flags, size_t payload_len) {
    sbuf b;
    be_trace_init();
    if (!be_trace_enabled()) return;
    sb_init(&b);
    sb_printf(&b,
              "{\"ts_us\":%lld,\"layer\":\"%s\",\"dir\":\"%s\",\"msg\":\"%s\","
              "\"request_id\":%llu,\"fn_id\":%lu,\"token\":%llu,"
              "\"payload_len\":%lu,\"flags\":%lu}",
              (long long)now_us(), be_trace_layer_name(layer), dir_tx ? "tx" : "rx",
              be_msg_type_name(msg_type), (unsigned long long)request_id,
              (unsigned long)fn_id, (unsigned long long)token,
              (unsigned long)payload_len, (unsigned long)flags);
    trace_emit(&b);
    sb_free(&b);
}

void be_trace_call(be_trace_layer layer, uint32_t fn_id, const char *fn_name,
                   const be_value *args, uint32_t argc, const be_value *ret,
                   int32_t status, uint64_t request_id) {
    sbuf b;
    uint32_t i;
    be_trace_init();
    if (!be_trace_enabled()) return;
    sb_init(&b);
    sb_printf(&b,
              "{\"ts_us\":%lld,\"layer\":\"%s\",\"dir\":\"tx\","
              "\"request_id\":%llu,\"fn_id\":%lu,\"fn\":\"",
              (long long)now_us(), be_trace_layer_name(layer),
              (unsigned long long)request_id, (unsigned long)fn_id);
    if (fn_name) sb_json_body(&b, fn_name, (uint32_t)strlen(fn_name), 256, NULL);
    sb_puts(&b, "\",\"args\":[");
    for (i = 0; i < argc; i++) {
        if (i) sb_putc(&b, ',');
        if (args)
            trace_value(&b, &args[i]);
        else
            sb_puts(&b, "{\"kind\":\"void\"}");
    }
    sb_puts(&b, "],\"ret\":");
    if (ret)
        trace_value(&b, ret);
    else
        sb_puts(&b, "{\"kind\":\"void\"}");
    sb_printf(&b, ",\"status\":%d}", (int)status);
    trace_emit(&b);
    sb_free(&b);
}

void be_trace_callback(be_trace_layer layer, int dir_tx, uint64_t token,
                       const char *proto_name, uint32_t proto_id, int32_t status) {
    sbuf b;
    be_trace_init();
    if (!be_trace_enabled()) return;
    sb_init(&b);
    sb_printf(&b,
              "{\"ts_us\":%lld,\"layer\":\"%s\",\"dir\":\"%s\","
              "\"callback\":true,\"token\":%llu,\"proto\":\"",
              (long long)now_us(), be_trace_layer_name(layer), dir_tx ? "tx" : "rx",
              (unsigned long long)token);
    if (proto_name) sb_json_body(&b, proto_name, (uint32_t)strlen(proto_name), 256, NULL);
    sb_printf(&b, "\",\"proto_id\":%lu,\"status\":%d}", (unsigned long)proto_id,
              (int)status);
    trace_emit(&b);
    sb_free(&b);
}

/* Called automatically at library load so BE_TRACE=1 works with no explicit
 * be_trace_init() from the host application. */
__attribute__((constructor)) static void be_trace_auto_init(void) { be_trace_init(); }

/* ------------------------------------------------------------------ */
/* special-function registry (T06 / G1..G7 register here)              */
/* ------------------------------------------------------------------ */

typedef struct special_entry {
    char *name; /* NULL for id-only registrations */
    uint32_t fn_id;
    be_special_handler handler;
    void *user;
} special_entry;

static pthread_mutex_t g_special_mu = PTHREAD_MUTEX_INITIALIZER;
static special_entry *g_special;
static size_t g_special_n;
static size_t g_special_cap;

static int special_same(const special_entry *e, uint32_t fn_id, const char *name,
                        be_special_handler handler, void *user) {
    if (e->handler != handler || e->user != user) return 0;
    if (e->name && name && strcmp(e->name, name) != 0) return 0;
    if (!e->name && name) return 0;
    if (e->name && !name) return 0;
    if (fn_id != 0 && e->fn_id != 0 && e->fn_id != fn_id) return 0;
    return 1;
}

static int special_register(uint32_t fn_id, const char *fn_name,
                            be_special_handler handler, void *user) {
    size_t i;
    if (!handler) return BE_ERR_BAD_VALUE;
    if (!fn_name && fn_id == 0) return BE_ERR_BAD_VALUE;

    pthread_mutex_lock(&g_special_mu);
    for (i = 0; i < g_special_n; i++) {
        special_entry *e = &g_special[i];
        int name_hit = fn_name && e->name && !strcmp(e->name, fn_name);
        int id_hit = fn_id != 0 && e->fn_id == fn_id;
        if (!name_hit && !id_hit) continue;
        if (special_same(e, fn_id, fn_name, handler, user)) {
            /* identical duplicate: keep one, fill in a missing id/name */
            if (e->fn_id == 0 && fn_id != 0) e->fn_id = fn_id;
            pthread_mutex_unlock(&g_special_mu);
            return 0;
        }
        pthread_mutex_unlock(&g_special_mu);
        return BE_ERR_DUPLICATE;
    }
    if (g_special_n == g_special_cap) {
        size_t cap = g_special_cap ? g_special_cap * 2u : 16u;
        special_entry *np = (special_entry *)realloc(g_special, cap * sizeof(*np));
        if (!np) {
            pthread_mutex_unlock(&g_special_mu);
            return BE_ERR_INTERNAL;
        }
        g_special = np;
        g_special_cap = cap;
    }
    char *copy = fn_name ? strdup(fn_name) : NULL;
    if (fn_name && !copy) {
        pthread_mutex_unlock(&g_special_mu);
        return BE_ERR_INTERNAL;
    }
    g_special[g_special_n].name = copy;
    g_special[g_special_n].fn_id = fn_id;
    g_special[g_special_n].handler = handler;
    g_special[g_special_n].user = user;
    g_special_n++;
    pthread_mutex_unlock(&g_special_mu);
    return 0;
}

int be_register_special(const char *fn_name, be_special_handler handler, void *user) {
    return special_register(0, fn_name, handler, user);
}

int be_register_special_id(uint32_t fn_id, const char *fn_name,
                           be_special_handler handler, void *user) {
    return special_register(fn_id, fn_name, handler, user);
}

int be_unregister_special(const char *fn_name) {
    size_t i;
    if (!fn_name) return BE_ERR_BAD_VALUE;
    pthread_mutex_lock(&g_special_mu);
    for (i = 0; i < g_special_n; i++) {
        if (g_special[i].name && !strcmp(g_special[i].name, fn_name)) {
            free(g_special[i].name);
            if (i + 1 < g_special_n)
                memmove(&g_special[i], &g_special[i + 1],
                        (g_special_n - i - 1) * sizeof(*g_special));
            g_special_n--;
            pthread_mutex_unlock(&g_special_mu);
            return 0;
        }
    }
    pthread_mutex_unlock(&g_special_mu);
    return BE_ERR_NOT_FOUND;
}

int be_special_try_call(uint32_t fn_id, const char *fn_name, be_value *args,
                        uint32_t argc, be_value *ret) {
    be_special_handler handler = NULL;
    void *user = NULL;
    size_t i;
    int rc;

    pthread_mutex_lock(&g_special_mu);
    if (fn_id != 0) {
        for (i = 0; i < g_special_n; i++) {
            if (g_special[i].fn_id == fn_id) {
                handler = g_special[i].handler;
                user = g_special[i].user;
                break;
            }
        }
    }
    if (!handler && fn_name) {
        for (i = 0; i < g_special_n; i++) {
            if (g_special[i].name && !strcmp(g_special[i].name, fn_name)) {
                handler = g_special[i].handler;
                user = g_special[i].user;
                break;
            }
        }
    }
    pthread_mutex_unlock(&g_special_mu);

    if (!handler) return 0;
    rc = handler(args, argc, ret, user);
    if (rc == 0) return 1;
    if (rc < 0) return rc;
    return BE_ERR_INTERNAL;
}

size_t be_special_count(void) {
    size_t n;
    pthread_mutex_lock(&g_special_mu);
    n = g_special_n;
    pthread_mutex_unlock(&g_special_mu);
    return n;
}

/* Trace helper (T01 internal): name of a registered special function, or NULL.
 * The registry is append-only for the process lifetime in production, so the
 * returned strdup'd string stays valid. */
const char *be_proxy_rt_special_name(uint32_t fn_id) {
    size_t i;
    const char *name = NULL;
    if (fn_id == 0) return NULL;
    pthread_mutex_lock(&g_special_mu);
    for (i = 0; i < g_special_n; i++) {
        if (g_special[i].fn_id == fn_id && g_special[i].name) {
            name = g_special[i].name;
            break;
        }
    }
    pthread_mutex_unlock(&g_special_mu);
    return name;
}

/* ------------------------------------------------------------------ */
/* client state                                                        */
/* ------------------------------------------------------------------ */

/* Minimum spacing between lazy reconnect attempts (per client).  Bounds spawn
 * storms when the server keeps dying, while still guaranteeing that a call
 * recovers within this window.  Overridable at compile time for tests. */
#ifndef BE_RECONNECT_MIN_MS
#define BE_RECONNECT_MIN_MS 1000u
#endif

typedef struct be_pending {
    struct be_pending *next;
    uint64_t request_id;
    int done;
    int32_t status; /* 0 = payload available, negative = failed */
    uint32_t header_flags;
    uint8_t *payload;
    uint32_t payload_len;
} be_pending;

struct be_client {
    pthread_mutex_t mu;      /* state + pending table */
    pthread_cond_t cv;       /* RESPONSE arrival (CLOCK_MONOTONIC) */
    pthread_mutex_t wmu;     /* serialises frame writes */
    pthread_mutex_t conn_mu; /* serialises connect/close */

    pid_t owner_pid; /* creator pid; a fork() child must never use this client */

    int fd;
    int connected;
    int stopping;       /* reader should exit / connection is going away */
    int reader_created; /* pthread exists and must be joined */
    int version_mismatch;
    pthread_t reader_thread;

    uint64_t next_request_id;
    uint64_t last_request_id;
    uint32_t timeout_ms;

    char socket_path[BE_SOCKADDR_MAX];
    int path_explicit;  /* path pinned by the caller (arg / BE_PROXY_SOCK) */
    int lifecycle_done; /* be_client_lifecycle_ensure() ran for THIS connection
                         * attempt; cleared on disconnect/failure so the next
                         * connect asks T05 again (one restart per call) */

    /* Lazy reconnect rate limiter (be_client_call after a disconnect).  The
     * old "tried once, never again" latch is gone: this timestamp bounds the
     * attempt rate instead, so a call always recovers within the window. */
    int64_t last_reconnect_us; /* CLOCK_MONOTONIC of the last attempt end */
    int reconnect_inflight;    /* one lazy reconnect at a time */
    uint32_t reconnect_min_ms; /* cooldown after an attempt, default 1000 */

    be_pending *pending;
};

/* Set while be_client_lifecycle_ensure() runs on this thread.  A socket path
 * chosen by T05 during ensure() is auto-discovered, not caller-pinned, so
 * be_client_set_socket_path() must not turn lifecycle management off. */
static __thread int g_in_lifecycle;

/* ------------------------------------------------------------------ */
/* fork() / zygote guard                                               */
/* ------------------------------------------------------------------ */
/*
 * Chromium creates zygote/renderer processes with fork() and no exec().  Such
 * a child inherits the client's socket fd and the parent's be-server stream:
 * writing there would interleave with the parent's protocol and waiting would
 * block until the call timeout; closing the fd would break the parent's
 * connection.  Every mutating entry point therefore fails fast in a child.
 *
 * Two independent signals:
 *   - owner_pid mismatch (works even if the fork happened before T05 ever
 *     registered its atfork handler);
 *   - T05's be_lifecycle_is_fork_child(), when linked.  Weak here so
 *     --runtime-only still links; T05's strong definition overrides it.
 */

int be_lifecycle_is_fork_child(void);
__attribute__((weak)) int be_lifecycle_is_fork_child(void) { return 0; }

int be_proxy_rt_fork_child(const be_client *c) {
    if (c && c->owner_pid != 0 && c->owner_pid != getpid()) return 1;
    return be_lifecycle_is_fork_child() ? 1 : 0;
}

static pthread_mutex_t g_default_mu = PTHREAD_MUTEX_INITIALIZER;
static be_client *g_default;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static void frame_encode(uint8_t out[BE_HEADER_SIZE], uint16_t type, uint32_t flags,
                         uint64_t request_id, uint32_t fn_id, uint32_t payload_len) {
    out[0] = (uint8_t)(BE_PROTOCOL_MAGIC & 0xffu);
    out[1] = (uint8_t)((BE_PROTOCOL_MAGIC >> 8) & 0xffu);
    out[2] = (uint8_t)((BE_PROTOCOL_MAGIC >> 16) & 0xffu);
    out[3] = (uint8_t)((BE_PROTOCOL_MAGIC >> 24) & 0xffu);
    out[4] = (uint8_t)(BE_PROTOCOL_VERSION & 0xffu);
    out[5] = 0;
    out[6] = (uint8_t)(type & 0xffu);
    out[7] = (uint8_t)((type >> 8) & 0xffu);
    out[8] = (uint8_t)(flags & 0xffu);
    out[9] = (uint8_t)((flags >> 8) & 0xffu);
    out[10] = (uint8_t)((flags >> 16) & 0xffu);
    out[11] = (uint8_t)((flags >> 24) & 0xffu);
    size_t i;
    for (i = 0; i < 8; i++) out[12 + i] = (uint8_t)((request_id >> (8 * i)) & 0xffu);
    for (i = 0; i < 4; i++) out[20 + i] = (uint8_t)((fn_id >> (8 * i)) & 0xffu);
    for (i = 0; i < 4; i++) out[24 + i] = (uint8_t)((payload_len >> (8 * i)) & 0xffu);
}

static int send_all_fd(int fd, const void *buf, size_t n) {
    const uint8_t *p = (const uint8_t *)buf;
    size_t off = 0;
    while (off < n) {
        ssize_t r = send(fd, p + off, n - off, MSG_NOSIGNAL);
        if (r < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        if (r == 0) return -1;
        off += (size_t)r;
    }
    return 0;
}

static void sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static void deadline_from_now(uint32_t ms, struct timespec *ts) {
    clock_gettime(CLOCK_MONOTONIC, ts);
    ts->tv_sec += (time_t)(ms / 1000u);
    ts->tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}

static int32_t remaining_ms(const struct timespec *deadline) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t d = ((int64_t)deadline->tv_sec - (int64_t)now.tv_sec) * 1000 +
                ((int64_t)deadline->tv_nsec - (int64_t)now.tv_nsec) / 1000000;
    if (d <= 0) return 0;
    if (d > (int64_t)UINT32_MAX) return (int32_t)UINT32_MAX;
    return (int32_t)d;
}

static uint32_t client_timeout_locked(const be_client *c) {
    return c->timeout_ms ? c->timeout_ms : BE_DEFAULT_TIMEOUT_MS;
}

static uint64_t next_request_id_locked(be_client *c) {
    uint64_t id = ++c->next_request_id;
    if (id == 0) id = ++c->next_request_id; /* 0 is reserved */
    c->last_request_id = id;
    return id;
}

static be_pending *pending_find_locked(be_client *c, uint64_t request_id) {
    be_pending *p = c->pending;
    while (p) {
        if (p->request_id == request_id) return p;
        p = p->next;
    }
    return NULL;
}

static void pending_unlink_locked(be_client *c, be_pending *entry) {
    be_pending **pp = &c->pending;
    while (*pp) {
        if (*pp == entry) {
            *pp = entry->next;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void fail_all_pending_locked(be_client *c, int32_t status) {
    be_pending *p = c->pending;
    while (p) {
        if (!p->done) {
            p->done = 1;
            p->status = status;
        }
        p = p->next;
    }
    pthread_cond_broadcast(&c->cv);
}

/* Wake the reader out of read()/poll() without closing the fd (the fd is
 * owned by connect()/close(), never by the reader thread). */
static void wake_reader(be_client *c) {
    int fd;
    pthread_mutex_lock(&c->mu);
    fd = c->fd;
    pthread_mutex_unlock(&c->mu);
    if (fd >= 0) shutdown(fd, SHUT_RDWR);
}

static void mark_disconnected(be_client *c, int32_t status) {
    pthread_mutex_lock(&c->mu);
    c->connected = 0;
    c->stopping = 1;
    /* The session is over: the next connect() must consult T05 again. */
    c->lifecycle_done = 0;
    fail_all_pending_locked(c, status);
    pthread_mutex_unlock(&c->mu);
    wake_reader(c);
}

/* ------------------------------------------------------------------ */
/* path discovery (never a fixed path; see INTERFACES.md section 9)    */
/* ------------------------------------------------------------------ */

static int derive_socket_path(char *out, size_t cap) {
    const char *path = getenv("BE_PROXY_SOCK");
    if (path && *path) {
        if (strlen(path) + 1u > cap) return BE_ERR_BAD_VALUE;
        snprintf(out, cap, "%s", path);
        return 0;
    }
    const char *dir = getenv("BE_SOCKET_DIR");
    if (!dir || !*dir) dir = getenv("XDG_RUNTIME_DIR");
    if (!dir || !*dir) dir = getenv("TMPDIR");
    if (!dir || !*dir) dir = "/tmp/opencode";
    static unsigned counter;
    unsigned seq = __atomic_add_fetch(&counter, 1u, __ATOMIC_RELAXED);
    int64_t ns = now_us();
    int n = snprintf(out, cap, "%s/be-proxy-%ld-%llx-%u.sock", dir, (long)getpid(),
                     (unsigned long long)ns, seq);
    if (n < 0 || (size_t)n >= cap || (size_t)n >= BE_SOCKADDR_MAX) return BE_ERR_BAD_VALUE;
    return 0;
}

static int ensure_socket_path(be_client *c) {
    int need_lifecycle;
    pthread_mutex_lock(&c->mu);
    need_lifecycle = !c->path_explicit && !c->lifecycle_done;
    if (need_lifecycle) c->lifecycle_done = 1;
    pthread_mutex_unlock(&c->mu);

    if (need_lifecycle) {
        /* T05 (strong) reaps/spawns the server and may call
         * be_client_set_socket_path() here; that path stays lifecycle-managed. */
        int rc;
        g_in_lifecycle = 1;
        rc = be_client_lifecycle_ensure(c);
        g_in_lifecycle = 0;
        if (rc < 0) {
            /* Report the failure as-is and clear the latch so the NEXT connect
             * asks T05 again.  Do not fall back to a derived path: nothing can
             * be listening there yet and it would only cost a full
             * BE_CONNECT_RETRIES x BE_CONNECT_RETRY_MS wait. */
            pthread_mutex_lock(&c->mu);
            c->lifecycle_done = 0;
            pthread_mutex_unlock(&c->mu);
            return BE_ERR_NO_SERVER;
        }
    }

    pthread_mutex_lock(&c->mu);
    if (c->socket_path[0] == '\0') {
        char path[BE_SOCKADDR_MAX];
        int rc = derive_socket_path(path, sizeof(path));
        if (rc != 0) {
            pthread_mutex_unlock(&c->mu);
            return rc;
        }
        snprintf(c->socket_path, sizeof(c->socket_path), "%s", path);
        /* A path from BE_PROXY_SOCK is explicit: do not ask T05 to spawn. */
        const char *envp = getenv("BE_PROXY_SOCK");
        if (envp && *envp && !strcmp(envp, path)) c->path_explicit = 1;
    }
    pthread_mutex_unlock(&c->mu);
    return 0;
}

static int connect_once(const char *path, int *out_fd) {
    struct sockaddr_un addr;
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(addr.sun_path)) return BE_ERR_BAD_VALUE;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return BE_ERR_IO;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, n);
    if (connect(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr)) != 0) {
        int e = errno;
        close(fd);
        if (e == ENOENT || e == ECONNREFUSED || e == EAGAIN || e == EINTR)
            return BE_ERR_NO_SERVER;
        return BE_ERR_IO;
    }
    *out_fd = fd;
    return 0;
}

/* ------------------------------------------------------------------ */
/* public client lifecycle                                             */
/* ------------------------------------------------------------------ */

be_client *be_client_create(const char *socket_path) {
    be_client *c = (be_client *)calloc(1, sizeof(*c));
    if (!c) return NULL;
    c->owner_pid = getpid();
    pthread_mutex_init(&c->mu, NULL);
    pthread_mutex_init(&c->wmu, NULL);
    pthread_mutex_init(&c->conn_mu, NULL);
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    /* Monotonic deadlines: immune to wall-clock jumps. */
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&c->cv, &ca);
    pthread_condattr_destroy(&ca);
    c->fd = -1;
    c->timeout_ms = BE_DEFAULT_TIMEOUT_MS;
    c->reconnect_min_ms = BE_RECONNECT_MIN_MS;
    if (socket_path && *socket_path) {
        if (strlen(socket_path) + 1u > sizeof(c->socket_path)) {
            be_client_destroy(c);
            return NULL;
        }
        snprintf(c->socket_path, sizeof(c->socket_path), "%s", socket_path);
        c->path_explicit = 1;
    } else {
        const char *envp = getenv("BE_PROXY_SOCK");
        if (envp && *envp && strlen(envp) + 1u <= sizeof(c->socket_path)) {
            snprintf(c->socket_path, sizeof(c->socket_path), "%s", envp);
            c->path_explicit = 1;
        }
    }
    be_trace_init();
    return c;
}

be_client *be_client_default(void) {
    pthread_mutex_lock(&g_default_mu);
    if (!g_default) g_default = be_client_create(NULL);
    be_client *c = g_default;
    pthread_mutex_unlock(&g_default_mu);
    return c;
}

/* Body of be_client_connect(); assumes the caller checked the fork guard. */
static int connect_impl(be_client *c) {
    pthread_mutex_lock(&c->conn_mu);

    pthread_mutex_lock(&c->mu);
    if (c->connected && c->fd >= 0) {
        pthread_mutex_unlock(&c->mu);
        pthread_mutex_unlock(&c->conn_mu);
        return 0;
    }
    pthread_mutex_unlock(&c->mu);

    /* Reap a previous (dead) reader and its fd before reconnecting. */
    if (c->reader_created) {
        pthread_mutex_lock(&c->mu);
        c->stopping = 1;
        int fd = c->fd;
        pthread_mutex_unlock(&c->mu);
        if (fd >= 0) shutdown(fd, SHUT_RDWR);
        pthread_join(c->reader_thread, NULL);
        c->reader_created = 0;
        /* Close under wmu: an in-flight send must not see a reused fd. */
        pthread_mutex_lock(&c->wmu);
        pthread_mutex_lock(&c->mu);
        if (c->fd >= 0) {
            close(c->fd);
            c->fd = -1;
        }
        c->connected = 0;
        pthread_mutex_unlock(&c->mu);
        pthread_mutex_unlock(&c->wmu);
    }

    int rc = ensure_socket_path(c);
    if (rc != 0) {
        pthread_mutex_unlock(&c->conn_mu);
        return rc;
    }

    char path[BE_SOCKADDR_MAX];
    pthread_mutex_lock(&c->mu);
    snprintf(path, sizeof(path), "%s", c->socket_path);
    pthread_mutex_unlock(&c->mu);
    if (path[0] == '\0') {
        pthread_mutex_unlock(&c->conn_mu);
        return BE_ERR_NO_SERVER;
    }

    int fd = -1;
    rc = BE_ERR_NO_SERVER;
    uint32_t attempt;
    for (attempt = 0; attempt < BE_CONNECT_RETRIES; attempt++) {
        rc = connect_once(path, &fd);
        if (rc == 0) break;
        if (rc != BE_ERR_NO_SERVER) break;
        if (attempt + 1u < BE_CONNECT_RETRIES) sleep_ms(BE_CONNECT_RETRY_MS);
    }
    if (rc != 0) {
        /* Nothing is listening: clear the latch so the next connect() asks T05
         * again instead of being stuck on a dead path. */
        pthread_mutex_lock(&c->mu);
        c->lifecycle_done = 0;
        pthread_mutex_unlock(&c->mu);
        pthread_mutex_unlock(&c->conn_mu);
        return rc;
    }

    pthread_mutex_lock(&c->mu);
    c->fd = fd;
    c->connected = 1;
    c->stopping = 0;
    c->version_mismatch = 0;
    pthread_mutex_unlock(&c->mu);

    if (pthread_create(&c->reader_thread, NULL, be_proxy_rt_reader_main, c) != 0) {
        pthread_mutex_lock(&c->mu);
        close(c->fd);
        c->fd = -1;
        c->connected = 0;
        c->lifecycle_done = 0;
        pthread_mutex_unlock(&c->mu);
        pthread_mutex_unlock(&c->conn_mu);
        return BE_ERR_INTERNAL;
    }
    c->reader_created = 1;
    pthread_mutex_unlock(&c->conn_mu);
    return 0;
}

int be_client_connect(be_client *c) {
    if (!c) return BE_ERR_NOT_CONNECTED;
    /* fork() child: never touch the inherited socket / spawn a server. */
    if (be_proxy_rt_fork_child(c)) return BE_ERR_NOT_CONNECTED;

    int rc = connect_impl(c);
    if (rc != 0) {
        /* Any failed connect (explicit or lazy) starts the lazy-retry cooldown,
         * so a following call cannot hammer connect()/spawn in a tight loop. */
        pthread_mutex_lock(&c->mu);
        c->last_reconnect_us = now_us();
        pthread_mutex_unlock(&c->mu);
    }
    return rc;
}

/* Assumes conn_mu is held. */
static void close_locked(be_client *c) {
    int fd;
    pthread_mutex_lock(&c->mu);
    c->stopping = 1;
    fd = c->fd;
    c->connected = 0;
    /* A closed session never keeps the "already asked T05" latch. */
    c->lifecycle_done = 0;
    /* Explicit close is a user action: the next call may reconnect at once. */
    c->last_reconnect_us = 0;
    c->reconnect_inflight = 0;
    fail_all_pending_locked(c, BE_ERR_DISCONNECTED);
    pthread_mutex_unlock(&c->mu);

    if (fd >= 0) shutdown(fd, SHUT_RDWR);
    if (c->reader_created) {
        pthread_join(c->reader_thread, NULL);
        c->reader_created = 0;
    }
    /* Close under wmu: an in-flight send must not see a reused fd. */
    pthread_mutex_lock(&c->wmu);
    pthread_mutex_lock(&c->mu);
    if (c->fd >= 0) {
        close(c->fd);
        c->fd = -1;
    }
    c->connected = 0;
    c->stopping = 0;
    fail_all_pending_locked(c, BE_ERR_DISCONNECTED);
    pthread_mutex_unlock(&c->mu);
    pthread_mutex_unlock(&c->wmu);
}

void be_client_close(be_client *c) {
    if (!c) return;
    /* fork() child: the fd belongs to the parent's connection; closing our
     * copy is harmless to the parent but would also shut down our read side
     * and confuse later child-side teardown, so leave everything untouched. */
    if (be_proxy_rt_fork_child(c)) return;
    pthread_mutex_lock(&c->conn_mu);
    close_locked(c);
    pthread_mutex_unlock(&c->conn_mu);
}

void be_client_destroy(be_client *c) {
    if (!c) return;
    be_client_close(c);
    be_client_lifecycle_shutdown(c);
    /* Never leave be_client_default() pointing at freed memory: a later call
     * lazily creates a fresh client. */
    pthread_mutex_lock(&g_default_mu);
    int is_default = (c == g_default);
    if (is_default) g_default = NULL;
    pthread_mutex_unlock(&g_default_mu);
    be_pending *p;
    pthread_mutex_lock(&c->mu);
    p = c->pending;
    c->pending = NULL;
    pthread_mutex_unlock(&c->mu);
    while (p) {
        be_pending *next = p->next;
        free(p->payload);
        free(p);
        p = next;
    }
    pthread_cond_destroy(&c->cv);
    pthread_mutex_destroy(&c->mu);
    pthread_mutex_destroy(&c->wmu);
    pthread_mutex_destroy(&c->conn_mu);
    free(c);
}

int be_client_is_connected(const be_client *c) {
    if (!c) return 0;
    be_client *m = (be_client *)c; /* const read under the mutex */
    pthread_mutex_lock(&m->mu);
    int v = m->connected;
    pthread_mutex_unlock(&m->mu);
    return v;
}

int be_client_fd(const be_client *c) { return c ? be_proxy_rt_fd((be_client *)c) : -1; }

void be_client_set_socket_path(be_client *c, const char *path) {
    if (!c) return;
    pthread_mutex_lock(&c->mu);
    if (path && *path && strlen(path) + 1u <= sizeof(c->socket_path)) {
        snprintf(c->socket_path, sizeof(c->socket_path), "%s", path);
        /* A path supplied by T05 from inside lifecycle_ensure() is still
         * lifecycle-managed (restart must remain possible).  Only a path the
         * caller pinned outside ensure() disables ensure(). */
        if (!g_in_lifecycle) c->path_explicit = 1;
    } else {
        c->socket_path[0] = '\0';
        c->path_explicit = 0;
    }
    pthread_mutex_unlock(&c->mu);
}

const char *be_client_socket_path(const be_client *c) {
    if (!c) return NULL;
    be_client *m = (be_client *)c;
    pthread_mutex_lock(&m->mu);
    const char *p = m->socket_path[0] ? m->socket_path : NULL;
    pthread_mutex_unlock(&m->mu);
    return p;
}

void be_client_set_timeout(be_client *c, uint32_t timeout_ms) {
    if (!c) return;
    pthread_mutex_lock(&c->mu);
    c->timeout_ms = timeout_ms ? timeout_ms : BE_DEFAULT_TIMEOUT_MS;
    pthread_mutex_unlock(&c->mu);
}

uint32_t be_client_timeout(const be_client *c) {
    if (!c) return BE_DEFAULT_TIMEOUT_MS;
    be_client *m = (be_client *)c;
    pthread_mutex_lock(&m->mu);
    uint32_t t = m->timeout_ms;
    pthread_mutex_unlock(&m->mu);
    return t ? t : BE_DEFAULT_TIMEOUT_MS;
}

uint64_t be_client_last_request_id(const be_client *c) {
    if (!c) return 0;
    be_client *m = (be_client *)c;
    pthread_mutex_lock(&m->mu);
    uint64_t v = m->last_request_id;
    pthread_mutex_unlock(&m->mu);
    return v;
}

/* ------------------------------------------------------------------ */
/* framing / dispatch (used by reader.c and rpc_client.c)              */
/* ------------------------------------------------------------------ */

int be_proxy_rt_fd(be_client *c) {
    if (!c) return -1;
    pthread_mutex_lock(&c->mu);
    int fd = c->connected ? c->fd : -1;
    pthread_mutex_unlock(&c->mu);
    return fd;
}

int be_proxy_rt_reader_should_stop(be_client *c) {
    if (!c) return 1;
    pthread_mutex_lock(&c->mu);
    int stop = c->stopping || !c->connected;
    pthread_mutex_unlock(&c->mu);
    return stop;
}

int be_proxy_rt_on_reader_thread(be_client *c) {
    if (!c) return 0;
    if (be_callbacks_on_reader_thread()) return 1;
    int same = 0;
    pthread_mutex_lock(&c->mu);
    if (c->reader_created) same = pthread_equal(pthread_self(), c->reader_thread);
    pthread_mutex_unlock(&c->mu);
    return same;
}

/* Lazy reconnect for be_client_call().  Any thread may call it; after a
 * disconnect exactly one of them performs the connect()/ensure() cycle, the
 * others fail fast, and further attempts are rate-limited by
 * reconnect_min_ms so a dying server cannot cause a spawn storm.
 *
 * The old "auto_connect_tried" latch is gone: a call after a crash always
 * re-enters be_client_connect() (and therefore T05's ensure) once the
 * cooldown allows, so the server gets restarted. */
int be_proxy_rt_ensure_connected(be_client *c) {
    if (!c) return BE_ERR_NOT_CONNECTED;
    if (be_client_is_connected(c)) return 0;
    if (be_proxy_rt_on_reader_thread(c)) return BE_ERR_NOT_CONNECTED;

    int64_t now = now_us();
    pthread_mutex_lock(&c->mu);
    if (c->reconnect_inflight) {
        pthread_mutex_unlock(&c->mu);
        return BE_ERR_NOT_CONNECTED;
    }
    if (c->last_reconnect_us != 0) {
        int64_t cooldown =
            (int64_t)(c->reconnect_min_ms ? c->reconnect_min_ms : BE_RECONNECT_MIN_MS) *
            1000;
        if (now - c->last_reconnect_us < cooldown) {
            /* Within the cooldown: report "not connected" without spawning. */
            pthread_mutex_unlock(&c->mu);
            return BE_ERR_NOT_CONNECTED;
        }
    }
    c->reconnect_inflight = 1;
    pthread_mutex_unlock(&c->mu);

    int rc = be_client_connect(c);

    /* Starting the cooldown on completion (not on start) also covers a slow
     * 5 s connect-retry cycle: the window begins when the attempt is over. */
    pthread_mutex_lock(&c->mu);
    c->reconnect_inflight = 0;
    c->last_reconnect_us = now_us();
    pthread_mutex_unlock(&c->mu);
    return rc;
}

int be_proxy_rt_send_frame(be_client *c, uint32_t type, uint32_t flags,
                           uint64_t request_id, uint32_t fn_id, const void *payload,
                           uint32_t len) {
    if (!c) return BE_ERR_NOT_CONNECTED;
    if (len > BE_MAX_MESSAGE) return BE_ERR_MSG_TOO_LARGE;
    uint8_t hdr[BE_HEADER_SIZE];
    frame_encode(hdr, (uint16_t)type, flags, request_id, fn_id, len);

    pthread_mutex_lock(&c->wmu);
    pthread_mutex_lock(&c->mu);
    int fd = (c->connected && !c->stopping) ? c->fd : -1;
    pthread_mutex_unlock(&c->mu);

    int rc = 0;
    if (fd < 0) {
        rc = BE_ERR_NOT_CONNECTED;
    } else if (send_all_fd(fd, hdr, sizeof(hdr)) != 0 ||
               (len != 0 && send_all_fd(fd, payload, len) != 0)) {
        rc = BE_ERR_IO;
    }
    pthread_mutex_unlock(&c->wmu);

    if (rc == BE_ERR_IO) mark_disconnected(c, BE_ERR_DISCONNECTED);
    return rc;
}

int be_proxy_rt_dispatch(be_client *c, const be_msg_header *h, uint8_t *payload,
                         uint32_t len) {
    if (!c || !h) {
        free(payload);
        return 0;
    }
    if (h->type != BE_MSG_RESPONSE) {
        free(payload);
        return 0;
    }
    pthread_mutex_lock(&c->mu);
    be_pending *p = pending_find_locked(c, h->request_id);
    if (p && !p->done) {
        p->done = 1;
        p->status = 0;
        p->header_flags = h->flags;
        p->payload = payload;
        p->payload_len = len;
        pthread_cond_broadcast(&c->cv);
        pthread_mutex_unlock(&c->mu);
        return 1;
    }
    pthread_mutex_unlock(&c->mu);
    /* Late response (caller already timed out) or duplicate: drop it. */
    free(payload);
    return 0;
}

int be_proxy_rt_pending_done(be_client *c, uint64_t request_id) {
    if (!c) return 0;
    pthread_mutex_lock(&c->mu);
    be_pending *p = pending_find_locked(c, request_id);
    int done = p && p->done;
    pthread_mutex_unlock(&c->mu);
    return done;
}

/* 1 the first time a version mismatch is seen on this connection, 0 after. */
int be_proxy_rt_note_version_mismatch(be_client *c) {
    if (!c) return 0;
    pthread_mutex_lock(&c->mu);
    int first = !c->version_mismatch;
    c->version_mismatch = 1;
    pthread_mutex_unlock(&c->mu);
    return first;
}

void be_proxy_rt_reader_exit(be_client *c, int32_t status) {
    if (!c) return;
    pthread_mutex_lock(&c->mu);
    c->connected = 0;
    c->stopping = 1;
    /* EOF/protocol error/peer ERROR: allow exactly one ensure() on the next
     * connect() (T05 restarts the server then). */
    c->lifecycle_done = 0;
    fail_all_pending_locked(c, status);
    pthread_mutex_unlock(&c->mu);
}

/* If the pending entry is complete, remove it from the table and hand the
 * result to the caller.  Returns 1 when taken, 0 when still in flight. */
static int pending_try_take(be_client *c, uint64_t request_id, int32_t *out_status,
                            uint32_t *out_header_flags, uint8_t **out_payload,
                            uint32_t *out_len) {
    pthread_mutex_lock(&c->mu);
    be_pending *p = pending_find_locked(c, request_id);
    if (!p || !p->done) {
        pthread_mutex_unlock(&c->mu);
        return 0;
    }
    int32_t status = p->status;
    uint32_t hflags = p->header_flags;
    uint8_t *payload = p->payload;
    uint32_t len = p->payload_len;
    p->payload = NULL;
    p->payload_len = 0;
    pending_unlink_locked(c, p);
    pthread_mutex_unlock(&c->mu);
    free(p);
    *out_status = status;
    *out_header_flags = hflags;
    if (status == 0) {
        *out_payload = payload;
        *out_len = len;
    } else {
        free(payload);
        *out_payload = NULL;
        *out_len = 0;
    }
    return 1;
}

/* Abandon a pending request (timeout).  The reader drops a late response
 * because the entry is no longer in the table. */
static void pending_cancel(be_client *c, uint64_t request_id) {
    pthread_mutex_lock(&c->mu);
    be_pending *p = pending_find_locked(c, request_id);
    if (p) {
        pending_unlink_locked(c, p);
        free(p->payload);
        p->payload = NULL;
    }
    pthread_mutex_unlock(&c->mu);
    free(p);
}

/* Wait for one pending request.  On the reader thread (a reentrant call made
 * from inside a JS callback) the reader cannot read for us, so the nested
 * pump reads and dispatches messages itself. */
static int wait_pending(be_client *c, uint64_t request_id, uint32_t timeout_ms,
                        int nested, int32_t *out_status, uint32_t *out_header_flags,
                        uint8_t **out_payload, uint32_t *out_len) {
    struct timespec deadline;
    deadline_from_now(timeout_ms, &deadline);
    *out_status = 0;
    *out_payload = NULL;
    *out_len = 0;
    *out_header_flags = 0;

    for (;;) {
        if (pending_try_take(c, request_id, out_status, out_header_flags, out_payload,
                             out_len))
            return 0;

        if (nested) {
            int32_t left = remaining_ms(&deadline);
            if (left <= 0) {
                pending_cancel(c, request_id);
                *out_status = BE_ERR_TIMEOUT;
                return BE_ERR_TIMEOUT;
            }
            int rc = be_proxy_rt_pump(c, request_id, (uint32_t)left);
            if (rc < 0) {
                /* The pump failed every pending request (EOF/protocol). */
                if (!pending_try_take(c, request_id, out_status, out_header_flags,
                                      out_payload, out_len)) {
                    pending_cancel(c, request_id);
                    *out_status = rc;
                    return rc;
                }
                return 0;
            }
            continue;
        }

        pthread_mutex_lock(&c->mu);
        be_pending *p = pending_find_locked(c, request_id);
        if (!p || p->done) {
            pthread_mutex_unlock(&c->mu);
            continue;
        }
        int wrc = pthread_cond_timedwait(&c->cv, &c->mu, &deadline);
        pthread_mutex_unlock(&c->mu);
        if (wrc == ETIMEDOUT) {
            if (pending_try_take(c, request_id, out_status, out_header_flags,
                                 out_payload, out_len))
                return 0;
            pending_cancel(c, request_id);
            *out_status = BE_ERR_TIMEOUT;
            return BE_ERR_TIMEOUT;
        }
    }
}

int be_proxy_rt_transact(be_client *c, uint32_t type, uint32_t flags,
                         uint32_t fn_id, const void *payload, uint32_t len,
                         uint32_t timeout_ms, uint8_t **out_payload,
                         uint32_t *out_len, uint32_t *out_header_flags,
                         uint64_t *out_request_id) {
    if (out_payload) *out_payload = NULL;
    if (out_len) *out_len = 0;
    if (out_header_flags) *out_header_flags = 0;
    if (out_request_id) *out_request_id = 0;
    if (!c) return BE_ERR_NOT_CONNECTED;
    if (len > BE_MAX_MESSAGE) return BE_ERR_MSG_TOO_LARGE;
    /* fork() child: the inherited fd belongs to the parent's stream. */
    if (be_proxy_rt_fork_child(c)) return BE_ERR_NOT_CONNECTED;

    uint32_t eff_timeout;
    pthread_mutex_lock(&c->mu);
    eff_timeout = timeout_ms ? timeout_ms : client_timeout_locked(c);
    int connected = c->connected && !c->stopping && c->fd >= 0;
    pthread_mutex_unlock(&c->mu);
    if (!connected) return BE_ERR_NOT_CONNECTED;

    int nested = be_proxy_rt_on_reader_thread(c);
    if (nested) {
        be_reentrancy_policy policy = be_callbacks_reentrancy_policy();
        if (policy != BE_REENTRANCY_ALLOW) {
            /* ERROR: refuse.  QUEUE needs a main-thread pump that only T04/T05
             * can provide; refusing is the only deadlock-free behaviour. */
            return BE_ERR_REENTRANT;
        }
    }

    if (flags & BE_FLAG_NO_REPLY) {
        uint64_t id;
        pthread_mutex_lock(&c->mu);
        id = next_request_id_locked(c);
        pthread_mutex_unlock(&c->mu);
        if (out_request_id) *out_request_id = id;
        int rc = be_proxy_rt_send_frame(c, type, flags, id, fn_id, payload, len);
        if (rc == 0) {
            BE_TRACE_WIRE(BE_TRACE_LAYER_PROXY_WIRE, 1, (uint16_t)type, id, fn_id, 0,
                          flags, len);
        }
        return rc;
    }

    be_pending *p = (be_pending *)calloc(1, sizeof(*p));
    if (!p) return BE_ERR_INTERNAL;

    uint64_t id;
    pthread_mutex_lock(&c->mu);
    if (!c->connected || c->stopping || c->fd < 0) {
        pthread_mutex_unlock(&c->mu);
        free(p);
        return BE_ERR_NOT_CONNECTED;
    }
    id = next_request_id_locked(c);
    p->request_id = id;
    p->next = c->pending;
    c->pending = p;
    pthread_mutex_unlock(&c->mu);
    if (out_request_id) *out_request_id = id;

    int rc = be_proxy_rt_send_frame(c, type, flags, id, fn_id, payload, len);
    if (rc != 0) {
        pthread_mutex_lock(&c->mu);
        pending_unlink_locked(c, p);
        pthread_mutex_unlock(&c->mu);
        free(p);
        return rc;
    }
    BE_TRACE_WIRE(BE_TRACE_LAYER_PROXY_WIRE, 1, (uint16_t)type, id, fn_id, 0, flags,
                  len);

    int32_t status = 0;
    uint32_t hflags = 0;
    rc = wait_pending(c, id, eff_timeout, nested, &status, &hflags, out_payload,
                      out_len);
    if (out_header_flags) *out_header_flags = hflags;
    if (rc != 0) return rc;
    return status;
}

/* ------------------------------------------------------------------ */
/* weak fallbacks (INTERFACES.md section 6.1)                          */
/* ------------------------------------------------------------------ */
/*
 * A --runtime-only proxy must link and run without proxy/callbacks.c (T04),
 * proxy/lifecycle.c (T05) or the generated sources (T03).  Strong definitions
 * in the full build override these weak ones; they never abort.
 */

__attribute__((weak)) int be_callbacks_handle_message(const be_msg_header *h,
                                                      const uint8_t *payload,
                                                      size_t len, be_writer *reply) {
    (void)h;
    (void)payload;
    (void)len;
    (void)reply;
    return BE_ERR_CALLBACK;
}

__attribute__((weak)) void be_callbacks_mark_reader_thread(int on) { (void)on; }

__attribute__((weak)) int be_callbacks_on_reader_thread(void) { return 0; }

__attribute__((weak)) be_reentrancy_policy be_callbacks_reentrancy_policy(void) {
    /* Safe default: a nested call from a callback fails instead of hanging. */
    return BE_REENTRANCY_ERROR;
}

__attribute__((weak)) int be_generated_callback_invoke(uint32_t proto_id, void *fn,
                                                       be_reader *r, be_writer *result,
                                                       void *user) {
    (void)proto_id;
    (void)fn;
    (void)r;
    (void)result;
    (void)user;
    return BE_ERR_CALLBACK;
}

__attribute__((weak)) int be_client_lifecycle_ensure(be_client *c) {
    (void)c;
    return 0;
}

__attribute__((weak)) void be_client_lifecycle_shutdown(be_client *c) { (void)c; }
