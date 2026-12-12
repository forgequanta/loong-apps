/*
 * tests/unit/adapters/test_proxy_adapters.c -- loong64 proxy adapter tests.
 *
 * Owner: T06.  Links the real proxy/values.c and generated/proxy_exports.c
 * against a fake runtime (fake_proxy_runtime.c) so every ownership path runs
 * for real, including the generated wrapper -> adapter boundary.
 *
 * Covered:
 *   - FreeStr: copy + single free; NULL/empty; 10k iterations (no growth)
 *   - plain string: thread-local cache, no free, 10k iterations, 4 threads
 *   - string[]: 0 / 1 / many, empty item, NULL-terminated scan, round-trip
 *   - void*: always NULL, debug token switch, generated call sites
 *   - inout: i32/u32/i64/bool/f64 request -> mutation -> response, bit exact
 *   - scalar ABI: f32 encoded as BE_VAL_F32 (never i64), bool as 1 byte
 *   - validate/release/bytes helpers
 */

#include "adapter_test.h"

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/values.h"
#include "generated/callbacks.h"
#include "proxy/adapters.h"

/* Wrappers under test (definitions live in generated/proxy_exports.c). */
extern const char *browser_engine_get_version(void);
extern char *browser_engine_get_cmdline(const char *arg0, int32_t *arg1);
extern char *browser_engine_get_setting(bool arg0, const char *arg1,
                                        const char *arg2, int32_t *arg3);
extern char *browser_engine_get_param_by_id(int32_t arg0, int32_t *arg1);
extern char *browser_engine_backup_append_dirs(const char *arg0, int32_t *arg1);
extern char *browser_engine_start_drag_download(const char *arg0, int32_t *arg1,
                                                int64_t *arg2);
extern uint32_t browser_engine_media_get_frame_rate(int32_t arg0, double *arg1);
extern uint32_t browser_engine_media_set_video_color_adjust(
    int32_t arg0, int32_t arg1, float arg2, float arg3, float arg4, float arg5);
extern uint32_t browser_engine_confirm_unusual_state(bool arg0, bool arg1);
extern uint32_t browser_engine_sharedir_dirsize(
    const char *arg0, char **arg1, int32_t arg2, int64_t *arg3,
    be_cb_BROWSERENGINESHAREDIRDIRSIZECALLBACK arg4);
extern int32_t browser_engine_seston_register_drag_monitor(int64_t arg0,
                                                           void *arg1,
                                                           void *arg2);
extern void browser_engine_video_ipc_set_message_callback(
    be_cb_BROWSERENGINEVIDEOIPCMESSAGECALLBACK arg0, void *arg1);
extern uint32_t browser_engine_backup_get_version_state(bool *arg0);
extern uint32_t browser_engine_get_extension_status(uint32_t arg0,
                                                    uint32_t *arg1);
extern uint32_t browser_engine_free(const char *arg0);

/* Internal helper exported by proxy/adapters.c (not in the frozen header). */
extern int be_adapter_free_str_owned(void *p);
extern size_t be_special_count(void);

/* ------------------------------------------------------------------ */

static be_value owned_string(be_value_kind kind, const char *text) {
    uint32_t n = (uint32_t)strlen(text);
    char *p = (char *)malloc((size_t)n + 1u);
    if (n) memcpy(p, text, n);
    p[n] = '\0';
    {
        be_value v = be_value_str(p, n);
        v.kind = (uint8_t)kind;
        v.flags |= BE_VAL_F_OWNED;
        return v;
    }
}

static void check_no_growth(long long blocks0, long long bytes0,
                            long long block_slack, long long byte_slack,
                            const char *what) {
    long long db = be_test_live_blocks() - blocks0;
    long long dy = be_test_live_bytes() - bytes0;
    if (db > block_slack || dy > byte_slack) {
        be_test_fail(__FILE__, __LINE__,
                     "%s: live blocks +%lld (slack %lld), bytes +%lld (slack "
                     "%lld)",
                     what, db, block_slack, dy, byte_slack);
    }
}

/* ------------------------------------------------------------------ */
/* FreeStr                                                             */
/* ------------------------------------------------------------------ */

static void test_take_free_str_basic(void) {
    be_value v;
    char *out;
    long long b0, y0;

    be_test_start("take_free_str basic");

    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();

    v = owned_string(BE_VAL_FREE_STR, "hello FreeStr");
    out = be_adapter_take_free_str(&v);
    BE_CHECK(out != NULL);
    BE_CHECK_EQ_STR("hello FreeStr", out);
    BE_CHECK_EQ_INT(BE_VAL_VOID, v.kind); /* reset: no double free */
    BE_CHECK(v.v.str == NULL);
    BE_CHECK(be_adapter_free_str_owned(out) == 1); /* owner-aware free */
    check_no_growth(b0, y0, 0, 0, "take_free_str");

    /* empty string */
    v = owned_string(BE_VAL_STRING, "");
    out = be_adapter_take_free_str(&v);
    BE_CHECK(out != NULL);
    BE_CHECK_EQ_INT(0, out[0]);
    BE_CHECK(be_adapter_free_str_owned(out) == 1);

    /* NULL value / wrong kind */
    BE_CHECK(be_adapter_take_free_str(NULL) == NULL);
    v = be_value_u32(1u);
    BE_CHECK(be_adapter_take_free_str(&v) == NULL);
    BE_CHECK_EQ_INT(BE_VAL_VOID, v.kind);

    /* null string pointer inside a string value */
    v = be_value_str(NULL, 0u);
    BE_CHECK(be_adapter_take_free_str(&v) == NULL);
    check_no_growth(b0, y0, 0, 0, "take_free_str edges");

    be_test_ok("take_free_str basic");
}

static void test_take_free_str_10k(void) {
    long long b0, y0;
    int i;

    be_test_start("take_free_str 10k");
    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();
    for (i = 0; i < 10000; i++) {
        char text[64];
        be_value v;
        char *out;
        snprintf(text, sizeof(text), "free-str-%d", i);
        v = owned_string(BE_VAL_FREE_STR, text);
        out = be_adapter_take_free_str(&v);
        if (!out || strcmp(out, text) != 0) {
            be_test_fail(__FILE__, __LINE__, "iteration %d content mismatch", i);
        }
        if (be_adapter_free_str_owned(out) != 1) {
            be_test_fail(__FILE__, __LINE__, "iteration %d: not tracked", i);
        }
    }
    check_no_growth(b0, y0, 0, 0, "take_free_str 10k");
    be_test_ok("take_free_str 10k");
}

/* ------------------------------------------------------------------ */
/* plain string                                                        */
/* ------------------------------------------------------------------ */

static void test_plain_string(void) {
    be_value v;
    const char *a;
    const char *b;
    long long b0, y0;

    be_test_start("plain string");

    v = owned_string(BE_VAL_STRING, "8.11.2");
    a = be_adapter_string(&v);
    BE_CHECK(a != NULL);
    BE_CHECK_EQ_STR("8.11.2", a);
    BE_CHECK_EQ_INT(BE_VAL_VOID, v.kind);

    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();

    /* Same length reuses the thread-local buffer -> no growth. */
    v = owned_string(BE_VAL_STRING, "8.11.3");
    b = be_adapter_string(&v);
    BE_CHECK_EQ_STR("8.11.3", b);
    BE_CHECK(be_test_live_blocks() == b0);
    BE_CHECK(be_test_live_bytes() == y0);
    check_no_growth(b0, y0, 0, 0, "plain string reuse");

    /* Null / non-string yields "" and still releases the decoded buffer. */
    v = be_value_str(NULL, 0u);
    BE_CHECK_EQ_STR("", be_adapter_string(&v));
    v = be_value_i32(3);
    BE_CHECK_EQ_STR("", be_adapter_string(&v));
    BE_CHECK(be_adapter_string(NULL) != NULL);
    check_no_growth(b0, y0, 0, 0, "plain string edges");

    be_test_ok("plain string");
}

static void test_plain_string_10k(void) {
    long long b0, y0;
    int i;
    const char *s = NULL;

    be_test_start("plain string 10k");
    s = browser_engine_get_version();
    (void)s;
    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();
    for (i = 0; i < 10000; i++) {
        const char *p = browser_engine_get_version();
        if (!p || strcmp(p, "plain-string:8.11.2") != 0) {
            be_test_fail(__FILE__, __LINE__, "get_version iteration %d", i);
        }
    }
    check_no_growth(b0, y0, 0, 0, "get_version 10k");
    be_test_ok("plain string 10k");
    (void)s;
}

/* ------------------------------------------------------------------ */
/* representative generated FreeStr wrappers                           */
/* ------------------------------------------------------------------ */

static void test_free_str_wrappers(void) {
    int32_t i32 = 11;
    int64_t i64 = 100;
    char *s;
    long long b0, y0;

    be_test_start("FreeStr wrappers");

    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();

    be_fake_mode = BE_FAKE_FREE_STR;

    s = browser_engine_get_cmdline("exe|arg", &i32);
    BE_CHECK(s != NULL);
    BE_CHECK(strncmp(s, "fs:", 3) == 0);
    BE_CHECK_EQ_INT(0, browser_engine_free(s));
    BE_CHECK_EQ_INT(18, i32); /* fake mutates i32 +7 */

    i32 = 3;
    s = browser_engine_get_setting(true, "a", "b", &i32);
    BE_CHECK(s != NULL);
    BE_CHECK_EQ_INT(0, browser_engine_free(s));
    BE_CHECK_EQ_INT(10, i32);
    BE_CHECK_EQ_INT(BE_VAL_BOOL, be_fake_last_args()[0].kind);
    BE_CHECK_EQ_INT(1, be_fake_last_args()[0].v.b); /* bool survived */

    i32 = -5;
    s = browser_engine_get_param_by_id(7, &i32);
    BE_CHECK(s != NULL);
    BE_CHECK_EQ_INT(0, browser_engine_free(s));
    BE_CHECK_EQ_INT(2, i32);

    i32 = 0;
    s = browser_engine_backup_append_dirs("dir", &i32);
    BE_CHECK(s != NULL);
    BE_CHECK_EQ_INT(0, browser_engine_free(s));
    BE_CHECK_EQ_INT(7, i32);

    i32 = 1;
    i64 = 100;
    s = browser_engine_start_drag_download("x", &i32, &i64);
    BE_CHECK(s != NULL);
    BE_CHECK_EQ_INT(0, browser_engine_free(s));
    BE_CHECK_EQ_INT(8, i32);
    BE_CHECK_EQ_INT(89, i64); /* fake mutates i64 -11 */

    check_no_growth(b0, y0, 0, 0, "FreeStr wrappers");
    be_test_ok("FreeStr wrappers");
}

/* ------------------------------------------------------------------ */
/* string arrays                                                       */
/* ------------------------------------------------------------------ */

static void test_string_arrays(void) {
    be_value v;
    be_writer w;
    uint8_t buf[4096];
    be_reader r;
    be_arena *arena;
    be_value out;
    const char *items3[] = {"alpha", "beta", "gamma"};

    be_test_start("string arrays");

    /* count 0, items NULL */
    v = be_adapter_string_array(NULL, 0u);
    BE_CHECK_EQ_INT(BE_VAL_STRING_ARRAY, v.kind);
    BE_CHECK_EQ_INT(0, v.count);

    /* count 0, non-NULL items */
    v = be_adapter_string_array(items3, 0u);
    BE_CHECK_EQ_INT(0, v.count);

    /* count 1 */
    v = be_adapter_string_array(items3, 1u);
    BE_CHECK_EQ_INT(1, v.count);
    BE_CHECK_EQ_STR("alpha", v.v.str_array.items[0]);

    /* many + empty item + long item, round-trip via the wire codec */
    {
        char *items[9];
        char longitem[513];
        char *empty = (char *)malloc(1);
        empty[0] = '\0';
        memset(longitem, 'L', sizeof(longitem) - 1u);
        longitem[sizeof(longitem) - 1u] = '\0';
        items[0] = (char *)"alpha";
        items[1] = empty;
        items[2] = (char *)"beta";
        items[3] = longitem;
        items[4] = (char *)"utf8-\xe4\xb8\xad\xe6\x96\x87";
        items[5] = (char *)"z";
        items[6] = (char *)"gamma";
        items[7] = (char *)"delta";
        items[8] = NULL;

        v = be_adapter_string_array((const char *const *)items, 8u);
        BE_CHECK_EQ_INT(8, v.count);

        be_writer_init(&w, buf, sizeof(buf));
        BE_CHECK(be_writer_value(&w, &v) == 0);
        BE_CHECK(be_writer_ok(&w));

        arena = be_arena_create(4096u);
        BE_CHECK(arena != NULL);
        be_reader_init(&r, buf, w.len);
        BE_CHECK(be_reader_value_ex(&r, &out, arena) == 0);
        BE_CHECK_EQ_INT(BE_VAL_STRING_ARRAY, out.kind);
        BE_CHECK_EQ_INT(8, out.count);
        BE_CHECK_EQ_STR("alpha", out.v.str_array.items[0]);
        BE_CHECK_EQ_STR("", out.v.str_array.items[1]);
        BE_CHECK_EQ_STR(longitem, out.v.str_array.items[3]);
        BE_CHECK_EQ_STR("utf8-\xe4\xb8\xad\xe6\x96\x87",
                        out.v.str_array.items[4]);
        be_value_release(&out);
        be_arena_destroy(arena);
        free(empty);
    }

    /* NULL terminator within the claimed count stops the scan (no over-read
     * past the NULL, no phantom count). */
    {
        const char *shortarr[3] = {"a", "b", NULL};
        v = be_adapter_string_array(shortarr, 3u);
        BE_CHECK_EQ_INT(2, v.count);
    }
    /* absurd count is refused without touching items[] */
    v = be_adapter_string_array(items3, 0xFFFFFFFFu);
    BE_CHECK_EQ_INT(0, v.count);

    /* generated wrapper: sharedir_dirsize(string, string[], count, i64*) */
    {
        char *arr[3];
        int64_t sum = 77;
        uint32_t rc;
        arr[0] = (char *)"alpha";
        arr[1] = (char *)"beta";
        arr[2] = (char *)"gamma";
        be_fake_mode = BE_FAKE_U32;
        rc = browser_engine_sharedir_dirsize("root", arr, 3, &sum,
                                             (be_cb_BROWSERENGINESHAREDIRDIRSIZECALLBACK)NULL);
        BE_CHECK(rc == (0xC0DE0000u | (be_fake_last_fn() & 0xFFFFu)));
        BE_CHECK_EQ_INT(BE_VAL_STRING_ARRAY, be_fake_last_args()[1].kind);
        BE_CHECK_EQ_INT(3, be_fake_last_args()[1].count);
        BE_CHECK_EQ_STR("gamma", be_fake_last_args()[1].v.str_array.items[2]);
        BE_CHECK_EQ_INT(BE_VAL_I64, be_fake_last_args()[3].kind);
        BE_CHECK_EQ_INT(77, be_fake_last_args()[3].v.i64);
        BE_CHECK_EQ_INT(66, sum); /* 77 - 11 */
    }

    be_test_ok("string arrays");
}

/* ------------------------------------------------------------------ */
/* void *                                                              */
/* ------------------------------------------------------------------ */

static void test_void_ptr(void) {
    be_value v;
    int32_t rc;

    be_test_start("void ptr");
    BE_CHECK(be_adapter_allow_void_ptr() == 0);
    BE_CHECK(be_adapter_void_ptr(NULL) == NULL);

    v = be_value_ptr((const void *)(uintptr_t)0x1234u);
    BE_CHECK(be_adapter_void_ptr(&v) == NULL);

    be_adapter_set_allow_void_ptr(1);
    BE_CHECK(be_adapter_void_ptr(&v) == (void *)(uintptr_t)0x1234u);
    {
        be_value u = be_value_u64(0xABCDFFFF00001234ull);
        BE_CHECK(be_adapter_void_ptr(&u) == (void *)(uintptr_t)0xABCDFFFF00001234ull);
    }
    be_adapter_set_allow_void_ptr(0);

    /* generated call sites: both ptr args transmitted as NULL */
    be_fake_mode = BE_FAKE_I32;
    rc = browser_engine_seston_register_drag_monitor(99, (void *)0x1,
                                                     (void *)0x2);
    (void)rc;
    BE_CHECK_EQ_INT(3, be_fake_last_argc());
    BE_CHECK_EQ_INT(BE_VAL_PTR, be_fake_last_args()[1].kind);
    BE_CHECK(be_fake_last_args()[1].v.ptr == NULL);
    BE_CHECK_EQ_INT(BE_VAL_PTR, be_fake_last_args()[2].kind);
    BE_CHECK(be_fake_last_args()[2].v.ptr == NULL);

    be_fake_mode = BE_FAKE_VOID;
    browser_engine_video_ipc_set_message_callback(
        (be_cb_BROWSERENGINEVIDEOIPCMESSAGECALLBACK)(uintptr_t)0x1,
        (void *)0x2);
    BE_CHECK_EQ_INT(BE_VAL_U64, be_fake_last_args()[0].kind); /* token */
    BE_CHECK_EQ_INT(BE_VAL_PTR, be_fake_last_args()[1].kind);
    BE_CHECK(be_fake_last_args()[1].v.ptr == NULL);

    be_test_ok("void ptr");
}

/* ------------------------------------------------------------------ */
/* inout matrix                                                        */
/* ------------------------------------------------------------------ */

static void test_inout_matrix(void) {
    be_value v;
    int32_t i32 = 0;
    uint32_t u32 = 0;
    int64_t i64 = 0;
    double d = 0.0;
    bool b = false;

    be_test_start("inout adapters");

    v = be_value_inout_i32(-123);
    BE_CHECK(be_adapter_inout_i32(&v, &i32) == 0);
    BE_CHECK_EQ_INT(-123, i32);
    BE_CHECK(be_adapter_inout_i32(&v, NULL) == BE_ERR_BAD_VALUE);

    v = be_value_inout_u32(0xFFFFFFFFu);
    BE_CHECK(be_adapter_inout_u32(&v, &u32) == 0);
    BE_CHECK(u32 == 0xFFFFFFFFu);

    v = be_value_inout_i64(INT64_MIN);
    BE_CHECK(be_adapter_inout_i64(&v, &i64) == 0);
    BE_CHECK(i64 == INT64_MIN);

    v = be_value_inout_bool(1);
    BE_CHECK(be_adapter_inout_bool(&v, &b) == 0);
    BE_CHECK(b == true);
    v = be_value_inout_bool(0);
    BE_CHECK(be_adapter_inout_bool(&v, &b) == 0);
    BE_CHECK(b == false);

    {
        const uint64_t bits = 0x3FF0000000000001ull;
        uint64_t got;
        memcpy(&d, &bits, 8);
        v = be_value_inout_f64(d);
        d = 0.0;
        BE_CHECK(be_adapter_inout_f64(&v, &d) == 0);
        memcpy(&got, &d, 8);
        BE_CHECK(got == bits);
    }

    /* wrong kind is rejected, caller's value untouched */
    i32 = 55;
    v = be_value_inout_u32(1u);
    BE_CHECK(be_adapter_inout_i32(&v, &i32) == BE_ERR_BAD_VALUE);
    BE_CHECK_EQ_INT(55, i32);

    /* bool must be exactly one byte: canaries on both sides survive */
    {
        struct {
            unsigned char pre;
            bool val;
            unsigned char post;
        } guard;
        guard.pre = 0x5A;
        guard.val = false;
        guard.post = 0xA5;
        v = be_value_inout_bool(1);
        BE_CHECK(be_adapter_inout_bool(&v, &guard.val) == 0);
        BE_CHECK(guard.val == true);
        BE_CHECK_EQ_INT(0x5A, guard.pre);
        BE_CHECK_EQ_INT(0xA5, guard.post);
        BE_CHECK_EQ_INT(1, (int)sizeof(bool)); /* C11 _Bool is 1 byte */
    }

    be_test_ok("inout adapters");
}

static void test_inout_wrappers(void) {
    int32_t i32;
    uint32_t u32;
    int64_t i64;
    double d;
    uint64_t got, expect;

    be_test_start("inout wrappers");

    be_fake_mode = BE_FAKE_FREE_STR;
    i32 = 11;
    {
        char *s = browser_engine_get_cmdline("x", &i32);
        BE_CHECK_EQ_INT(0, browser_engine_free(s));
    }
    BE_CHECK_EQ_INT(18, i32);

    be_fake_mode = BE_FAKE_U32;
    u32 = 5;
    (void)browser_engine_get_extension_status(1u, &u32);
    BE_CHECK(u32 == 14u);

    be_fake_mode = BE_FAKE_U32;
    i64 = 100;
    {
        char *s = browser_engine_start_drag_download("x", &i32, &i64);
        BE_CHECK_EQ_INT(0, browser_engine_free(s));
    }
    BE_CHECK_EQ_INT(89, i64);

    /* bool inout via generated wrapper, canary-checked */
    {
        struct {
            unsigned char pre;
            bool val;
            unsigned char post;
        } guard;
        guard.pre = 0x11;
        guard.val = true;
        guard.post = 0x22;
        (void)browser_engine_backup_get_version_state(&guard.val);
        BE_CHECK(guard.val == false);
        BE_CHECK_EQ_INT(0x11, guard.pre);
        BE_CHECK_EQ_INT(0x22, guard.post);
    }

    /* f64 inout: bit-exact request and response */
    expect = 0x3FF0000000000001ull;
    memcpy(&d, &expect, 8);
    (void)browser_engine_media_get_frame_rate(42, &d);
    expect ^= 0x0101010101010101ull;
    memcpy(&got, &d, 8);
    BE_CHECK(got == expect);

    be_test_ok("inout wrappers");
}

/* ------------------------------------------------------------------ */
/* scalar ABI                                                          */
/* ------------------------------------------------------------------ */

static void test_scalar_abi(void) {
    float f0 = 0.1f, f1, f2, f3;
    uint32_t b1, b2, b3;
    uint32_t rc;

    be_test_start("scalar ABI");

    /* Build the raw bit patterns without compiler constant folding. */
    {
        uint32_t bits = 0x80000000u; /* -0.0f */
        memcpy(&f1, &bits, 4);
    }
    {
        uint32_t bits = 0x7FC12345u; /* NaN with payload */
        memcpy(&f2, &bits, 4);
    }
    {
        uint32_t bits = 0x7F7FFFFFu; /* FLT_MAX */
        memcpy(&f3, &bits, 4);
    }

    be_fake_mode = BE_FAKE_U32;
    rc = browser_engine_media_set_video_color_adjust(7, -3, f0, f1, f2, f3);
    BE_CHECK(rc == (0xC0DE0000u | (be_fake_last_fn() & 0xFFFFu)));

    /* The wrapper must encode floats as BE_VAL_F32, never as i64/u64. */
    BE_CHECK_EQ_INT(BE_VAL_F32, be_fake_last_args()[2].kind);
    BE_CHECK_EQ_INT(BE_VAL_F32, be_fake_last_args()[3].kind);
    BE_CHECK_EQ_INT(BE_VAL_F32, be_fake_last_args()[4].kind);
    BE_CHECK_EQ_INT(BE_VAL_F32, be_fake_last_args()[5].kind);
    memcpy(&b1, &be_fake_last_args()[2].v.f32, 4);
    memcpy(&b2, &be_fake_last_args()[3].v.f32, 4);
    memcpy(&b3, &be_fake_last_args()[4].v.f32, 4);
    BE_CHECK(b1 == 0x3DCCCCCDu);
    BE_CHECK(b2 == 0x80000000u);
    BE_CHECK(b3 == 0x7FC12345u);
    memcpy(&b1, &be_fake_last_args()[5].v.f32, 4);
    BE_CHECK(b1 == 0x7F7FFFFFu);

    /* bool argument is a 1-byte BE_VAL_BOOL with 0/1 payload */
    be_fake_mode = BE_FAKE_U32;
    (void)browser_engine_confirm_unusual_state(true, false);
    BE_CHECK_EQ_INT(BE_VAL_BOOL, be_fake_last_args()[0].kind);
    BE_CHECK_EQ_INT(1, be_fake_last_args()[0].v.b);
    BE_CHECK_EQ_INT(BE_VAL_BOOL, be_fake_last_args()[1].kind);
    BE_CHECK_EQ_INT(0, be_fake_last_args()[1].v.b);

    be_test_ok("scalar ABI");
}

/* ------------------------------------------------------------------ */
/* browser_engine_free intercept                                       */
/* ------------------------------------------------------------------ */

static void test_free_intercept(void) {
    int32_t i32 = 0;
    unsigned calls0;
    char *p;
    long long b0, y0;

    be_test_start("browser_engine_free intercept");

    /* The constructor in proxy/adapters.c must have registered the handler. */
    BE_CHECK(be_special_count() > 0u);
    BE_CHECK(be_adapter_free_str_owned(NULL) == 0);

    be_fake_mode = BE_FAKE_FREE_STR;
    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();

    /* get_param_by_id -> tracked FreeStr copy -> free locally, no request. */
    p = browser_engine_get_param_by_id(9, &i32);
    BE_CHECK(p != NULL);
    calls0 = be_fake_calls;
    BE_CHECK_EQ_INT(0, browser_engine_free(p));
    BE_CHECK_EQ_INT(calls0, be_fake_calls);
    BE_CHECK_EQ_INT(0, (int)be_fake_free_fn_calls());
    check_no_growth(b0, y0, 0, 0, "free tracked pointer");

    /* Double free: second call sees an untracked pointer, returns 0. */
    BE_CHECK_EQ_INT(0, browser_engine_free(p));
    BE_CHECK_EQ_INT(calls0, be_fake_calls);

    /* NULL is safe. */
    BE_CHECK_EQ_INT(0, browser_engine_free(NULL));
    BE_CHECK_EQ_INT(calls0, be_fake_calls);

    /* Untracked stack buffer: not freed, contents intact, no request. */
    {
        char stackbuf[32];
        memcpy(stackbuf, "stack-buffer", 13);
        BE_CHECK_EQ_INT(0, browser_engine_free(stackbuf));
        BE_CHECK_EQ_STR("stack-buffer", stackbuf);
        BE_CHECK_EQ_INT(calls0, be_fake_calls);
    }

    /* Untracked plain-string cache from get_version: ignored, still usable. */
    {
        const char *v = browser_engine_get_version();
        unsigned c1 = be_fake_calls;
        BE_CHECK_EQ_INT(0, browser_engine_free(v));
        BE_CHECK_EQ_INT(c1, be_fake_calls);
        BE_CHECK_EQ_STR("plain-string:8.11.2", browser_engine_get_version());
    }

    /* Direct helper semantics: 1 for a tracked pointer, 0 afterwards. */
    {
        unsigned c2 = be_fake_calls;
        p = browser_engine_get_param_by_id(10, &i32);
        BE_CHECK(p != NULL);
        BE_CHECK(be_adapter_free_str_owned(p) == 1);
        BE_CHECK(be_adapter_free_str_owned(p) == 0);
        BE_CHECK_EQ_INT(0, (int)be_fake_free_fn_calls());
        BE_CHECK_EQ_INT(c2 + 1u, be_fake_calls); /* get_param only */
    }

    be_test_ok("browser_engine_free intercept");
}

static void test_free_intercept_10k(void) {
    long long b0, y0;
    unsigned calls0;
    int i;

    be_test_start("browser_engine_free 10k");
    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();
    calls0 = be_fake_calls;

    for (i = 0; i < 10000; i++) {
        int32_t i32 = i;
        char *p = browser_engine_get_param_by_id(i, &i32);
        if (!p) be_test_fail(__FILE__, __LINE__, "iteration %d: no string", i);
        if (browser_engine_free(p) != 0) {
            be_test_fail(__FILE__, __LINE__, "iteration %d: free rc != 0", i);
        }
    }

    BE_CHECK_EQ_INT(calls0 + 10000u, be_fake_calls); /* exactly the get_* calls */
    BE_CHECK_EQ_INT(0, (int)be_fake_free_fn_calls());  /* never forwarded */
    check_no_growth(b0, y0, 0, 0, "10k get_param+free");
    be_test_ok("browser_engine_free 10k");
}

/* ------------------------------------------------------------------ */
/* helper functions                                                    */
/* ------------------------------------------------------------------ */

static void test_helpers(void) {
    be_value args[4];
    uint8_t bytes[5] = {'a', 0, 'c', 'd', 'e'};
    uint32_t len = 0;
    const void *p;

    be_test_start("validate/bytes/release");

    BE_CHECK(be_adapter_validate_args(NULL, 0) == 0);
    BE_CHECK(be_adapter_validate_args(NULL, 1) == BE_ERR_BAD_VALUE);

    args[0] = be_value_i32(1);
    args[1] = be_value_u32(2);
    args[2] = be_value_str("x", 1);
    args[3] = be_value_bool(1);
    BE_CHECK(be_adapter_validate_args(args, 4) == 0);

    args[3] = be_value_bool(1);
    args[3].v.b = 2u; /* bypass normalization: invalid wire payload */
    BE_CHECK(be_adapter_validate_args(args, 4) == BE_ERR_BAD_VALUE);
    args[3] = be_value_str(NULL, 3);
    BE_CHECK(be_adapter_validate_args(args, 4) == BE_ERR_BAD_VALUE);
    args[3].kind = (uint8_t)200;
    BE_CHECK(be_adapter_validate_args(args, 4) == BE_ERR_BAD_VALUE);

    {
        be_value arr = be_value_string_array(NULL, 2);
        BE_CHECK(be_adapter_validate_args(&arr, 1) == BE_ERR_BAD_VALUE);
    }

    {
        be_value bv = be_value_bytes(bytes, sizeof(bytes));
        p = be_adapter_bytes(&bv, &len);
        BE_CHECK(p == bytes);
        BE_CHECK_EQ_INT(5, len);
        p = be_adapter_bytes(NULL, &len);
        BE_CHECK(p == NULL);
        BE_CHECK_EQ_INT(0, len);
        p = be_adapter_bytes(&bv, NULL);
        BE_CHECK(p == bytes);
    }

    {
        be_value v = owned_string(BE_VAL_STRING, "owned");
        be_adapter_release(&v);
        BE_CHECK_EQ_INT(BE_VAL_VOID, v.kind);
        be_adapter_release(NULL);
    }

    be_test_ok("validate/bytes/release");
}

/* ------------------------------------------------------------------ */
/* threads                                                             */
/* ------------------------------------------------------------------ */

static void *thread_main(void *arg) {
    long id = (long)arg;
    int i;
    int32_t n;
    for (i = 0; i < 2500; i++) {
        const char *s = browser_engine_get_version();
        if (!s || strcmp(s, "plain-string:8.11.2") != 0) return (void *)1;
        if ((i % 5) == 0) {
            char *p;
            n = (int32_t)(id + i);
            p = browser_engine_get_cmdline("thread", &n);
            if (!p || strncmp(p, "fs:", 3) != 0) return (void *)1;
            if (browser_engine_free(p) != 0) return (void *)1;
            if (n != (int32_t)(id + i) + 7) return (void *)1;
        }
    }
    return NULL;
}

static long long rss_bytes(void) {
    FILE *f = fopen("/proc/self/statm", "r");
    long total = 0, resident = 0;
    if (!f) return -1;
    if (fscanf(f, "%ld %ld", &total, &resident) != 2) resident = 0;
    fclose(f);
    return (long long)resident * 4096;
}

static void test_threads(void) {
    pthread_t th[4];
    long i;
    long long rss0, rss1;
    int started = 0;

    be_test_start("thread safety");
    be_fake_mode = BE_FAKE_FREE_STR; /* get_version is forced to string by fn_id */
    (void)browser_engine_get_version(); /* main-thread TLS baseline */

    /* The allocation probe cannot account across pthread_create/join (glibc
     * frees internal per-thread blocks through the interposed free without
     * having counted their allocation), so the concurrency check uses RSS. */
    rss0 = rss_bytes();

    for (i = 0; i < 4; i++) {
        if (pthread_create(&th[i], NULL, thread_main, (void *)i) != 0) break;
        started++;
    }
    BE_CHECK_EQ_INT(4, started);
    for (i = 0; i < started; i++) {
        void *rc = (void *)1;
        pthread_join(th[i], &rc);
        BE_CHECK(rc == NULL);
    }

    rss1 = rss_bytes();
    if (rss0 > 0 && rss1 > 0) {
        long long growth = rss1 - rss0;
        if (growth > 8LL * 1024 * 1024) {
            be_test_fail(__FILE__, __LINE__,
                         "thread TLS: RSS grew by %lld bytes", growth);
        }
    }
    be_test_ok("thread safety");
}

/* ------------------------------------------------------------------ */

int main(void) {
    test_take_free_str_basic();
    test_take_free_str_10k();
    test_plain_string();
    test_plain_string_10k();
    test_free_str_wrappers();
    test_string_arrays();
    test_void_ptr();
    test_inout_matrix();
    test_inout_wrappers();
    test_scalar_abi();
    test_free_intercept();
    test_free_intercept_10k();
    test_helpers();
    test_threads();
    /* Across every test (including the 4-thread run) not a single
     * browser_engine_free request may have reached the fake server. */
    BE_CHECK_EQ_INT(0, (int)be_fake_free_fn_calls());
    fprintf(stderr, "[adapters] proxy adapter tests passed\n");
    return 0;
}
