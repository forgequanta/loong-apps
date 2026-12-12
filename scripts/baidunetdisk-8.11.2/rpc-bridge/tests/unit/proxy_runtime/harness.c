/*
 * tests/unit/proxy_runtime/harness.c -- T01 proxy-runtime test driver.
 *
 * Compiled together with proxy/runtime.c, rpc_client.c, reader.c and values.c
 * for loongarch64 by the suite's Python tests, then driven against an
 * in-process fake be-server (fake_server.py).  Every subcommand asserts
 * internally and exits non-zero on the first failed expectation.
 *
 * The harness is the client of the frozen headers only: it never reaches into
 * T01 internals.  With -DHARNESS_MOCK_CALLBACKS it supplies a strong
 * be_callbacks_handle_message() (standing in for T04) so CALLBACK /
 * CALLBACK_RESULT and reentrant nested calls can be exercised; without it the
 * weak T01 fallback is used and must fail cleanly.
 */

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/un.h>
#include <sys/wait.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/callbacks.h"
#include "proxy/runtime.h"
#include "proxy/special.h"

/* ------------------------------------------------------------------ */
/* function ids understood by fake_server.py                           */
/* ------------------------------------------------------------------ */

enum {
    FN_ECHO_U32 = 0x7001,
    FN_ECHO_MIX = 0x7002,
    FN_ECHO_STR = 0x7003,
    FN_ECHO_ARRAY = 0x7004,
    FN_ECHO_PTR = 0x7005,
    FN_ECHO_BOOL = 0x7006,
    FN_F32_BITS = 0x7007,
    FN_F64_BITS = 0x7008,
    FN_SLOW = 0x7009,
    FN_NO_REPLY = 0x700A,
    FN_BIG_STR = 0x700B,
    FN_CALLBACK = 0x700C,
    FN_STATUS_ERR = 0x700D,
    FN_MIXED = 0x700E,
    FN_PARTIAL = 0x700F,
    FN_BAD_MAGIC = 0x7010,
    FN_BAD_VERSION = 0x7011,
    FN_BAD_LEN = 0x7012,
    FN_CLOSE_AFTER = 0x7013,
    FN_NESTED = 0x7014,
    FN_FREE_STR = 0x7015,
    FN_U64 = 0x7016,
    FN_BYTES_ECHO = 0x7017,
    FN_VERSION_OLD = 0x7018
};

/* callback proto ids (only used to tag CALLBACK messages) */
#define PROTO_STR_CB 0x00001234u
#define PROTO_NESTED_CB 0x00005678u

/* ------------------------------------------------------------------ */
/* assertions                                                          */
/* ------------------------------------------------------------------ */

static int g_failures;

#define FAILF(...)                                                             \
    do {                                                                       \
        fprintf(stderr, "harness: FAIL %s:%d: ", __FILE__, __LINE__);          \
        fprintf(stderr, __VA_ARGS__);                                          \
        fputc('\n', stderr);                                                   \
        g_failures++;                                                          \
    } while (0)

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) FAILF("%s", #cond);                                       \
    } while (0)

#define CHECK_RC(expr)                                                         \
    do {                                                                       \
        int _rc = (expr);                                                      \
        if (_rc != 0) FAILF("%s -> %d (%s)", #expr, _rc, be_status_name(_rc)); \
    } while (0)

#define CHECK_RC_IS(expr, expect)                                              \
    do {                                                                       \
        int _rc = (expr);                                                      \
        if (_rc != (expect))                                                   \
            FAILF("%s -> %d (%s), expected %d (%s)", #expr, _rc,               \
                  be_status_name(_rc), (int)(expect),                          \
                  be_status_name(expect));                                     \
    } while (0)

#define CHECK_U32(val, expect)                                                 \
    do {                                                                       \
        if ((val).kind != BE_VAL_U32 || (val).v.u32 != (uint32_t)(expect))     \
            FAILF("u32 value: kind=%u v=%lu expected %lu", (unsigned)(val).kind, \
                  (unsigned long)((val).kind == BE_VAL_U32 ? (val).v.u32 : 0),  \
                  (unsigned long)(uint32_t)(expect));                          \
    } while (0)

static int count_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    if (!d) return -1;
    int n = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        n++;
    }
    closedir(d);
    return n;
}

static int64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* client helpers                                                      */
/* ------------------------------------------------------------------ */

static be_client *open_client(const char *path) {
    be_client *c = be_client_create(path);
    if (!c) {
        FAILF("be_client_create returned NULL");
        return NULL;
    }
    CHECK_RC(be_client_connect(c));
    CHECK(be_client_is_connected(c));
    CHECK(be_client_fd(c) >= 0);
    return c;
}

static void close_client(be_client *c) {
    if (!c) return;
    be_client_close(c);
    be_client_destroy(c);
}

/* ------------------------------------------------------------------ */
/* round-trip / codec                                                  */
/* ------------------------------------------------------------------ */

static void t_roundtrip(be_client *c) {
    be_value ret = be_value_void();
    be_value args[1];

    args[0] = be_value_u32(41);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 42);

    /* string with embedded NUL and UTF-8 ("a\0b中") */
    {
        const char s[] = {'a', '\0', 'b', (char)0xE4, (char)0xB8, (char)0xAD};
        args[0] = be_value_str(s, sizeof(s));
        CHECK_RC_IS(be_client_call(c, FN_ECHO_STR, args, 1, &ret), 0);
        CHECK(ret.kind == BE_VAL_STRING);
        CHECK(ret.len == sizeof(s) + 1); /* server appends '!' */
        if (ret.kind == BE_VAL_STRING && ret.v.str) {
            CHECK(!memcmp(ret.v.str, s, sizeof(s)));
            CHECK(ret.v.str[sizeof(s)] == '!');
            CHECK(ret.v.str[ret.len] == '\0'); /* NUL beyond the wire length */
            CHECK(ret.flags & BE_VAL_F_OWNED);
        } else {
            FAILF("expected a string return");
        }
        be_value_release(&ret);
    }

    /* empty string stays a string, not NULL */
    {
        args[0] = be_value_str("", 0);
        CHECK_RC_IS(be_client_call(c, FN_ECHO_STR, args, 1, &ret), 0);
        CHECK(ret.kind == BE_VAL_STRING && ret.len == 1 && ret.v.str &&
              ret.v.str[0] == '!');
        be_value_release(&ret);
    }

    /* string array echo */
    {
        const char *items[3] = {"x", "", "中文"};
        args[0] = be_value_string_array(items, 3);
        CHECK_RC_IS(be_client_call(c, FN_ECHO_ARRAY, args, 1, &ret), 0);
        CHECK(ret.kind == BE_VAL_STRING_ARRAY);
        CHECK(ret.count == 3);
        if (ret.kind == BE_VAL_STRING_ARRAY && ret.v.str_array.items) {
            CHECK(ret.flags & BE_VAL_F_OWNED);
            CHECK(!strcmp(ret.v.str_array.items[0], "x"));
            CHECK(!strcmp(ret.v.str_array.items[1], ""));
            CHECK(!strcmp(ret.v.str_array.items[2], "中文"));
        }
        be_value_release(&ret);
    }

    /* ptr is always 0 */
    args[0] = be_value_ptr(NULL);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_PTR, args, 1, &ret), 0);
    CHECK(ret.kind == BE_VAL_PTR && ret.v.ptr == NULL);

    /* bool round-trip flips */
    args[0] = be_value_bool(1);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_BOOL, args, 1, &ret), 0);
    CHECK(ret.kind == BE_VAL_BOOL && ret.v.b == 0);

    /* free_str return: owned, NUL-terminated beyond len, binary-safe */
    {
        const char p[] = {'/', 's', '\0', 'p', 'a', 't', 'h'};
        args[0] = be_value_str(p, sizeof(p));
        CHECK_RC_IS(be_client_call(c, FN_FREE_STR, args, 1, &ret), 0);
        CHECK(ret.kind == BE_VAL_FREE_STR);
        CHECK(ret.len == sizeof(p));
        CHECK(ret.flags & BE_VAL_F_OWNED);
        if (ret.kind == BE_VAL_FREE_STR && ret.v.str) {
            CHECK(!memcmp(ret.v.str, p, sizeof(p)));
            CHECK(ret.v.str[ret.len] == '\0');
        }
        be_value_release(&ret);
    }

    /* u64 round-trip keeps every bit */
    args[0] = be_value_u64(0xFFFF00000000FFFFull);
    CHECK_RC_IS(be_client_call(c, FN_U64, args, 1, &ret), 0);
    CHECK(ret.kind == BE_VAL_U64 && ret.v.u64 == 0x0F0FF0F00F0FF0F0ull);
    be_value_release(&ret);

    /* bytes return: length-delimited, owned */
    {
        static const uint8_t bin[] = {0x00, 0xff, 0x7f, 0x80};
        args[0] = be_value_bytes(bin, sizeof(bin));
        CHECK_RC_IS(be_client_call(c, FN_BYTES_ECHO, args, 1, &ret), 0);
        CHECK(ret.kind == BE_VAL_BYTES && ret.len == sizeof(bin));
        CHECK(ret.flags & BE_VAL_F_OWNED);
        if (ret.kind == BE_VAL_BYTES && ret.v.bytes)
            CHECK(!memcmp(ret.v.bytes, bin, sizeof(bin)));
        be_value_release(&ret);
    }

    /* a NULL ret still consumes the value stream (no leak, no desync) */
    args[0] = be_value_str("consume", 7);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_STR, args, 1, NULL), 0);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_STR, args, 1, NULL), 0);

    /* explicit bridge error status comes back as a negative status */
    {
        int rc = be_client_call(c, FN_STATUS_ERR, NULL, 0, &ret);
        CHECK_RC_IS(rc, BE_ERR_UNKNOWN_FN);
    }

    /* argc limit: 0 args works, NULL args with argc 0 is fine */
    CHECK_RC_IS(be_client_call(c, FN_MIXED, NULL, 0, &ret), 0);
    CHECK_U32(ret, 0);

    be_value_release(&ret);
}

static void t_inout(be_client *c) {
    be_value args[6];
    be_value ret = be_value_void();

    args[0] = be_value_i32(100);                     /* plain */
    args[1] = be_value_inout_i32(-5);
    args[2] = be_value_inout_i64(9000000000LL);
    args[3] = be_value_inout_u32(7);
    args[4] = be_value_inout_bool(1);
    args[5] = be_value_inout_f64(1.25);

    CHECK_RC_IS(be_client_call(c, FN_ECHO_MIX, args, 6, &ret), 0);
    CHECK_U32(ret, 0xA5);
    CHECK(args[0].kind == BE_VAL_I32 && args[0].v.i32 == 100);
    CHECK(args[1].kind == BE_VAL_I32 && args[1].v.i32 == -4);
    CHECK(args[1].flags & BE_VAL_F_INOUT);
    CHECK(args[2].kind == BE_VAL_I64 && args[2].v.i64 == 9000000002LL);
    CHECK(args[3].kind == BE_VAL_U32 && args[3].v.u32 == 8);
    CHECK(args[4].kind == BE_VAL_BOOL && args[4].v.b == 0);
    CHECK(args[5].kind == BE_VAL_F64 && args[5].v.f64 == 1.75);
    CHECK(!(args[0].flags & BE_VAL_F_INOUT));
    be_value_release(&ret);
}

static void t_floats(be_client *c) {
    static const uint32_t f32_bits[] = {0x00000000u, 0x80000000u, 0x7f800000u,
                                        0xff800000u, 0x7fc00001u, 0x3f800000u};
    static const uint64_t f64_bits[] = {0x0000000000000000ull,
                                        0x8000000000000000ull,
                                        0x7ff0000000000000ull,
                                        0xfff0000000000000ull,
                                        0x7ff8000000000001ull,
                                        0x3ff0000000000000ull};
    size_t i;
    be_value ret = be_value_void();
    be_value args[1];

    for (i = 0; i < sizeof(f32_bits) / sizeof(f32_bits[0]); i++) {
        uint32_t got;
        args[0] = be_value_u32(f32_bits[i]);
        CHECK_RC_IS(be_client_call(c, FN_F32_BITS, args, 1, &ret), 0);
        CHECK(ret.kind == BE_VAL_F32);
        memcpy(&got, &ret.v.f32, sizeof(got));
        if (got != f32_bits[i])
            FAILF("f32 0x%08lx came back as 0x%08lx", (unsigned long)f32_bits[i],
                  (unsigned long)got);
    }
    for (i = 0; i < sizeof(f64_bits) / sizeof(f64_bits[0]); i++) {
        uint64_t got;
        args[0] = be_value_u64(f64_bits[i]);
        CHECK_RC_IS(be_client_call(c, FN_F64_BITS, args, 1, &ret), 0);
        CHECK(ret.kind == BE_VAL_F64);
        memcpy(&got, &ret.v.f64, sizeof(got));
        if (got != f64_bits[i])
            FAILF("f64 0x%016llx came back as 0x%016llx",
                  (unsigned long long)f64_bits[i], (unsigned long long)got);
    }
    be_value_release(&ret);
}

static void t_maxsize(be_client *c) {
    be_value ret = be_value_void();
    be_value args[1];
    char *big = (char *)malloc(BE_MAX_MESSAGE);
    size_t i;

    if (!big) {
        FAILF("out of memory for the max-size test");
        return;
    }
    memset(big, 'A', BE_MAX_MESSAGE);

    /* 16 MiB string + framing is more than BE_MAX_MESSAGE: rejected locally,
     * before anything is written. */
    args[0] = be_value_str(big, BE_MAX_MESSAGE);
    CHECK_RC_IS(be_client_call(c, FN_MIXED, args, 1, &ret), BE_ERR_MSG_TOO_LARGE);
    CHECK(be_client_is_connected(c)); /* the connection was not touched */

    /* just under the limit: a legal 8 MiB return travels fine */
    args[0] = be_value_u32(8u * 1024u * 1024u);
    CHECK_RC_IS(be_client_call(c, FN_BIG_STR, args, 1, &ret), 0);
    CHECK(ret.kind == BE_VAL_STRING);
    CHECK(ret.len == 8u * 1024u * 1024u);
    if (ret.kind == BE_VAL_STRING && ret.v.str) {
        for (i = 0; i < 64; i++) CHECK(ret.v.str[i] == 'B');
    }
    be_value_release(&ret);
    free(big);
}

/* ------------------------------------------------------------------ */
/* timing / failure modes                                              */
/* ------------------------------------------------------------------ */

static void t_delayed(be_client *c) {
    be_value ret = be_value_void();
    int64_t t0 = mono_ms();
    int rc = be_client_call_timeout(c, FN_SLOW, NULL, 0, &ret, 5000);
    int64_t dt = mono_ms() - t0;
    CHECK_RC_IS(rc, 0);
    CHECK_U32(ret, 1);
    CHECK(dt >= 250);
    be_value_release(&ret);
}

static void t_timeout(be_client *c) {
    be_value ret = be_value_void();
    be_value args[1];
    int64_t t0 = mono_ms();
    int rc = be_client_call_timeout(c, FN_NO_REPLY, NULL, 0, &ret, 300);
    int64_t dt = mono_ms() - t0;

    CHECK_RC_IS(rc, BE_ERR_TIMEOUT);
    CHECK(dt >= 250 && dt < 3000);

    /* the connection must still be usable afterwards */
    args[0] = be_value_u32(1);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 2);
    be_value_release(&ret);
}

static void t_disconnect(be_client *c) {
    be_value ret = be_value_void();
    be_value args[1];
    int rc = be_client_call(c, FN_PARTIAL, NULL, 0, &ret);
    CHECK(rc < 0);
    CHECK(!be_client_is_connected(c));
    CHECK(be_client_fd(c) == -1);
    /* New semantics (T05 crash recovery): a later call drives one lazy
     * reconnect instead of failing forever; the server is still listening, so
     * it must recover and succeed. */
    args[0] = be_value_u32(20);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 21);
    CHECK(be_client_is_connected(c));
    be_value_release(&ret);
}

static void t_reconnect(be_client *c) {
    be_value ret = be_value_void();
    be_value args[1];

    args[0] = be_value_u32(10);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 11);

    /* the server closes this connection after answering */
    ret = be_value_void();
    CHECK_RC_IS(be_client_call(c, FN_CLOSE_AFTER, NULL, 0, &ret), 0);
    /* wait for the reader to observe EOF */
    {
        int i;
        for (i = 0; i < 100 && be_client_is_connected(c); i++) usleep(10000);
    }
    CHECK(!be_client_is_connected(c));

    /* the Python side re-listens on the same path */
    CHECK_RC(be_client_connect(c));
    CHECK(be_client_is_connected(c));
    be_value_release(&ret);
    args[0] = be_value_u32(20);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 21);
    be_value_release(&ret);
}

static void t_version_mismatch(be_client *c) {
    /* A peer whose version is older/lower but <= BE_PROTOCOL_VERSION_MAX must
     * be warned about and served (INTERFACES.md 3.5), never dropped. */
    be_value ret = be_value_void();
    CHECK_RC_IS(be_client_call(c, FN_VERSION_OLD, NULL, 0, &ret), 0);
    CHECK_U32(ret, 5);
    CHECK(be_client_is_connected(c));
    be_value_release(&ret);
}

static void t_corrupt(be_client *c, uint32_t fn_id, int expect) {
    be_value ret = be_value_void();
    int rc = be_client_call(c, fn_id, NULL, 0, &ret);
    if (rc != expect)
        FAILF("corrupt fn 0x%04x -> %d (%s), expected %d (%s)", (unsigned)fn_id,
              rc, be_status_name(rc), expect, be_status_name(expect));
    CHECK(!be_client_is_connected(c));
}

/* ------------------------------------------------------------------ */
/* concurrency                                                         */
/* ------------------------------------------------------------------ */

typedef struct {
    be_client *c;
    int iters;
    int id;
    int errors;
} worker_arg;

static void *worker(void *p) {
    worker_arg *w = (worker_arg *)p;
    int i;
    for (i = 0; i < w->iters; i++) {
        be_value args[1];
        be_value ret = be_value_void();
        uint32_t v = (uint32_t)(w->id * 1000000 + i);
        args[0] = be_value_u32(v);
        int rc = be_client_call(w->c, FN_ECHO_U32, args, 1, &ret);
        if (rc != 0) {
            w->errors++;
        } else if (ret.kind != BE_VAL_U32 || ret.v.u32 != v + 1) {
            w->errors++;
        }
        be_value_release(&ret);
    }
    return NULL;
}

static void t_concurrency(be_client *c, int threads, int iters) {
    pthread_t tids[64];
    worker_arg args[64];
    int i;
    int fds_before, fds_after;

    if (threads > 64) threads = 64;
    fds_before = count_fds();
    for (i = 0; i < threads; i++) {
        args[i].c = c;
        args[i].iters = iters;
        args[i].id = i + 1;
        args[i].errors = 0;
        if (pthread_create(&tids[i], NULL, worker, &args[i]) != 0) {
            FAILF("pthread_create(%d) failed", i);
            return;
        }
    }
    for (i = 0; i < threads; i++) pthread_join(tids[i], NULL);
    for (i = 0; i < threads; i++)
        if (args[i].errors)
            FAILF("worker %d had %d failed calls", i + 1, args[i].errors);

    fds_after = count_fds();
    printf("fd_before=%d fd_after=%d calls=%d\n", fds_before, fds_after,
           threads * iters);
    if (fds_before != fds_after)
        FAILF("fd leak: %d -> %d", fds_before, fds_after);
    CHECK(be_client_is_connected(c));
}

/* ------------------------------------------------------------------ */
/* callbacks (strong mock stands in for T04 when compiled in)          */
/* ------------------------------------------------------------------ */

#ifdef HARNESS_MOCK_CALLBACKS
static be_reentrancy_policy g_policy = BE_REENTRANCY_ALLOW;
static int g_cb_calls;
static int g_nested_calls;
static be_client *g_cb_client;
static int g_nested_failures;

void be_callbacks_set_reentrancy_policy(be_reentrancy_policy p) { g_policy = p; }
be_reentrancy_policy be_callbacks_reentrancy_policy(void) { return g_policy; }

/* Minimal stand-in for T03's be_generated_callback_invoke(): decode the args
 * (u64 token, u32 proto, u32 argc, values) and write a string result for the
 * protos this mock understands. */
int be_callbacks_handle_message(const be_msg_header *h, const uint8_t *payload,
                                size_t len, be_writer *reply) {
    be_reader r;
    uint64_t token = 0;
    uint32_t proto = 0, argc = 0, i;
    const char *text = NULL;

    g_cb_calls++;
    be_reader_init(&r, payload, len);
    if (be_reader_u64(&r, &token) != 0) return BE_ERR_DECODE;
    if (be_reader_u32(&r, &proto) != 0) return BE_ERR_DECODE;
    if (be_reader_u32(&r, &argc) != 0) return BE_ERR_DECODE;
    for (i = 0; i < argc; i++) {
        be_value v;
        if (be_reader_value(&r, &v) != 0) return BE_ERR_DECODE;
        if (v.kind == BE_VAL_STRING) {
            /* NUL-terminate for the assertion only */
            static char buf[64];
            uint32_t n = v.len < sizeof(buf) - 1 ? v.len : (uint32_t)sizeof(buf) - 1;
            memcpy(buf, v.v.str, n);
            buf[n] = '\0';
            text = buf;
        }
        be_value_release(&v);
    }
    (void)h;

    /* Do not reply (like most real callbacks): proves NO_REPLY handling. */
    if (proto == 0x00009999u) return BE_CALLBACK_NO_REPLY;

    /* Reentrant nested call from the reader thread (policy ALLOW). */
    if (proto == PROTO_NESTED_CB && g_cb_client) {
        be_value args[1];
        be_value ret = be_value_void();
        args[0] = be_value_u32(1000);
        if (be_client_call(g_cb_client, FN_ECHO_U32, args, 1, &ret) != 0 ||
            ret.kind != BE_VAL_U32 || ret.v.u32 != 1001)
            g_nested_failures++;
        else
            g_nested_calls++;
        be_value_release(&ret);
    }

    /* PlayerBufCallback-like string result.  The reader frames it as
     * CALLBACK_RESULT (token + status + one value). */
    if (reply) {
        const char *out = text ? text : "PONG";
        be_value v = be_value_str(out, (uint32_t)strlen(out));
        if (be_writer_value(reply, &v) != 0) return BE_ERR_ENCODE;
    }
    return BE_CALLBACK_REPLY;
}
#endif /* HARNESS_MOCK_CALLBACKS */

static void t_callback(be_client *c, int expect_weak_failure) {
    be_value args[1];
    be_value ret = be_value_void();
    int rc;

    args[0] = be_value_u64(0x1122334455667788ull);
    rc = be_client_call(c, FN_CALLBACK, args, 1, &ret);

    if (expect_weak_failure) {
        /* The weak be_callbacks_handle_message returns BE_ERR_CALLBACK, the
         * reader reports an ERROR upstream but the request still completes. */
        CHECK_RC_IS(rc, 0);
        CHECK_U32(ret, 7);
    } else {
        CHECK_RC_IS(rc, 0);
        CHECK_U32(ret, 7);
    }
    be_value_release(&ret);
}

#ifdef HARNESS_MOCK_CALLBACKS
static void t_nested(be_client *c) {
    be_value args[1];
    be_value ret = be_value_void();
    args[0] = be_value_u64(0xABCDEF0123456789ull);
    CHECK_RC_IS(be_client_call(c, FN_NESTED, args, 1, &ret), 0);
    CHECK_U32(ret, 8);
    CHECK(g_nested_calls == 1);
    CHECK(g_nested_failures == 0);
    be_value_release(&ret);
}
#endif

/* A client that was never explicitly connected must connect on first call
 * (one lazy attempt, see be_proxy_rt_ensure_connected). */
static void t_lazy(const char *sock) {
    be_client *c = be_client_create(sock);
    be_value args[1];
    be_value ret = be_value_void();

    if (!c) {
        FAILF("lazy: be_client_create failed");
        return;
    }
    CHECK(!be_client_is_connected(c));
    args[0] = be_value_u32(1);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 2);
    CHECK(be_client_is_connected(c));
    be_value_release(&ret);
    be_client_close(c);
    be_client_destroy(c);
}

/* ------------------------------------------------------------------ */
/* lifecycle mock (stands in for T05 when compiled in)                 */
/* ------------------------------------------------------------------ */

#ifdef HARNESS_MOCK_LIFECYCLE
static int g_ensure_calls;

static const char *env_nonempty(const char *name) {
    const char *v = getenv(name);
    return (v && *v) ? v : NULL;
}

/* One line per ensure() call so the Python driver can restart the server at
 * exactly the right moment. */
static void lifecycle_log_call(void) {
    const char *log = env_nonempty("BE_HARNESS_ENSURE_LOG");
    if (!log) return;
    FILE *f = fopen(log, "a");
    if (!f) return;
    fputs("ensure\n", f);
    fclose(f);
}

static int probe_unix_socket(const char *path) {
    struct sockaddr_un addr;
    size_t n = strlen(path);
    if (n == 0 || n >= sizeof(addr.sun_path)) return -1;
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, path, n);
    int rc = connect(fd, (struct sockaddr *)&addr, (socklen_t)sizeof(addr));
    close(fd);
    return rc;
}

/* T05 semantics: make the server for this path exist, then return 0.  Here we
 * just wait for the Python driver to (re)start it on the fixed path. */
int be_client_lifecycle_ensure(be_client *c) {
    const char *sock, *fail, *failfile;
    int i;

    g_ensure_calls++;
    lifecycle_log_call();

    fail = env_nonempty("BE_HARNESS_ENSURE_FAIL");
    if (fail && !strcmp(fail, "1")) return BE_ERR_NO_SERVER;
    /* Phase-driven failure: the driver creates this file when the server must
     * stay dead (cooldown / storm tests). */
    failfile = env_nonempty("BE_HARNESS_ENSURE_FAIL_FILE");
    if (failfile && access(failfile, F_OK) == 0) return BE_ERR_NO_SERVER;

    sock = env_nonempty("BE_HARNESS_SOCK");
    if (!sock) return BE_ERR_NO_SERVER;
    if (c) be_client_set_socket_path(c, sock); /* inside ensure: stays managed */

    for (i = 0; i < 1500; i++) { /* 15 s */
        if (probe_unix_socket(sock) == 0) return 0;
        usleep(10000);
    }
    return BE_ERR_NO_SERVER;
}

void be_client_lifecycle_shutdown(be_client *c) { (void)c; }

static int write_marker(const char *dir, const char *name) {
    char path[512];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    FILE *f = fopen(path, "w");
    if (!f) return -1;
    fputs("1\n", f);
    fclose(f);
    return 0;
}

static int wait_marker(const char *dir, const char *name, int timeout_ms) {
    char path[512];
    int i;
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    for (i = 0; i < timeout_ms / 10; i++) {
        if (access(path, F_OK) == 0) return 0;
        usleep(10000);
    }
    return -1;
}

/* Crash/restart regression (T05 bug report):
 *   connect+call -> server killed -> call fails -> next connect must call
 *   lifecycle_ensure() exactly once more and recover. */
static void t_lifecycle_crash(const char *phase_dir) {
    be_client *c = be_client_create(NULL); /* auto-discovered: lifecycle */
    be_value args[1];
    be_value ret = be_value_void();
    int i, rc;

    if (!c) {
        FAILF("lifecycle: be_client_create failed");
        return;
    }
    CHECK_RC(be_client_connect(c));
    if (g_ensure_calls != 1)
        FAILF("expected 1 ensure call after first connect, got %d", g_ensure_calls);

    args[0] = be_value_u32(1);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 2);
    be_value_release(&ret);

    if (write_marker(phase_dir, "p1") != 0) FAILF("cannot write p1 marker");

    /* The driver kills the server as soon as it sees p1. */
    if (wait_marker(phase_dir, "go", 20000) != 0)
        FAILF("driver never signalled go");

    for (i = 0; i < 300 && be_client_is_connected(c); i++) usleep(10000);
    CHECK(!be_client_is_connected(c));

    /* THE FIX UNDER TEST: a plain call (not an explicit connect) must drive the
     * reconnect and therefore T05's ensure(), which restarts the server. */
    args[0] = be_value_u32(2);
    rc = -1;
    {
        int64_t t0 = mono_ms();
        for (i = 0; i < 100; i++) { /* <= ~3 s */
            rc = be_client_call(c, FN_ECHO_U32, args, 1, &ret);
            if (rc == 0) break;
            usleep(30000);
        }
        printf("recover_ms=%lld\n", (long long)(mono_ms() - t0));
    }
    CHECK_RC_IS(rc, 0);
    CHECK_U32(ret, 3);
    be_value_release(&ret);
    CHECK(be_client_is_connected(c));
    if (g_ensure_calls != 2)
        FAILF("expected 2 ensure calls after the auto-reconnect, got %d",
              g_ensure_calls);

    /* A second reconnect while healthy must not spawn again. */
    be_client_close(c);
    CHECK_RC(be_client_connect(c));
    if (g_ensure_calls != 3)
        FAILF("close+connect should ask ensure once more, got %d", g_ensure_calls);

    printf("ensure_calls=%d\n", g_ensure_calls);
    be_client_destroy(c);
}

/* ensure() failure: BE_ERR_NO_SERVER immediately (no derived-path fallback,
 * which would burn BE_CONNECT_RETRIES x 100 ms), and the latch resets so the
 * next connect tries again. */
static void t_lifecycle_fail(void) {
    be_client *c = be_client_create(NULL);
    int64_t t0;
    int64_t d1, d2;
    int rc1, rc2;

    if (!c) {
        FAILF("lifecycle-fail: be_client_create failed");
        return;
    }
    t0 = mono_ms();
    rc1 = be_client_connect(c);
    d1 = mono_ms() - t0;
    t0 = mono_ms();
    rc2 = be_client_connect(c);
    d2 = mono_ms() - t0;

    CHECK_RC_IS(rc1, BE_ERR_NO_SERVER);
    CHECK_RC_IS(rc2, BE_ERR_NO_SERVER);
    if (g_ensure_calls != 2)
        FAILF("expected one ensure per connect (2), got %d", g_ensure_calls);
    if (d1 > 1500) FAILF("first connect took %lld ms (fallback path?)", (long long)d1);
    if (d2 > 1500) FAILF("second connect took %lld ms (latch not reset?)", (long long)d2);
    printf("ensure_calls=%d d1=%lld d2=%lld\n", g_ensure_calls, (long long)d1,
           (long long)d2);
    be_client_destroy(c);
}

/* An explicitly pinned socket path never consults lifecycle. */
static void t_lifecycle_explicit(const char *sock) {
    be_client *c = be_client_create(sock);
    be_value args[1];
    be_value ret = be_value_void();

    if (!c) {
        FAILF("lifecycle-explicit: be_client_create failed");
        return;
    }
    CHECK_RC(be_client_connect(c));
    args[0] = be_value_u32(3);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 4);
    be_value_release(&ret);
    if (g_ensure_calls != 0)
        FAILF("explicit path must not call ensure, got %d", g_ensure_calls);
    printf("ensure_calls=%d\n", g_ensure_calls);
    be_client_destroy(c);
}

/* Reconnect cooldown / spawn-storm regression:
 *   crash -> 1 failed reconnect attempt -> 100 calls inside the cooldown must
 *   return NOT_CONNECTED immediately without any spawn -> after the cooldown
 *   exactly one more attempt is made. */
#define HARNESS_RECONNECT_MIN_MS 1000u

static void t_reconnect_cooldown(const char *phase_dir) {
    be_client *c = be_client_create(NULL);
    be_value args[1];
    be_value ret = be_value_void();
    int i, rc;
    int64_t t0, burst_ms;
    int before;

    if (!c) {
        FAILF("reconnect-cooldown: be_client_create failed");
        return;
    }
    CHECK_RC(be_client_connect(c));
    args[0] = be_value_u32(1);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 2);
    be_value_release(&ret);
    if (g_ensure_calls != 1)
        FAILF("expected 1 ensure after connect, got %d", g_ensure_calls);

    if (write_marker(phase_dir, "k1") != 0) FAILF("cannot write k1 marker");
    if (wait_marker(phase_dir, "killed", 20000) != 0) {
        FAILF("driver never killed the server");
        be_client_destroy(c);
        return;
    }
    for (i = 0; i < 300 && be_client_is_connected(c); i++) usleep(10000);
    if (be_client_is_connected(c)) FAILF("reader did not notice the kill");

    /* First call after the crash: exactly one reconnect attempt.  The driver
     * made ensure() fail and keeps the server dead, so it reports NO_SERVER. */
    before = g_ensure_calls;
    rc = be_client_call(c, FN_ECHO_U32, args, 1, &ret);
    if (rc != BE_ERR_NO_SERVER)
        FAILF("post-crash call -> %d (%s), expected BE_ERR_NO_SERVER", rc,
              be_status_name(rc));
    if (g_ensure_calls != before + 1)
        FAILF("expected exactly 1 ensure attempt, got %d", g_ensure_calls - before);

    /* 100 calls inside the cooldown: fast NOT_CONNECTED, zero spawns. */
    before = g_ensure_calls;
    t0 = mono_ms();
    for (i = 0; i < 100; i++) {
        rc = be_client_call(c, FN_ECHO_U32, args, 1, &ret);
        if (rc != BE_ERR_NOT_CONNECTED)
            FAILF("burst call %d -> %d (%s), expected BE_ERR_NOT_CONNECTED", i, rc,
                  be_status_name(rc));
    }
    burst_ms = mono_ms() - t0;
    if (g_ensure_calls != before)
        FAILF("cooldown burst triggered %d spawn attempt(s)",
              g_ensure_calls - before);
    if (burst_ms > 500)
        FAILF("100 cooldown calls took %lld ms (should be immediate)",
              (long long)burst_ms);

    /* After the cooldown exactly one more attempt happens. */
    usleep((HARNESS_RECONNECT_MIN_MS + 300u) * 1000u);
    before = g_ensure_calls;
    rc = be_client_call(c, FN_ECHO_U32, args, 1, &ret);
    if (rc != BE_ERR_NO_SERVER)
        FAILF("post-cooldown call -> %d (%s), expected BE_ERR_NO_SERVER", rc,
              be_status_name(rc));
    if (g_ensure_calls != before + 1)
        FAILF("expected 1 ensure attempt after the cooldown, got %d",
              g_ensure_calls - before);

    printf("ensure_calls=%d burst_ms=%lld\n", g_ensure_calls, (long long)burst_ms);
    be_client_destroy(c);
}

/* Explicit socket path: a crash is recovered by retrying connect() only; the
 * lifecycle (and therefore spawn) is never consulted. */
static void t_reconnect_explicit(const char *sock, const char *phase_dir) {
    be_client *c = be_client_create(sock);
    be_value args[1];
    be_value ret = be_value_void();

    if (!c) {
        FAILF("reconnect-explicit: be_client_create failed");
        return;
    }
    CHECK_RC(be_client_connect(c));
    args[0] = be_value_u32(1);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 2);
    be_value_release(&ret);

    if (write_marker(phase_dir, "k1") != 0) FAILF("cannot write k1 marker");
    if (wait_marker(phase_dir, "killed", 20000) != 0) {
        FAILF("driver never killed the server");
        be_client_destroy(c);
        return;
    }
    {
        int i;
        for (i = 0; i < 300 && be_client_is_connected(c); i++) usleep(10000);
        if (be_client_is_connected(c)) FAILF("reader did not notice the kill");
    }

    /* The driver restarts a server shortly; the call's connect retry loop (or
     * one lazy reconnect) must find it without any lifecycle call. */
    args[0] = be_value_u32(5);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 6);
    be_value_release(&ret);
    if (g_ensure_calls != 0)
        FAILF("explicit path called lifecycle ensure %d time(s)", g_ensure_calls);
    printf("ensure_calls=0\n");
    be_client_destroy(c);
}
#endif /* HARNESS_MOCK_LIFECYCLE */

/* ------------------------------------------------------------------ */
/* fork()/zygote guard regression                                      */
/* ------------------------------------------------------------------ */

/* Simulates T05's atfork marker (the real one lives in proxy/lifecycle.c).
 * A strong definition here overrides T01's weak fallback, which lets the test
 * exercise the hook branch with a client created inside the child. */
static int g_sim_fork_child;
int be_lifecycle_is_fork_child(void) { return g_sim_fork_child; }

typedef struct fork_result {
    int rc_call;
    long long call_ms;
    int rc_connect;
    int fd_open_after_close;
    int rc_fresh_connect;
    int rc_fresh_call;
} fork_result;

static void t_fork_child(be_client *c, const char *sock) {
    be_value args[1];
    be_value ret = be_value_void();
    int pipefd[2];
    pid_t pid;
    int shared_fd;
    fork_result res;
    size_t got = 0;

    args[0] = be_value_u32(1);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 2);
    be_value_release(&ret);
    shared_fd = be_client_fd(c);
    CHECK(shared_fd >= 0);
    CHECK(pipe(pipefd) == 0);

    fflush(NULL);
    pid = fork();
    if (pid < 0) {
        FAILF("fork() failed: %s", strerror(errno));
        return;
    }
    if (pid == 0) {
        /* Child (zygote stand-in): no client locks, no stdio, no atexit. */
        be_value a[1];
        be_value r = be_value_void();
        be_client *fresh;
        int64_t t0;

        close(pipefd[0]);
        memset(&res, 0, sizeof(res));
        alarm(5); /* never hang the suite if something locks up */

        a[0] = be_value_u32(7);
        t0 = mono_ms();
        res.rc_call = be_client_call(c, FN_ECHO_U32, a, 1, &r);
        res.call_ms = (long long)(mono_ms() - t0);
        res.rc_connect = be_client_connect(c);
        be_client_close(c);
        res.fd_open_after_close = fcntl(shared_fd, F_GETFD) >= 0 ? 1 : 0;

        /* Same condition via the T05 hook, for a client created IN the child
         * (owner_pid matches, so only the hook can refuse). */
        g_sim_fork_child = 1;
        fresh = be_client_create(sock);
        if (fresh) {
            res.rc_fresh_connect = be_client_connect(fresh);
            res.rc_fresh_call = be_client_call(fresh, FN_ECHO_U32, a, 1, NULL);
            be_client_destroy(fresh);
        } else {
            res.rc_fresh_connect = res.rc_fresh_call = -999;
        }

        (void)!write(pipefd[1], &res, sizeof(res));
        _exit(0);
    }

    close(pipefd[1]);
    while (got < sizeof(res)) {
        ssize_t n = read(pipefd[0], (char *)&res + got, sizeof(res) - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    close(pipefd[0]);
    {
        int st = 0;
        waitpid(pid, &st, 0);
        CHECK(WIFEXITED(st) && WEXITSTATUS(st) == 0);
    }
    CHECK(got == sizeof(res));
    if (got == sizeof(res)) {
        CHECK_RC_IS(res.rc_call, BE_ERR_NOT_CONNECTED);
        if (res.call_ms >= 100)
            FAILF("fork-child be_client_call took %lld ms (expected <100)",
                  res.call_ms);
        CHECK_RC_IS(res.rc_connect, BE_ERR_NOT_CONNECTED);
        CHECK(res.fd_open_after_close == 1);
        CHECK_RC_IS(res.rc_fresh_connect, BE_ERR_NOT_CONNECTED);
        CHECK_RC_IS(res.rc_fresh_call, BE_ERR_NOT_CONNECTED);
    }

    /* The parent's stream must be untouched and still usable. */
    CHECK_RC_IS(be_client_ping(c, 2000), 0);
    CHECK(be_client_is_connected(c));
    args[0] = be_value_u32(11);
    CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
    CHECK_U32(ret, 12);
    be_value_release(&ret);
}

/* ------------------------------------------------------------------ */
/* control calls                                                       */
/* ------------------------------------------------------------------ */

static void t_control(be_client *c) {
    char *lib = NULL;
    int warning = -1;
    CHECK_RC(be_client_handshake(c, "8.11.2", "22.3.27", &lib, &warning));
    CHECK(lib != NULL);
    if (lib) {
        CHECK(!strcmp(lib, "fake-1.0"));
        free(lib);
    }
    CHECK(warning == 0);
    CHECK_RC_IS(be_client_ping(c, 2000), 0);
    CHECK_RC_IS(be_client_release_callback(c, 0x1234), 0);
    /* fire-and-forget must not confuse the next call */
    {
        be_value args[1];
        be_value ret = be_value_void();
        args[0] = be_value_u32(5);
        CHECK_RC_IS(be_client_call(c, FN_ECHO_U32, args, 1, &ret), 0);
        CHECK_U32(ret, 6);
        be_value_release(&ret);
    }
    CHECK(be_client_last_request_id(c) > 0);
    CHECK(be_client_timeout(c) == BE_DEFAULT_TIMEOUT_MS);
    be_client_set_timeout(c, 1234);
    CHECK(be_client_timeout(c) == 1234);
    be_client_set_timeout(c, 0);
    CHECK(be_client_timeout(c) == BE_DEFAULT_TIMEOUT_MS);
}

/* ------------------------------------------------------------------ */
/* trace                                                               */
/* ------------------------------------------------------------------ */

static void t_trace(be_client *c, const char *trace_path) {
    be_value args[3];
    be_value ret = be_value_void();
    static const uint8_t bin[] = {0x00, 0x01, 0xff, 0x10};

    CHECK_RC(be_trace_set_path(trace_path));
    CHECK(be_trace_enabled());
    args[0] = be_value_u32(0xDEADBEEF);
    args[1] = be_value_str("hi\0there", 8);
    args[2] = be_value_bytes(bin, sizeof(bin));
    CHECK_RC_IS(be_client_call(c, FN_MIXED, args, 3, &ret), 0);
    CHECK_U32(ret, 3);
    printf("request_id=%llu fn_id=%u\n",
           (unsigned long long)be_client_last_request_id(c), (unsigned)FN_MIXED);
    be_value_release(&ret);
    be_trace_set_path(NULL);
    CHECK(!be_trace_enabled());
}

/* ------------------------------------------------------------------ */
/* special registry                                                    */
/* ------------------------------------------------------------------ */

static int special_ok(be_value *args, uint32_t argc, be_value *ret, void *user) {
    (void)args;
    (void)argc;
    if (ret) *ret = be_value_u32((uint32_t)(uintptr_t)user);
    return 0;
}

static int special_fail(be_value *args, uint32_t argc, be_value *ret, void *user) {
    (void)args;
    (void)argc;
    (void)ret;
    (void)user;
    return BE_ERR_INTERNAL;
}

static int ctor_handler(be_value *args, uint32_t argc, be_value *ret, void *user) {
    (void)args;
    (void)argc;
    (void)user;
    if (ret) *ret = be_value_u32(0xC0DE);
    return 0;
}
BE_REGISTER_SPECIAL("browser_engine_t01_ctor", ctor_handler);

static void t_special(void) {
    be_value ret = be_value_void();
    size_t base = be_special_count();

    /* constructor registration from this translation unit is live already */
    CHECK(base >= 1);

    CHECK_RC_IS(be_register_special(NULL, special_ok, NULL), BE_ERR_BAD_VALUE);
    CHECK_RC_IS(be_register_special("browser_engine_t01_a", NULL, NULL),
                BE_ERR_BAD_VALUE);
    CHECK_RC_IS(be_register_special("browser_engine_t01_a", special_ok,
                                    (void *)(uintptr_t)0x11),
                0);
    CHECK(be_special_count() == base + 1);
    /* identical re-registration is idempotent */
    CHECK_RC_IS(be_register_special("browser_engine_t01_a", special_ok,
                                    (void *)(uintptr_t)0x11),
                0);
    CHECK(be_special_count() == base + 1);
    /* same name, different handler -> duplicate */
    CHECK_RC_IS(be_register_special("browser_engine_t01_a", special_fail, NULL),
                BE_ERR_DUPLICATE);

    /* id registration + id collision */
    CHECK_RC_IS(be_register_special_id(0x00AB0001u, "browser_engine_t01_b",
                                       special_ok, (void *)(uintptr_t)0x22),
                0);
    CHECK_RC_IS(be_register_special_id(0x00AB0001u, "browser_engine_t01_c",
                                       special_fail, NULL),
                BE_ERR_DUPLICATE);

    /* lookup by name */
    ret = be_value_void();
    CHECK(be_special_try_call(0, "browser_engine_t01_a", NULL, 0, &ret) == 1);
    CHECK_U32(ret, 0x11);

    /* lookup by fn_id (name deliberately wrong) */
    ret = be_value_void();
    CHECK(be_special_try_call(0x00AB0001u, "not_the_name", NULL, 0, &ret) == 1);
    CHECK_U32(ret, 0x22);

    /* unregistered name -> 0 */
    ret = be_value_void();
    CHECK(be_special_try_call(0, "browser_engine_t01_missing", NULL, 0, &ret) == 0);

    /* failing handler propagates its error */
    CHECK_RC_IS(be_register_special("browser_engine_t01_f", special_fail, NULL), 0);
    CHECK_RC_IS(be_special_try_call(0, "browser_engine_t01_f", NULL, 0, &ret),
                BE_ERR_INTERNAL);

    /* constructor-registered handler is callable */
    ret = be_value_void();
    CHECK(be_special_try_call(0, "browser_engine_t01_ctor", NULL, 0, &ret) == 1);
    CHECK_U32(ret, 0xC0DE);

    /* unregister semantics */
    CHECK_RC_IS(be_unregister_special("browser_engine_t01_a"), 0);
    CHECK_RC_IS(be_unregister_special("browser_engine_t01_a"), BE_ERR_NOT_FOUND);
    CHECK_RC_IS(be_unregister_special(NULL), BE_ERR_BAD_VALUE);
}

/* ------------------------------------------------------------------ */
/* main                                                                */
/* ------------------------------------------------------------------ */

static void usage(const char *argv0) {
    fprintf(stderr,
            "usage: %s SUBCOMMAND [ARGS]\n"
            "  roundtrip|inout|floats|maxsize|delayed|timeout|disconnect|"
            "reconnect|concurrency|callback|weakcb|nested|control|special|"
            "corrupt <sock>\n"
            "  concurrency <sock> <threads> <iters>\n"
            "  corrupt <sock> partial|magic|version|len\n"
            "  fork-child <sock>                (fork() child must fail fast)\n"
            "  trace <sock> <tracefile>\n"
            "  lifecycle <phase-dir>            (mock lifecycle, env BE_HARNESS_SOCK)\n"
            "  lifecycle-fail | lifecycle-explicit <sock>\n"
            "  reconnect-cooldown <phase-dir> | reconnect-explicit <sock> <phase-dir>\n",
            argv0);
}

int main(int argc, char **argv) {
    const char *cmd;
    be_client *c = NULL;

    if (argc < 2) {
        usage(argv[0]);
        return 2;
    }
    cmd = argv[1];

    if (!strcmp(cmd, "special")) {
        t_special();
        goto done;
    }
    if (!strcmp(cmd, "lazy")) {
        if (argc < 3) {
            usage(argv[0]);
            return 2;
        }
        t_lazy(argv[2]);
        goto done;
    }
    if (!strcmp(cmd, "lifecycle")) {
#ifdef HARNESS_MOCK_LIFECYCLE
        if (argc < 3) {
            usage(argv[0]);
            return 2;
        }
        t_lifecycle_crash(argv[2]);
#else
        FAILF("lifecycle requires -DHARNESS_MOCK_LIFECYCLE");
#endif
        goto done;
    }
    if (!strcmp(cmd, "lifecycle-fail")) {
#ifdef HARNESS_MOCK_LIFECYCLE
        t_lifecycle_fail();
#else
        FAILF("lifecycle-fail requires -DHARNESS_MOCK_LIFECYCLE");
#endif
        goto done;
    }
    if (!strcmp(cmd, "lifecycle-explicit")) {
#ifdef HARNESS_MOCK_LIFECYCLE
        if (argc < 3) {
            usage(argv[0]);
            return 2;
        }
        t_lifecycle_explicit(argv[2]);
#else
        FAILF("lifecycle-explicit requires -DHARNESS_MOCK_LIFECYCLE");
#endif
        goto done;
    }
    if (!strcmp(cmd, "reconnect-cooldown")) {
#ifdef HARNESS_MOCK_LIFECYCLE
        if (argc < 3) {
            usage(argv[0]);
            return 2;
        }
        t_reconnect_cooldown(argv[2]);
#else
        FAILF("reconnect-cooldown requires -DHARNESS_MOCK_LIFECYCLE");
#endif
        goto done;
    }
    if (!strcmp(cmd, "reconnect-explicit")) {
#ifdef HARNESS_MOCK_LIFECYCLE
        if (argc < 4) {
            usage(argv[0]);
            return 2;
        }
        t_reconnect_explicit(argv[2], argv[3]);
#else
        FAILF("reconnect-explicit requires -DHARNESS_MOCK_LIFECYCLE");
#endif
        goto done;
    }

    if (argc < 3) {
        usage(argv[0]);
        return 2;
    }
    c = open_client(argv[2]);
    if (!c) return 1;

    if (!strcmp(cmd, "roundtrip")) {
        t_roundtrip(c);
    } else if (!strcmp(cmd, "inout")) {
        t_inout(c);
    } else if (!strcmp(cmd, "floats")) {
        t_floats(c);
    } else if (!strcmp(cmd, "maxsize")) {
        t_maxsize(c);
    } else if (!strcmp(cmd, "delayed")) {
        t_delayed(c);
    } else if (!strcmp(cmd, "timeout")) {
        t_timeout(c);
    } else if (!strcmp(cmd, "disconnect")) {
        t_disconnect(c);
    } else if (!strcmp(cmd, "reconnect")) {
        t_reconnect(c);
    } else if (!strcmp(cmd, "concurrency")) {
        int threads = argc > 3 ? atoi(argv[3]) : 8;
        int iters = argc > 4 ? atoi(argv[4]) : 1000;
        t_concurrency(c, threads, iters);
    } else if (!strcmp(cmd, "callback")) {
        t_callback(c, 0);
    } else if (!strcmp(cmd, "weakcb")) {
        t_callback(c, 1);
    } else if (!strcmp(cmd, "nested")) {
#ifdef HARNESS_MOCK_CALLBACKS
        g_cb_client = c;
        t_nested(c);
#else
        FAILF("nested requires -DHARNESS_MOCK_CALLBACKS");
#endif
    } else if (!strcmp(cmd, "control")) {
        t_control(c);
    } else if (!strcmp(cmd, "mismatch")) {
        t_version_mismatch(c);
    } else if (!strcmp(cmd, "fork-child")) {
        t_fork_child(c, argv[2]);
    } else if (!strcmp(cmd, "corrupt")) {
        const char *what = argc > 3 ? argv[3] : "";
        if (!strcmp(what, "partial"))
            t_corrupt(c, FN_PARTIAL, BE_ERR_DISCONNECTED);
        else if (!strcmp(what, "magic"))
            t_corrupt(c, FN_BAD_MAGIC, BE_ERR_BAD_MAGIC);
        else if (!strcmp(what, "version"))
            t_corrupt(c, FN_BAD_VERSION, BE_ERR_VERSION);
        else if (!strcmp(what, "len"))
            t_corrupt(c, FN_BAD_LEN, BE_ERR_MSG_TOO_LARGE);
        else {
            usage(argv[0]);
            g_failures++;
        }
    } else if (!strcmp(cmd, "trace")) {
        if (argc < 4) {
            usage(argv[0]);
            return 2;
        }
        t_trace(c, argv[3]);
    } else {
        usage(argv[0]);
        g_failures++;
    }

done:
    close_client(c);
    /* Give the reader thread a moment to notice the close (it is joined by
     * be_client_close, so this is just for fd accounting fairness). */
    if (g_failures == 0) {
        printf("harness: PASS %s\n", cmd);
        return 0;
    }
    fprintf(stderr, "harness: FAIL %s (%d expectation(s))\n", cmd, g_failures);
    return 1;
}
