/*
 * tests/unit/server_runtime/test_annotation_t02.c -- T02 annotation fallback.
 *
 * Links the real server/library.c + server/values.c with a *strong* mock
 * generated dispatcher.  The dispatcher annotates via
 * be_server_call_info_set("mock_fn", "mock_symbol", 0, 7) and returns success;
 * be_lib_call() must NOT clobber that annotation (which would make the single
 * server-c line lose symbol/lib_status).  A second id does not annotate, so
 * be_lib_call() must supply the fallback name and clear symbol/lib_status.
 */

#include "server/runtime.h"
#include "server/special.h"

#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern void be_t02_set_auto_init(int enabled);
extern void be_server_call_info_set(const char *name, const char *symbol,
                                    int32_t status, int32_t lib_status);
extern const char *be_server_call_info_name(void);
extern const char *be_server_call_info_symbol(void);
extern int32_t be_server_call_info_lib_status(void);
extern int be_server_call_info_annotated(void);

#define FN_ANNOTATED 0x1001u
#define FN_PLAIN 0x1002u
#define FN_SPECIAL 0x2001u

const char *be_generated_fn_name(uint32_t fn_id) {
    switch (fn_id) {
    case FN_ANNOTATED:
    case FN_PLAIN:
        return "mock_fn";
    default:
        return NULL;
    }
}

int be_dispatch_generated(uint32_t fn_id, be_value *args, uint32_t argc,
                          be_value *ret) {
    (void)args;
    (void)argc;
    if (fn_id == FN_ANNOTATED) {
        be_server_call_info_set("mock_fn", "mock_symbol", 0, 7);
        if (ret) *ret = be_value_u32(42u);
        return 0;
    }
    if (fn_id == FN_PLAIN) {
        if (ret) *ret = be_value_u32(43u);
        return 0;
    }
    if (ret) *ret = be_value_void();
    return BE_ERR_UNKNOWN_FN;
}

static int special_handler(be_value *args, uint32_t argc, be_value *ret,
                           void *user) {
    (void)args;
    (void)argc;
    (void)user;
    be_server_call_info_set("mock_special", "special_symbol", 0, 9);
    *ret = be_value_u32(44u);
    return 0;
}

static int g_fail;
#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        if (!(cond)) {                                                         \
            g_fail++;                                                          \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
        }                                                                      \
    } while (0)

int main(void) {
    be_value args[1];
    be_value ret;
    int rc;

    /* No real library is opened: disable the lazy init trigger. */
    be_t02_set_auto_init(0);

    rc = be_register_special_id(FN_SPECIAL, "mock_special", special_handler,
                                NULL);
    CHECK(rc == 0, "register special: %d", rc);

    /* dispatcher annotated: preserve symbol + lib_status */
    args[0] = be_value_u32(1u);
    rc = be_lib_call(FN_ANNOTATED, args, 1, &ret);
    CHECK(rc == 0, "annotated call rc=%d", rc);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 42u, "annotated ret");
    CHECK(be_server_call_info_annotated(), "annotation flag not set");
    CHECK(be_server_call_info_name() &&
              !strcmp(be_server_call_info_name(), "mock_fn"),
          "name=%s", be_server_call_info_name() ? be_server_call_info_name() : "(null)");
    CHECK(be_server_call_info_symbol() &&
              !strcmp(be_server_call_info_symbol(), "mock_symbol"),
          "symbol=%s",
          be_server_call_info_symbol() ? be_server_call_info_symbol() : "(null)");
    CHECK(be_server_call_info_lib_status() == 7,
          "lib_status=%d", be_server_call_info_lib_status());

    /* dispatcher did not annotate: be_lib_call supplies the fallback */
    args[0] = be_value_u32(2u);
    rc = be_lib_call(FN_PLAIN, args, 1, &ret);
    CHECK(rc == 0, "plain call rc=%d", rc);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 43u, "plain ret");
    CHECK(be_server_call_info_name() &&
              !strcmp(be_server_call_info_name(), "mock_fn"),
          "fallback name");
    CHECK(be_server_call_info_symbol() == NULL, "fallback symbol");
    CHECK(be_server_call_info_lib_status() == 0, "fallback lib_status");

    /* special handler annotated itself: also preserved */
    args[0] = be_value_u32(3u);
    rc = be_lib_call(FN_SPECIAL, args, 1, &ret);
    CHECK(rc == 0, "special call rc=%d", rc);
    CHECK(ret.kind == BE_VAL_U32 && ret.v.u32 == 44u, "special ret");
    CHECK(be_server_call_info_name() &&
              !strcmp(be_server_call_info_name(), "mock_special"),
          "special name");
    CHECK(be_server_call_info_symbol() &&
              !strcmp(be_server_call_info_symbol(), "special_symbol"),
          "special symbol");
    CHECK(be_server_call_info_lib_status() == 9, "special lib_status");

    if (g_fail) {
        fprintf(stderr, "%d annotation checks failed\n", g_fail);
        return 1;
    }
    printf("ok: annotation fallback preserved symbol/lib_status\n");
    return 0;
}
