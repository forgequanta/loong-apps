/*
 * tests/unit/codegen/runtime_proxy_driver.c -- T03 generated proxy behaviour.
 *
 * Linked together with generated/proxy_exports.c and fake_proxy_runtime.c
 * (see test_runtime_proxy.sh).  Runs on the host natively (loongarch64), so it
 * proves the generated code really encodes/decodes the documented values and
 * consults the special registry before the transport.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/runtime.h"
#include "proxy/callbacks.h"
#include "generated/fn_ids.h"
#include "generated/callbacks.h"

/* knobs exported by fake_proxy_runtime.c */
extern int be_test_client_calls;
extern int be_test_client_status;
extern int be_test_special_calls;
extern int be_test_special_mode;
extern uint32_t be_test_special_value;
extern int be_test_release_count;
extern int be_test_trace_calls;
extern uint32_t be_test_last_fn_id;
extern uint32_t be_test_last_argc;
extern be_value be_test_last_args[16];
extern int be_test_ret_kind;
extern uint32_t be_test_ret_u32;
extern uint64_t be_test_ret_u64;
extern const char *be_test_ret_string;
extern char *be_test_ret_free_string;
extern int64_t be_test_inout_out;
extern uint64_t be_test_cb_token;
extern uint32_t be_test_cb_proto;
extern uintptr_t be_test_cb_fn;

/* generated exports under test (signatures are the api.json contract) */
uint32_t browser_engine_action_message(uint32_t, const char *);
const char *browser_engine_get_version(void);
char *browser_engine_get_param_by_id(int32_t, int32_t *);
uint32_t browser_engine_media_get_total_frames(int32_t, int64_t *);
uint32_t browser_engine_backup_get_flow_status(
    be_cb_BROWSERENGINEGETBACKUPFLOWCALLBACK);
uint32_t browser_engine_sharedir_dirsize(
    const char *, char **, int32_t, int64_t *,
    be_cb_BROWSERENGINESHAREDIRDIRSIZECALLBACK);
void browser_engine_video_ipc_set_message_callback(
    be_cb_BROWSERENGINEVIDEOIPCMESSAGECALLBACK, void *);
int32_t browser_engine_seston_register_drag_monitor(int64_t, void *, void *);

int be_generated_callback_invoke(uint32_t proto_id, void *fn, be_reader *r,
                                 be_writer *w, void *user);

static int g_failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static void reset_knobs(void)
{
    be_test_client_status = 0;
    be_test_special_mode = 0;
    be_test_special_value = 0u;
    be_test_last_fn_id = 0u;
    be_test_last_argc = 0u;
    memset(be_test_last_args, 0, sizeof(be_test_last_args));
    be_test_ret_kind = BE_VAL_VOID;
    be_test_ret_u32 = 0u;
    be_test_ret_u64 = 0u;
    be_test_ret_string = NULL;
    be_test_ret_free_string = NULL;
    be_test_inout_out = 0;
    be_test_cb_token = 0u;
    be_test_cb_proto = 0u;
    be_test_cb_fn = 0u;
}

static void init_writer(be_writer *w, void *buf, size_t cap)
{
    w->buf = (uint8_t *)buf;
    w->cap = cap;
    w->len = 0u;
    w->err = 0;
}

static void init_reader(be_reader *r, const void *buf, size_t len)
{
    r->buf = (const uint8_t *)buf;
    r->len = len;
    r->off = 0u;
    r->err = 0;
}

static void cb_backup_flow(int64_t a0, int64_t a1)
{
    (void)a0;
    (void)a1;
}

static void cb_video_ipc(const char *a0, int32_t a1, void *a2)
{
    (void)a0;
    (void)a1;
    (void)a2;
}

static void cb_sharedir(int64_t a0, int32_t a1, const char *a2)
{
    (void)a0;
    (void)a1;
    (void)a2;
}

static char *dup_str(const char *s)
{
    size_t n = strlen(s) + 1u;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static int64_t g_cb_i64;
static uint32_t g_cb_u32;
static int32_t g_cb_i32;

static void cb_empty_trash(int64_t a0, uint32_t a1, int32_t a2)
{
    g_cb_i64 = a0;
    g_cb_u32 = a1;
    g_cb_i32 = a2;
}

static const char *cb_player_buf(int32_t a0, uint32_t a1, int32_t a2)
{
    g_cb_i32 = a0 + a2 + (int32_t)a1;
    return "player-buf";
}

static void *fn_ptr_as_void(const void *fn)
{
    void *out = NULL;
    memcpy(&out, &fn, sizeof(out) < sizeof(fn) ? sizeof(out) : sizeof(fn));
    return out;
}

/* ------------------------------------------------------------------ */

static void test_simple_call(void)
{
    uint32_t rc;
    reset_knobs();
    be_test_ret_kind = BE_VAL_U32;
    be_test_ret_u32 = 0xABCDu;
    rc = browser_engine_action_message(7u, "hi");
    CHECK(rc == 0xABCDu);
    CHECK(be_test_client_calls == 1);
    CHECK(be_test_last_fn_id == BE_FN_BROWSER_ENGINE_ACTION_MESSAGE);
    CHECK(be_test_last_argc == 2u);
    CHECK(be_test_last_args[0].kind == BE_VAL_U32);
    CHECK(be_test_last_args[0].v.u32 == 7u);
    CHECK(be_test_last_args[1].kind == BE_VAL_STRING);
    CHECK(be_test_last_args[1].len == 2u);
    CHECK(memcmp(be_test_last_args[1].v.str, "hi", 2u) == 0);
    CHECK(be_test_trace_calls > 0);
}

static void test_special_first(void)
{
    uint32_t rc;
    int before;
    reset_knobs();
    be_test_special_mode = 1;
    be_test_special_value = 0xFEEDu;
    be_test_ret_kind = BE_VAL_U32;
    be_test_ret_u32 = 0xFFFFu;
    before = be_test_client_calls;
    rc = browser_engine_action_message(1u, "x");
    CHECK(rc == 0xFEEDu);
    CHECK(be_test_client_calls == before); /* special won, transport unused */
    CHECK(be_test_special_calls > 0);
}

static void test_transport_failure(void)
{
    const char *s;
    char *p;
    reset_knobs();
    be_test_client_status = BE_ERR_DISCONNECTED;
    CHECK(browser_engine_action_message(1u, "x") ==
          BE_BROWSER_ERROR_UNAVAILABLE);

    s = browser_engine_get_version();
    CHECK(s != NULL);
    CHECK(strcmp(s, "") == 0); /* never NULL/wild on failure */

    p = browser_engine_get_param_by_id(1, NULL);
    CHECK(p == NULL);

    browser_engine_video_ipc_set_message_callback(cb_video_ipc, NULL);
}

static void test_plain_string_return(void)
{
    const char *s1;
    const char *s2;
    reset_knobs();
    be_test_ret_kind = BE_VAL_STRING;
    be_test_ret_string = "fake-version";
    s1 = browser_engine_get_version();
    CHECK(s1 != NULL);
    CHECK(strcmp(s1, "fake-version") == 0);
    s2 = browser_engine_get_version();
    CHECK(s2 != NULL);
    CHECK(strcmp(s2, "fake-version") == 0);
    CHECK(be_test_release_count == 0); /* borrowed strings are not freed */
}

static void test_free_str_return_and_inout(void)
{
    int32_t io = 0;
    char *p;
    reset_knobs();
    be_test_ret_kind = BE_VAL_FREE_STR;
    be_test_ret_free_string = dup_str("cfg-value");
    CHECK(be_test_ret_free_string != NULL);
    be_test_inout_out = 7;
    p = browser_engine_get_param_by_id(42, &io);
    CHECK(p != NULL);
    CHECK(strcmp(p, "cfg-value") == 0);
    free(p);
    CHECK(io == 7);
    CHECK(be_test_release_count == 1); /* owned wire copy released by adapter */
    CHECK(be_test_last_args[1].flags & BE_VAL_F_INOUT);
}

static void test_i64_inout(void)
{
    int64_t frames = 0;
    uint32_t rc;
    reset_knobs();
    be_test_ret_kind = BE_VAL_U32;
    be_test_ret_u32 = 0x55u;
    be_test_inout_out = 99;
    rc = browser_engine_media_get_total_frames(5, &frames);
    CHECK(rc == 0x55u);
    CHECK(frames == 99);
    CHECK(be_test_last_args[1].kind == BE_VAL_I64);
    CHECK(be_test_last_args[1].flags & BE_VAL_F_INOUT);
}

static void test_callback_token(void)
{
    uint32_t rc;
    uintptr_t want = 0u;
    void *fnp = fn_ptr_as_void((const void *)cb_backup_flow);
    memcpy(&want, &fnp, sizeof(fnp));
    reset_knobs();
    be_test_ret_kind = BE_VAL_U32;
    be_test_cb_token = 0x1122334455667788ull;
    rc = browser_engine_backup_get_flow_status(cb_backup_flow);
    CHECK(rc == 0u);
    CHECK(be_test_cb_proto == BE_PROTO_BROWSERENGINEGETBACKUPFLOWCALLBACK);
    CHECK(be_test_cb_fn == want);
    CHECK(be_test_last_args[0].kind == BE_VAL_U64);
    CHECK(be_test_last_args[0].v.u64 == 0x1122334455667788ull);
}

static void test_string_array_and_ptr(void)
{
    char *items[3];
    int64_t io = 0;
    reset_knobs();
    items[0] = (char *)"a";
    items[1] = (char *)"b";
    items[2] = NULL;
    be_test_ret_kind = BE_VAL_U32;
    be_test_cb_token = 42u;
    (void)browser_engine_sharedir_dirsize("dir", items, 2, &io, cb_sharedir);
    CHECK(be_test_last_args[1].kind == BE_VAL_STRING_ARRAY);
    CHECK(be_test_last_args[1].count == 2u);
    CHECK(be_test_last_args[1].v.str_array.items != NULL);
    CHECK(strcmp(be_test_last_args[1].v.str_array.items[0], "a") == 0);
    CHECK(strcmp(be_test_last_args[1].v.str_array.items[1], "b") == 0);

    reset_knobs();
    be_test_ret_kind = BE_VAL_I32;
    (void)browser_engine_seston_register_drag_monitor(1, (void *)0x1234,
                                                      (void *)0x5678);
    CHECK(be_test_last_args[1].kind == BE_VAL_PTR);
    CHECK(be_test_last_args[1].v.ptr == NULL); /* never cross-process */
    CHECK(be_test_last_args[2].kind == BE_VAL_PTR);
    CHECK(be_test_last_args[2].v.ptr == NULL);
}

static void test_callback_invoke(void)
{
    uint8_t buf[512];
    be_writer w;
    be_reader r;
    be_value v;
    int rc;

    /* void proto: BrowserEngineEmptyTrashClearCallback(i64,u32,i32) */
    g_cb_i64 = 0;
    g_cb_u32 = 0u;
    g_cb_i32 = 0;
    init_writer(&w, buf, sizeof(buf));
    v = be_value_i64(1234567890123ll);
    CHECK(be_writer_value(&w, &v) == 0);
    v = be_value_u32(77u);
    CHECK(be_writer_value(&w, &v) == 0);
    v = be_value_i32(-5);
    CHECK(be_writer_value(&w, &v) == 0);
    init_reader(&r, buf, w.len);
    rc = be_generated_callback_invoke(
        BE_PROTO_BROWSERENGINEEMPTYTRASHCLEARCALLBACK,
        fn_ptr_as_void((const void *)cb_empty_trash), &r, NULL, NULL);
    CHECK(rc == 0);
    CHECK(r.err == 0);
    CHECK(g_cb_i64 == 1234567890123ll);
    CHECK(g_cb_u32 == 77u);
    CHECK(g_cb_i32 == -5);

    /* string-returning proto: browserEnginePlayerBufCallback(i32,u32,i32) */
    init_writer(&w, buf, sizeof(buf));
    v = be_value_i32(2);
    CHECK(be_writer_value(&w, &v) == 0);
    v = be_value_u32(3u);
    CHECK(be_writer_value(&w, &v) == 0);
    v = be_value_i32(4);
    CHECK(be_writer_value(&w, &v) == 0);
    init_reader(&r, buf, w.len);
    {
        uint8_t outbuf[128];
        be_writer out;
        init_writer(&out, outbuf, sizeof(outbuf));
        rc = be_generated_callback_invoke(
            BE_PROTO_BROWSERENGINEPLAYERBUFCALLBACK,
            fn_ptr_as_void((const void *)cb_player_buf), &r, &out, NULL);
        CHECK(rc == 1);
        CHECK(out.len >= 12u);
        CHECK(outbuf[0] == BE_VAL_STRING);
        {
            uint32_t len = 0u;
            memcpy(&len, outbuf + 8, 4u);
            CHECK(len == (uint32_t)strlen("player-buf"));
            CHECK(memcmp(outbuf + 12, "player-buf", len) == 0);
        }
    }

    /* unknown proto fails closed */
    init_reader(&r, buf, 0u);
    rc = be_generated_callback_invoke(0xDEADBEEFu,
                                      fn_ptr_as_void((const void *)cb_empty_trash),
                                      &r, NULL, NULL);
    CHECK(rc == BE_ERR_NOT_FOUND);
}

int main(void)
{
    test_simple_call();
    test_special_first();
    test_transport_failure();
    test_plain_string_return();
    test_free_str_return_and_inout();
    test_i64_inout();
    test_callback_token();
    test_string_array_and_ptr();
    test_callback_invoke();

    if (g_failures) {
        fprintf(stderr, "runtime_proxy_driver: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("runtime_proxy_driver: ok\n");
    return 0;
}
