/*
 * tests/mock/mock_t02_lib.c -- T02 mock of the x86_64 libbrowserengine ABI.
 *
 * Built by tests/unit/server_runtime/test_mock_runtime.py with
 *   zig cc -target x86_64-linux-gnu.2.28 -shared -fPIC
 * and loaded by build/T02/be-server through BE_LIB_PATH.  It deliberately
 * mimics the handful of real entry points T02 owns plus the mock_* functions
 * dispatched by the T02-only test dispatcher (BE_SERVER_TEST_DISPATCH=1).
 *
 * The file name carries the task id, as required by INTERFACES.md section 1
 * (tests/mock/mock_<taskid>_*.c); the task book's "mock_lib.c" is the same
 * artefact.
 */

#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef void (*mock_log_cb)(uint32_t level, const char *message);
typedef void (*mock_event_cb)(int32_t type, const char *message, int32_t code);

static mock_log_cb g_log_cb;
static mock_event_cb g_event_cb;
static uint32_t g_init_count;
static char g_cmdline[4096];
static char g_echo_buf[4096];

const char *browser_engine_get_version(void) { return "mock-1.0.0"; }

uint32_t browser_engine_global_init(mock_log_cb log_cb, mock_event_cb event_cb,
                                    const char *cmdline) {
    g_init_count++;
    g_log_cb = log_cb;
    g_event_cb = event_cb;
    snprintf(g_cmdline, sizeof(g_cmdline), "%s", cmdline ? cmdline : "");
    if (log_cb) log_cb(1u, "mock global_init");
    if (event_cb) event_cb(58, "{\"status\":\"0\",\"text\":\"mock\"}", 37);
    return 0u;
}

char *browser_engine_get_param_by_id(int32_t id, int32_t *out) {
    char *s;
    if (out) *out = id + 100;
    s = (char *)malloc(64u);
    if (!s) return NULL;
    snprintf(s, 64u, "mock-param-%d", (int)id);
    return s;
}

uint32_t browser_engine_set_config(uint32_t key, const char *value) {
    (void)value;
    /* 0 for the "global" key, 7 for everything else: mirrors the real
     * library's observed behaviour closely enough for routing tests. */
    return key == 0u ? 0u : 7u;
}

uint32_t browser_engine_load_local_login_info(void) { return 8u; }

uint32_t browser_engine_set_login_state(const char *state) {
    (void)state;
    return 7u;
}

uint32_t browser_engine_clear_login_state(void) { return 0u; }

/* -- T02 test dispatcher targets ----------------------------------- */

uint32_t mock_add(uint32_t a, uint32_t b) { return a + b; }

const char *mock_echo(const char *s) {
    snprintf(g_echo_buf, sizeof(g_echo_buf), "%s", s ? s : "");
    return g_echo_buf;
}

char *mock_freestr(uint32_t n) {
    char *s = (char *)malloc(64u);
    if (!s) return NULL;
    snprintf(s, 64u, "freestr:%u", (unsigned)n);
    return s;
}

uint32_t mock_inout(int32_t a, int32_t *out) {
    int32_t in = out ? *out : 0;
    if (out) *out = a * 2;
    return (uint32_t)(a + in);
}

uint32_t mock_trigger_callback(uint32_t n) {
    uint32_t i;
    for (i = 0; i < n; i++) {
        if (g_log_cb) g_log_cb(2u, "mock callback tick");
    }
    if (g_event_cb) g_event_cb(1, "{\"tick\":true}", 0);
    return n;
}

uint32_t mock_get_init_count(void) { return g_init_count; }

const char *mock_get_cmdline(void) { return g_cmdline; }

/* -- exit-interposition targets (worker threads, like library helpers) --- */

static void *mock_thread_exit(void *arg) {
    (void)arg;
    exit(0);
    return NULL;
}

static void *mock_thread_uexit(void *arg) {
    (void)arg;
    _exit(0);
    return NULL;
}

static void *mock_thread_abort(void *arg) {
    (void)arg;
    abort();
    return NULL;
}

/* which: 0=exit, 1=_exit, 2=abort.  The process is expected to die. */
uint32_t mock_exit_thread(uint32_t which) {
    pthread_t t;
    void *(*fn)(void *) = mock_thread_exit;
    if (which == 1u) fn = mock_thread_uexit;
    else if (which == 2u) fn = mock_thread_abort;
    if (pthread_create(&t, NULL, fn, NULL) != 0) return 1u;
    pthread_detach(t);
    return which;
}

/* Returns 1 when the server passed the exact forwarded cmdline. */
uint32_t mock_cmdline_matches(const char *expected) {
    return (expected && !strcmp(g_cmdline, expected)) ? 1u : 0u;
}
