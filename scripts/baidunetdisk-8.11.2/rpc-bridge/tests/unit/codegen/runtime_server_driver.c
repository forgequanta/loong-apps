/*
 * tests/unit/codegen/runtime_server_driver.c -- T03 generated dispatcher.
 *
 * Linked with generated/server_dispatch.c + fake_server_runtime.c and run on
 * the host with -DBE_SERVER.  The dispatcher is pure C, so it can be executed
 * natively; this proves the dlsym pointer casts, arena NUL-termination,
 * callback token materialization, inout write-back and return encoding.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "common/values.h"
#include "server/runtime.h"
#include "server/callbacks.h"
#include "generated/fn_ids.h"
#include "generated/callbacks.h"

extern int be_test_lib_calls;
extern int be_test_trace_calls;
extern int be_test_special_calls;
extern int be_test_special_mode;
extern uint32_t be_test_special_value;
extern int be_test_token_calls;
extern int be_test_token_fail;
extern uint64_t be_test_last_token;
extern uint32_t be_test_last_proto;
extern int be_test_token_count;
extern uint64_t be_test_tokens[8];
extern uint32_t be_test_protos[8];
extern uint32_t be_test_rec_u32;
extern int64_t be_test_rec_i64;
extern char be_test_rec_str[256];
extern int be_test_rec_cb_count;
extern void *be_test_rec_cb[4];
extern uint32_t be_test_rec_count;
extern char be_test_rec_items[4][64];
extern int64_t be_test_inout_i64_out;
extern int be_test_call_info_calls;
extern char be_test_info_name[128];
extern char be_test_info_symbol[128];
extern int32_t be_test_info_status;
extern int32_t be_test_info_lib_status;

int be_dispatch_generated(uint32_t fn_id, be_value *args, uint32_t argc,
                          be_value *ret);
const char *be_generated_fn_name(uint32_t fn_id);
const char *be_generated_proto_name(uint32_t proto_id);
int be_generated_make_closure(uint64_t token, uint32_t proto_id, void *user,
                              void **out_fn);

static int g_failures;

#define CHECK(cond)                                                            \
    do {                                                                       \
        if (!(cond)) {                                                         \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);    \
            g_failures++;                                                      \
        }                                                                      \
    } while (0)

static void reset_records(void)
{
    be_test_lib_calls = 0;
    be_test_trace_calls = 0;
    be_test_special_calls = 0;
    be_test_special_mode = 0;
    be_test_special_value = 0u;
    be_test_token_calls = 0;
    be_test_token_fail = 0;
    be_test_last_token = 0u;
    be_test_last_proto = 0u;
    be_test_token_count = 0;
    memset(be_test_tokens, 0, sizeof(be_test_tokens));
    memset(be_test_protos, 0, sizeof(be_test_protos));
    be_test_rec_u32 = 0u;
    be_test_rec_i64 = 0;
    memset(be_test_rec_str, 0, sizeof(be_test_rec_str));
    be_test_rec_cb_count = 0;
    memset(be_test_rec_cb, 0, sizeof(be_test_rec_cb));
    be_test_rec_count = 0u;
    memset(be_test_rec_items, 0, sizeof(be_test_rec_items));
    be_test_inout_i64_out = 0;
    be_test_call_info_calls = 0;
    be_test_info_name[0] = '\0';
    be_test_info_symbol[0] = '\0';
    be_test_info_status = 0;
    be_test_info_lib_status = 0;
}

/* ------------------------------------------------------------------ */

static void test_action_message(void)
{
    /* deliberately NOT NUL-terminated: the server adapter must copy+NUL */
    char msg[2];
    be_value args[2];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    msg[0] = 'h';
    msg[1] = 'i';
    args[0] = be_value_u32(7u);
    args[1] = be_value_str(msg, 2u);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_ACTION_MESSAGE, args, 2u,
                               &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 0x1234u);
    CHECK(be_test_rec_u32 == 7u);
    CHECK(strcmp(be_test_rec_str, "hi") == 0);
    CHECK(be_test_lib_calls == 1);
    /* exactly one annotation for T02's single server-c line */
    CHECK(be_test_call_info_calls == 1);
    CHECK(strcmp(be_test_info_name, "browser_engine_action_message") == 0);
    CHECK(strcmp(be_test_info_symbol, "browser_engine_action_message") == 0);
    CHECK(be_test_info_status == 0);
    CHECK(be_test_info_lib_status == 0x1234);
    CHECK(be_test_trace_calls == 0); /* generated code emits no server-c line */
}

static void test_bad_argc(void)
{
    be_value args[1];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    args[0] = be_value_u32(1u);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_ACTION_MESSAGE, args, 1u,
                               &ret);
    CHECK(rc == BE_ERR_BAD_VALUE);
    CHECK(be_test_lib_calls == 0);
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == BE_ERR_BAD_VALUE);
    CHECK(be_test_info_lib_status == 0);
}

static void test_global_init_callbacks(void)
{
    be_value args[3];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    args[0] = be_value_u64(0xAAAAull);
    args[1] = be_value_u64(0xBBBBull);
    args[2] = be_value_str("exe|arg", 7u);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_GLOBAL_INIT, args, 3u,
                               &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 0x33u);
    CHECK(be_test_token_calls == 2);
    CHECK(be_test_tokens[0] == 0xAAAAull);
    CHECK(be_test_protos[0] == BE_PROTO_BROWSERENGINEINTERNALLOGCALLBACK);
    CHECK(be_test_tokens[1] == 0xBBBBull);
    CHECK(be_test_protos[1] == BE_PROTO_BROWSERENGINECOMMONEVENTCALLBACK);
    CHECK(be_test_rec_cb_count == 2);
    CHECK(be_test_rec_cb[0] != NULL);
    CHECK(be_test_rec_cb[1] != NULL);
    CHECK(strcmp(be_test_rec_str, "exe|arg") == 0);
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == 0);
    CHECK(be_test_info_lib_status == 0x33);
}

static void test_inout_i64(void)
{
    be_value args[2];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    be_test_inout_i64_out = 99;
    args[0] = be_value_i32(5);
    args[1] = be_value_inout_i64(0);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_MEDIA_GET_TOTAL_FRAMES,
                               args, 2u, &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 0x55u);
    CHECK(be_test_rec_i64 == 5);
    CHECK(args[1].kind == BE_VAL_I64);
    CHECK((args[1].flags & BE_VAL_F_INOUT) != 0u);
    CHECK(args[1].v.i64 == 99);
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == 0);
    CHECK(be_test_info_lib_status == 0x55);
}

static void test_free_str_return(void)
{
    be_value args[2];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    args[0] = be_value_i32(42);
    args[1] = be_value_inout_i32(0);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_GET_PARAM_BY_ID, args, 2u,
                               &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_FREE_STR);
    CHECK((ret.flags & BE_VAL_F_OWNED) != 0u); /* T02 must release it */
    CHECK(ret.v.str != NULL && strcmp(ret.v.str, "cfg-value") == 0);
    free((void *)ret.v.str);
    CHECK(args[1].kind == BE_VAL_I32 && args[1].v.i32 == 7);
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == 0);
}

static void test_plain_string_return(void)
{
    be_value ret = be_value_void();
    int rc;
    reset_records();
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_GET_VERSION, NULL, 0u, &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_STRING);
    CHECK((ret.flags & BE_VAL_F_OWNED) == 0u); /* borrowed: never free */
    CHECK(ret.v.str != NULL && strcmp(ret.v.str, "version-1.2.3") == 0);
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == 0);
}

static void test_string_array(void)
{
    char *items[3];
    be_value args[5];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    be_test_inout_i64_out = 123;
    items[0] = (char *)"a";
    items[1] = (char *)"b";
    items[2] = NULL;
    args[0] = be_value_str("dir", 3u);
    args[1] = be_value_string_array((const char *const *)items, 2u);
    args[2] = be_value_i32(2);
    args[3] = be_value_inout_i64(0);
    args[4] = be_value_u64(0xCCCCull);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_SHAREDIR_DIRSIZE, args, 5u,
                               &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 0x77u);
    CHECK(strcmp(be_test_rec_str, "dir") == 0);
    CHECK(be_test_rec_count == 2u);
    CHECK(strcmp(be_test_rec_items[0], "a") == 0);
    CHECK(strcmp(be_test_rec_items[1], "b") == 0);
    CHECK(args[3].v.i64 == 123);
    CHECK(be_test_last_token == 0xCCCCull);
    CHECK(be_test_last_proto == BE_PROTO_BROWSERENGINESHAREDIRDIRSIZECALLBACK);
    CHECK(be_test_rec_cb[2] != NULL);
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == 0);
    CHECK(be_test_info_lib_status == 0x77);
}

static void test_void_and_ptr(void)
{
    be_value args[2];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    args[0] = be_value_u64(0xDDDDull);
    args[1] = be_value_ptr(NULL);
    rc = be_dispatch_generated(
        BE_FN_BROWSER_ENGINE_VIDEO_IPC_SET_MESSAGE_CALLBACK, args, 2u, &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_VOID);
    CHECK(be_test_last_token == 0xDDDDull);
    CHECK(be_test_last_proto == BE_PROTO_BROWSERENGINEVIDEOIPCMESSAGECALLBACK);
    CHECK(be_test_rec_cb[3] != NULL);
    CHECK(be_test_rec_u32 == 0u); /* void* stayed NULL across the bridge */
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == 0);
}

static void test_missing_symbol_and_unknown(void)
{
    be_value ret = be_value_void();
    int rc;
    reset_records();
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_MINOS_LOGID, NULL, 0u, &ret);
    CHECK(rc == BE_ERR_LIB_SYMBOL);
    CHECK(ret.kind == BE_VAL_VOID);
    CHECK(be_test_lib_calls == 0);
    CHECK(be_test_call_info_calls == 1);
    CHECK(strcmp(be_test_info_name, "browser_engine_minos_logid") == 0);
    CHECK(be_test_info_status == BE_ERR_LIB_SYMBOL);

    reset_records();
    ret = be_value_void();
    rc = be_dispatch_generated(0xDEADBEEFu, NULL, 0u, &ret);
    CHECK(rc == BE_ERR_UNKNOWN_FN);
    CHECK(be_test_call_info_calls == 1);
    CHECK(be_test_info_status == BE_ERR_UNKNOWN_FN);
}

static void test_special_first(void)
{
    be_value args[2];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    be_test_special_mode = 1;
    be_test_special_value = 0xBEEFu;
    args[0] = be_value_u32(1u);
    args[1] = be_value_str("x", 1u);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_ACTION_MESSAGE, args, 2u,
                               &ret);
    CHECK(rc == 0);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 0xBEEFu);
    CHECK(be_test_lib_calls == 0); /* special replaced the library call */
    CHECK(be_test_special_calls > 0);
    CHECK(be_test_call_info_calls == 1);
    CHECK(strcmp(be_test_info_name, "browser_engine_action_message") == 0);
    CHECK(be_test_info_status == 0);
}

static void test_callback_token_failure(void)
{
    be_value args[3];
    be_value ret = be_value_void();
    int rc;
    reset_records();
    be_test_token_fail = 1;
    args[0] = be_value_u64(0xAAAAull);
    args[1] = be_value_u64(0xBBBBull);
    args[2] = be_value_str("exe", 3u);
    rc = be_dispatch_generated(BE_FN_BROWSER_ENGINE_GLOBAL_INIT, args, 3u,
                               &ret);
    CHECK(rc == BE_ERR_CALLBACK);
    CHECK(be_test_lib_calls == 0);
    CHECK(be_test_call_info_calls == 1);
    CHECK(strcmp(be_test_info_name, "browser_engine_global_init") == 0);
    CHECK(be_test_info_status == BE_ERR_CALLBACK);
    CHECK(be_test_info_lib_status == 0);
}

static void test_names_and_closure(void)
{
    void *fn = (void *)0x1;
    int rc;
    CHECK(be_generated_fn_name(BE_FN_BROWSER_ENGINE_ACTION_MESSAGE) != NULL);
    CHECK(strcmp(be_generated_fn_name(BE_FN_BROWSER_ENGINE_ACTION_MESSAGE),
                 "browser_engine_action_message") == 0);
    CHECK(be_generated_fn_name(0xDEADBEEFu) == NULL);
    CHECK(be_generated_proto_name(BE_PROTO_BROWSERENGINEPLAYERBUFCALLBACK) !=
          NULL);
    CHECK(strcmp(be_generated_proto_name(BE_PROTO_BROWSERENGINEPLAYERBUFCALLBACK),
                 "browserEnginePlayerBufCallback") == 0);
    CHECK(be_generated_proto_name(0xDEADBEEFu) == NULL);
    rc = be_generated_make_closure(1u, BE_PROTO_BROWSERENGINEPLAYERBUFCALLBACK,
                                   NULL, &fn);
    CHECK(rc == BE_ERR_UNSUPPORTED);
    CHECK(fn == NULL);
}

int main(void)
{
    test_action_message();
    test_bad_argc();
    test_global_init_callbacks();
    test_inout_i64();
    test_free_str_return();
    test_plain_string_return();
    test_string_array();
    test_void_and_ptr();
    test_missing_symbol_and_unknown();
    test_special_first();
    test_names_and_closure();
    test_callback_token_failure();

    if (g_failures) {
        fprintf(stderr, "runtime_server_driver: %d failure(s)\n", g_failures);
        return 1;
    }
    printf("runtime_server_driver: ok\n");
    return 0;
}
