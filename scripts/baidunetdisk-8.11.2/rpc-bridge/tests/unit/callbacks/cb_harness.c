/*
 * tests/unit/callbacks/cb_harness.c -- T04 proxy-side callback harness.
 *
 * Build with zig cc -target loongarch64-linux-gnu and link the production proxy
 * runtime, generated wrappers and proxy/callbacks.c.  Each mode drives one
 * scenario against a Python fake server (cb_proto.FakeServer) that sends real
 * CALLBACK frames.
 *
 * Printed lines are asserted by tests/unit/callbacks/test_proxy_*.py.
 */

#define _GNU_SOURCE 1

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/callbacks.h"
#include "proxy/runtime.h"

#define PROTO_MSG 0x310A1EE4u
#define PROTO_BUF 0x6075E4E2u
#define PROTO_UPDATE 0x72E87E0Eu
#define FN_ECHO 0x00007001u
#define FN_CB 0x0000700Cu

static be_client *g_client;
static volatile int g_cb_count;
static volatile int g_ok = 1;
static volatile int g_pump_stop;
static volatile int g_nested_rc;
static volatile int g_nested_value;
static volatile int g_expect_reentrant_error;
static volatile uint32_t g_last_token;
static volatile uint32_t g_last_proto;

static void fail(const char *what) {
    printf("FAIL %s\n", what);
    fflush(stdout);
    g_ok = 0;
}

static void cb_msg(int32_t a, int32_t b, int32_t c, int32_t d, const char *s) {
    g_cb_count++;
    if (a == 11 && b == 22 && c == 33 && d == 44 && s &&
        strcmp(s, "hello-proxy") == 0) {
        /* expected dispatch case */
    } else if (a >= 0 && a < 10000 && b == 1 && c == 2 && d == 3 && s &&
               strcmp(s, "spam") == 0) {
        /* high-frequency case */
    } else if (a == 1 && b == 2 && c == 3 && d == 4 && s &&
               strcmp(s, "outer") == 0) {
        /* reentrant / policy case: call back into the library from here */
        be_value arg = be_value_u32(0x55AAu);
        be_value ret = be_value_void();
        int rc = be_client_call(g_client, FN_ECHO, &arg, 1u, &ret);
        g_nested_rc = rc;
        g_nested_value = (int)be_value_as_u32(&ret);
        be_value_release(&ret);
        if (g_expect_reentrant_error && rc != BE_ERR_REENTRANT) {
            printf("FAIL expected BE_ERR_REENTRANT, got %d\n", rc);
            g_ok = 0;
        }
    } else if (a == 5 && b == 6 && c == 7 && d == 8 && s &&
               strcmp(s, "main") == 0) {
        /* MAIN-mode case */
    } else if (a == 77 && b == 78 && c == 79 && d == 80 && s &&
               strcmp(s, "from-worker") == 0) {
        /* worker-thread case */
    } else {
        printf("FAIL msg args %d,%d,%d,%d,%s\n", a, b, c, d, s ? s : "(null)");
        g_ok = 0;
    }
}

static const char *cb_buf(int32_t a, uint32_t b, int32_t c) {
    g_cb_count++;
    if (a != 7 || b != 9u || c != -2) {
        printf("FAIL buf args %d,%u,%d\n", a, b, c);
        g_ok = 0;
    }
    return "buf-ok";
}

static void cb_update(int32_t a, uint32_t b, int32_t c, int32_t d) {
    g_cb_count++;
    if (a != 55 || b != 9u || c != 8 || d != 7) {
        printf("FAIL update args %d,%u,%d,%d\n", a, b, c, d);
        g_ok = 0;
    }
}

static void *pump_thread(void *arg) {
    (void)arg;
    while (!g_pump_stop) {
        (void)be_callbacks_pump_main();
        usleep(1000);
    }
    return NULL;
}

static be_callback_token register_fn(void *fn, uint32_t proto) {
    be_callback_token token = 0;
    int rc = be_callbacks_register(fn, proto, &token);
    if (rc != 0 || token == 0) {
        printf("FAIL register rc=%d token=%llu\n", rc,
               (unsigned long long)token);
        g_ok = 0;
        return 0;
    }
    return token;
}

static void *fn_to_ptr(void (*fn)(void)) {
    void *p = NULL;
    _Static_assert(sizeof(p) == sizeof(fn), "function pointer size");
    memcpy(&p, &fn, sizeof(p));
    return p;
}

static int count_threads(void);

static int wait_thread_count(int expected) {
    int i;
    for (i = 0; i < 200; i++) {
        int n = count_threads();
        if (n == expected) return n;
        usleep(5000);
    }
    return count_threads();
}

static int count_dir_entries(const char *path) {
    DIR *d = opendir(path);
    struct dirent *e;
    int n = 0;
    if (!d) return -1;
    while ((e = readdir(d)) != NULL) {
        if (strcmp(e->d_name, ".") && strcmp(e->d_name, "..")) n++;
    }
    closedir(d);
    return n;
}

static int count_threads(void) {
    FILE *f = fopen("/proc/self/status", "r");
    char line[256];
    int n = -1;
    if (!f) return -1;
    while (fgets(line, sizeof(line), f)) {
        if (!strncmp(line, "Threads:", 8)) {
            n = atoi(line + 8);
            break;
        }
    }
    fclose(f);
    return n;
}

/* ------------------------------------------------------------------ */
/* pure registry tests                                                 */
/* ------------------------------------------------------------------ */

static void *race_thread(void *arg) {
    long id = (long)arg;
    int i;
    for (i = 0; i < 500; i++) {
        be_callback_token t1 = 0, t2 = 0;
        void *fn = (void *)(uintptr_t)(0x1000u + (uintptr_t)id);
        uint32_t proto = (uint32_t)(0x100u + (uint32_t)id);
        if (be_callbacks_register(fn, proto, &t1) != 0 || t1 == 0) {
            g_ok = 0;
            return NULL;
        }
        if (be_callbacks_register(fn, proto, &t2) != 0 || t2 != t1) {
            g_ok = 0;
            return NULL;
        }
        if (be_callbacks_unregister(t1) != 0) {
            g_ok = 0;
            return NULL;
        }
        if (be_callbacks_unregister(t1) != BE_ERR_NOT_FOUND) {
            g_ok = 0;
            return NULL;
        }
    }
    return NULL;
}

static int mode_tokens(void) {
    be_callback_token a = 0, b = 0, c = 0, d = 0;
    void *fn = fn_to_ptr((void (*)(void))cb_msg);

    be_callbacks_reset();
    {
        be_callback_token nul = 0xFFFFu;
        if (be_callbacks_register(NULL, PROTO_MSG, &nul) != BE_ERR_CALLBACK ||
            nul != BE_CALLBACK_TOKEN_INVALID)
            fail("NULL callback pointer must be rejected");
    }
    if (be_callbacks_register(fn, PROTO_MSG, &a) != 0 || a == 0)
        fail("register a");
    if (be_callbacks_register(fn, PROTO_MSG, &b) != 0 || b != a)
        fail("same (fn,proto) must reuse");
    if (be_callbacks_register(fn, PROTO_BUF, &c) != 0 || c == 0 || c == a)
        fail("different proto must get a new token");
    if (be_callbacks_count() != 2u) fail("count after two registrations");
    {
        void *got = NULL;
        uint32_t proto = 0;
        if (be_callbacks_lookup(a, &got, &proto) != 0 || got != fn ||
            proto != PROTO_MSG)
            fail("lookup a");
        if (be_callbacks_lookup(0, &got, &proto) != BE_ERR_NOT_FOUND)
            fail("token 0 must not resolve");
    }
    if (be_callbacks_unregister(a) != 0) fail("unregister a");
    if (be_callbacks_lookup(a, NULL, NULL) != BE_ERR_NOT_FOUND)
        fail("unregistered token must not resolve");
    /* Never reuse an unregistered token. */
    if (be_callbacks_register(fn, PROTO_MSG, &d) != 0 || d == 0 || d == a)
        fail("token reused after unregister");
    if (be_callbacks_unregister(c) != 0 || be_callbacks_unregister(d) != 0)
        fail("unregister c/d");
    {
        be_callback_token e = 0;
        if (be_callbacks_register(fn, PROTO_MSG, &e) != 0 || e == a || e == c ||
            e == d || e == 0)
            fail("generation counter");
        be_callbacks_unregister(e);
    }
    be_callbacks_reset();
    if (be_callbacks_count() != 0u) fail("reset count");
    {
        be_callback_token e = 0;
        if (be_callbacks_register(fn, PROTO_MSG, &e) != 0 || e == 0)
            fail("register after reset");
        be_callbacks_unregister(e);
    }
    {
        pthread_t th[8];
        long i;
        for (i = 0; i < 8; i++)
            pthread_create(&th[i], NULL, race_thread, (void *)i);
        for (i = 0; i < 8; i++) pthread_join(th[i], NULL);
    }
    if (be_callbacks_count() != 0u) fail("race left live tokens");
    printf("OK tokens ok=%d count=%zu\n", g_ok, be_callbacks_count());
    fflush(stdout);
    return g_ok ? 0 : 1;
}

/* ------------------------------------------------------------------ */
/* dispatch modes                                                      */
/* ------------------------------------------------------------------ */

static int run_dispatch(const char *mode, const char *sock) {
    be_callback_token token = 0;
    be_value arg;
    be_value ret = be_value_void();
    int rc;
    pthread_t pump;
    int fds_before, fds_after, th_before, th_after;

    fds_before = count_dir_entries("/proc/self/fd");
    th_before = count_threads();

    g_client = be_client_create(sock);
    if (!g_client) {
        printf("FAIL create client\n");
        return 1;
    }
    rc = be_client_connect(g_client);
    if (rc != 0) {
        printf("FAIL connect rc=%d\n", rc);
        return 1;
    }

    if (!strcmp(mode, "string"))
        token = register_fn(fn_to_ptr((void (*)(void))cb_buf), PROTO_BUF);
    else if (!strcmp(mode, "worker"))
        token = register_fn(fn_to_ptr((void (*)(void))cb_update), PROTO_UPDATE);
    else
        token = register_fn(fn_to_ptr((void (*)(void))cb_msg), PROTO_MSG);

    if (!strcmp(mode, "main")) be_callbacks_set_thread_mode(BE_CB_THREAD_MAIN);
    if (!strcmp(mode, "policy-error")) {
        g_expect_reentrant_error = 1;
        be_callbacks_set_reentrancy_policy(BE_REENTRANCY_ERROR);
    } else if (!strcmp(mode, "policy-queue")) {
        g_expect_reentrant_error = 1;
        be_callbacks_set_reentrancy_policy(BE_REENTRANCY_QUEUE);
    } else {
        be_callbacks_set_reentrancy_policy(BE_REENTRANCY_ALLOW);
    }
    if (!strcmp(mode, "main")) {
        pthread_create(&pump, NULL, pump_thread, NULL);
    }

    arg = be_value_u64(token);
    rc = be_client_call(g_client, FN_CB, &arg, 1u, &ret);
    if (rc != 0) {
        printf("FAIL call rc=%d\n", rc);
        g_ok = 0;
    }

    if (!strcmp(mode, "main")) {
        int i;
        for (i = 0; i < 2000 && g_cb_count == 0; i++) usleep(1000);
        g_pump_stop = 1;
        pthread_join(pump, NULL);
        be_callbacks_set_thread_mode(BE_CB_THREAD_INLINE);
    }

    if (!strcmp(mode, "dispatch")) {
        if (g_cb_count != 1) fail("dispatch callback count");
        if (be_value_as_u32(&ret) != 0x5A5Au) fail("dispatch response");
    } else if (!strcmp(mode, "string")) {
        if (g_cb_count != 1) fail("string callback count");
        if (be_value_as_u32(&ret) != 0x600Du) fail("string return mismatch");
    } else if (!strcmp(mode, "10k")) {
        if (g_cb_count != 10000) {
            printf("FAIL 10k callback count=%d\n", g_cb_count);
            g_ok = 0;
        }
        if (be_value_as_u32(&ret) != 10000u) fail("10k response");
    } else if (!strcmp(mode, "reentrant")) {
        if (g_cb_count != 1) fail("reentrant callback count");
        if (g_nested_rc != 0) fail("nested call failed");
        if (g_nested_value != 0x55AA) fail("nested call value");
        if (be_value_as_u32(&ret) != 0x1234u) fail("outer response");
    } else if (!strcmp(mode, "main")) {
        if (g_cb_count != 1) fail("main-mode callback count");
        if (be_value_as_u32(&ret) != 0xBEEFu) fail("main response");
    } else if (!strcmp(mode, "worker")) {
        if (g_cb_count != 1) fail("worker callback count");
        if (be_value_as_u32(&ret) != 0x77u) fail("worker response");
    } else if (!strcmp(mode, "unknown")) {
        if (g_cb_count != 0) fail("unknown token invoked a callback");
        if (be_value_as_u32(&ret) != 0xABCDu) fail("unknown response");
    } else if (!strcmp(mode, "policy-error") || !strcmp(mode, "policy-queue")) {
        if (g_cb_count != 1) fail("policy callback count");
        if (g_nested_rc != BE_ERR_REENTRANT) {
            printf("FAIL policy nested rc=%d\n", g_nested_rc);
            g_ok = 0;
        }
        if (be_value_as_u32(&ret) != 0x1234u) fail("policy outer response");
    } else if (!strcmp(mode, "decode")) {
        if (g_cb_count != 0) fail("decode failure invoked a callback");
        if (be_value_as_u32(&ret) != 0xFEEDu) fail("decode response");
    } else {
        printf("FAIL unknown harness mode %s\n", mode);
        g_ok = 0;
    }

    be_value_release(&ret);
    be_callbacks_reset();
    be_callbacks_set_reentrancy_policy(BE_REENTRANCY_ALLOW);
    be_client_destroy(g_client);

    fds_after = count_dir_entries("/proc/self/fd");
    th_after = wait_thread_count(th_before);
    if (fds_after != fds_before) {
        printf("FAIL fd leak: before=%d after=%d\n", fds_before, fds_after);
        g_ok = 0;
    }
    if (th_after != th_before) {
        printf("FAIL thread leak: before=%d after=%d\n", th_before, th_after);
        g_ok = 0;
    }
    printf("%s ok=%d callbacks=%d fds=%d->%d threads=%d->%d\n", mode, g_ok,
           g_cb_count, fds_before, fds_after, th_before, th_after);
    fflush(stdout);
    return g_ok ? 0 : 1;
}

int main(int argc, char **argv) {
    if (argc < 2) {
        fprintf(stderr, "usage: %s tokens|MODE SOCK\n", argv[0]);
        return 2;
    }
    if (!strcmp(argv[1], "tokens")) return mode_tokens();
    if (argc < 3) {
        fprintf(stderr, "usage: %s MODE SOCK\n", argv[0]);
        return 2;
    }
    return run_dispatch(argv[1], argv[2]);
}
