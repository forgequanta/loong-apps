/*
 * tests/unit/adapters/test_server_adapters.c -- x86_64 server adapter tests.
 *
 * Owner: T06.  Links the real server/values.c + generated/server_dispatch.c
 * and dlopens tests/mock/mock_adapters.c through a fake be_lib_symbol().
 *
 * Covered:
 *   - every FreeStr-returning function in common/api.json (29 at the time of
 *     writing): dispatch -> mock malloc -> copy -> free -> response value
 *   - browser_engine_get_version: plain string, static storage, never freed
 *   - string[] argument (sharedir_dirsize) count 0/1/many + NULL terminator
 *   - float/double/bool/void* ABI at the real x86_64 call boundary
 *   - inout response builders for i32/u32/i64/bool/f64
 *   - 10k FreeStr dispatch iterations with zero live-allocation growth
 */

#include "adapter_test.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "common/values.h"
#include "generated/fn_ids.h"
#include "server/adapters.h"
#include "server/runtime.h"
#include "server/special.h"

int be_dispatch_generated(uint32_t fn_id, be_value *args, uint32_t argc,
                          be_value *ret);

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

/* Witness functions exported by tests/mock/mock_adapters.c (resolved with
 * dlsym through the fake loader, so the harness does not link the .so). */
static unsigned mock_call_u(const char *name) {
    typedef unsigned (*fn_t)(void);
    fn_t fn = (fn_t)be_test_fake_lib_sym(name);
    BE_CHECK(fn != NULL);
    return fn();
}

static int mock_call_i(const char *name) {
    typedef int (*fn_t)(void);
    fn_t fn = (fn_t)be_test_fake_lib_sym(name);
    BE_CHECK(fn != NULL);
    return fn();
}

#define mock_free_str_calls() mock_call_u("mock_free_str_calls")
#define mock_video_ipc_calls() mock_call_u("mock_video_ipc_calls")
#define mock_last_seston_ok() mock_call_i("mock_last_seston_ok")
#define mock_last_frame_rate_ok() mock_call_i("mock_last_frame_rate_ok")
#define mock_last_array_ok() mock_call_i("mock_last_array_ok")
#define mock_last_bool_ok() mock_call_i("mock_last_bool_ok")
#define mock_free_fn_calls() mock_call_u("mock_free_fn_calls")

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

/* Decode the single value written by an encoder. */
static be_value decode_one(be_writer *w, be_reader *r, uint8_t *buf,
                           size_t cap) {
    be_value v = be_value_void();
    be_arena *arena;
    (void)w;
    (void)cap;
    arena = be_arena_create(1024u);
    BE_CHECK(arena != NULL);
    be_reader_init(r, buf, w->len);
    BE_CHECK(be_reader_value_ex(r, &v, arena) == 0);
    /* Strings are copied into the arena; detach them so the arena can be
     * destroyed while v is inspected.  Re-copy the payload for the caller. */
    if (v.kind == BE_VAL_STRING || v.kind == BE_VAL_FREE_STR) {
        uint32_t n = v.len;
        char *copy = (char *)malloc((size_t)n + 1u);
        if (n) memcpy(copy, v.v.str, n);
        copy[n] = '\0';
        v.v.str = copy;
        v.flags |= BE_VAL_F_OWNED;
    } else if (v.kind == BE_VAL_STRING_ARRAY) {
        uint32_t i;
        char **items = (char **)malloc(((size_t)v.count + 1u) * sizeof(char *));
        for (i = 0; i < v.count; i++) {
            const char *s = v.v.str_array.items[i];
            uint32_t n = (uint32_t)strlen(s);
            items[i] = (char *)malloc((size_t)n + 1u);
            memcpy(items[i], s, (size_t)n + 1u);
        }
        items[v.count] = NULL;
        v.v.str_array.items = (const char *const *)items;
        v.flags |= BE_VAL_F_OWNED;
    }
    be_arena_destroy(arena);
    return v;
}

static void free_decoded(be_value *v) {
    if (v->kind == BE_VAL_STRING_ARRAY && (v->flags & BE_VAL_F_OWNED)) {
        uint32_t i;
        for (i = 0; i < v->count; i++) free((void *)v->v.str_array.items[i]);
        free((void *)v->v.str_array.items);
        *v = be_value_void();
        return;
    }
    be_value_release(v);
}

/* Build an argument vector from a compact signature:
 *   s string("in")  i i32  l i64  u u32  b bool(true)
 *   I inout i32(11) L inout i64(77) U inout u32(5) B inout bool(true)
 *   D inout f64(1.5) p void* NULL  c callback token
 *   A string[] {"alpha","beta","gamma"}
 * Returns argc.  The pointed-to arrays are static, so args stay valid until
 * the next call to build_args().
 */
static uint32_t build_args(const char *sig, be_value *args) {
    static const char *const arr[] = {"alpha", "beta", "gamma", NULL};
    uint32_t n = 0;

    for (; *sig; sig++) {
        switch (*sig) {
        case 's': args[n++] = be_value_str("in", 2u); break;
        case 'i': args[n++] = be_value_i32(3); break;
        case 'l': args[n++] = be_value_i64(-4); break;
        case 'u': args[n++] = be_value_u32(5u); break;
        case 'b': args[n++] = be_value_bool(1); break;
        case 'I': args[n++] = be_value_inout_i32(11); break;
        case 'L': args[n++] = be_value_inout_i64(77); break;
        case 'U': args[n++] = be_value_inout_u32(5u); break;
        case 'B': args[n++] = be_value_inout_bool(1); break;
        case 'D': args[n++] = be_value_inout_f64(1.5); break;
        case 'p': args[n++] = be_value_ptr(NULL); break;
        case 'c': args[n++] = be_value_u64(0x1234u); break;
        case 'A': args[n++] = be_value_string_array(arr, 3u); break;
        default: break;
        }
    }
    return n;
}

/* Verify the inout values build_args() initialized were updated by the mock
 * (I -> 424242, L -> -424242) and carry BE_VAL_F_INOUT. */
static void check_inouts(const char *sig, const be_value *args) {
    uint32_t i = 0;
    for (; *sig; sig++) {
        if (*sig == 'I') {
            BE_CHECK_EQ_INT(BE_VAL_I32, args[i].kind);
            BE_CHECK_EQ_INT(424242, args[i].v.i32);
            BE_CHECK(args[i].flags & BE_VAL_F_INOUT);
        } else if (*sig == 'L') {
            BE_CHECK_EQ_INT(BE_VAL_I64, args[i].kind);
            BE_CHECK_EQ_INT(-424242, args[i].v.i64);
            BE_CHECK(args[i].flags & BE_VAL_F_INOUT);
        }
        i++;
    }
}

/* ------------------------------------------------------------------ */
/* direct adapter tests                                                */
/* ------------------------------------------------------------------ */

static void test_cstr(void) {
    be_arena *a;
    be_value v;

    be_test_start("server cstr");
    a = be_arena_create(1024u);
    BE_CHECK(a != NULL);

    v = be_value_str("a\0bcd", 5u);
    {
        const char *s = be_server_cstr(a, &v);
        BE_CHECK(s != NULL);
        BE_CHECK(memcmp(s, "a\0bcd", 5u) == 0);
        BE_CHECK_EQ_INT(0, s[5]); /* arena adds the C terminator */
    }

    v = be_value_str("", 0u);
    BE_CHECK(be_server_cstr(a, &v) != NULL);
    BE_CHECK_EQ_STR("", be_server_cstr(a, &v));

    BE_CHECK(be_server_cstr(a, NULL) == NULL);
    v = be_value_str(NULL, 0u);
    BE_CHECK(be_server_cstr(a, &v) == NULL);
    v = be_value_i32(1);
    BE_CHECK(be_server_cstr(a, &v) == NULL);
    BE_CHECK(be_server_cstr(NULL, &v) == NULL);

    be_arena_destroy(a);
    be_test_ok("server cstr");
}

static void test_server_string_array(void) {
    be_arena *a;
    be_value v;
    uint32_t count = 99u;
    const char **arr;
    const char *items3[] = {"alpha", "", "gamma"};
    const char *items5[] = {"a", "bb", "ccc", "dddd", "eeeee"};

    be_test_start("server string array");
    a = be_arena_create(1024u);
    BE_CHECK(a != NULL);

    /* null value / zero count */
    BE_CHECK(be_server_string_array(a, NULL, &count) == NULL);
    BE_CHECK_EQ_INT(0, count);

    v = be_value_string_array(NULL, 0u);
    BE_CHECK(be_server_string_array(a, &v, &count) == NULL);
    BE_CHECK_EQ_INT(0, count);

    v = be_value_string_array(items3, 0u);
    BE_CHECK(be_server_string_array(a, &v, &count) == NULL);
    BE_CHECK_EQ_INT(0, count);

    /* one item */
    v = be_value_string_array(items3, 1u);
    arr = be_server_string_array(a, &v, &count);
    BE_CHECK(arr != NULL);
    BE_CHECK_EQ_INT(1, count);
    BE_CHECK_EQ_STR("alpha", arr[0]);
    BE_CHECK(arr[1] == NULL);

    /* many, including an empty item */
    v = be_value_string_array(items3, 3u);
    arr = be_server_string_array(a, &v, &count);
    BE_CHECK(arr != NULL);
    BE_CHECK_EQ_INT(3, count);
    BE_CHECK_EQ_STR("alpha", arr[0]);
    BE_CHECK_EQ_STR("", arr[1]);
    BE_CHECK_EQ_STR("gamma", arr[2]);
    BE_CHECK(arr[3] == NULL);

    v = be_value_string_array(items5, 5u);
    arr = be_server_string_array(a, &v, &count);
    BE_CHECK(arr != NULL);
    BE_CHECK_EQ_INT(5, count);
    BE_CHECK_EQ_STR("eeeee", arr[4]);
    BE_CHECK(arr[5] == NULL);

    /* NULL item becomes "" (never a NULL pointer in the C array) */
    {
        const char *withnull[] = {"x", NULL, "z"};
        v = be_value_string_array(withnull, 3u);
        arr = be_server_string_array(a, &v, &count);
        BE_CHECK(arr != NULL);
        BE_CHECK_EQ_INT(3, count);
        BE_CHECK(arr[1] != NULL);
        BE_CHECK_EQ_STR("", arr[1]);
    }

    be_arena_destroy(a);
    be_test_ok("server string array");
}

static void test_encode_string_array(void) {
    static const char *const items[] = {"a", "", "ccc", "dddd", NULL};
    uint8_t buf[1024];
    be_writer w;
    be_reader r;
    be_value out;

    be_test_start("encode string array");

    be_writer_init(&w, buf, sizeof(buf));
    BE_CHECK(be_server_encode_string_array(&w, items, 4u) == 0);
    out = decode_one(&w, &r, buf, sizeof(buf));
    BE_CHECK_EQ_INT(BE_VAL_STRING_ARRAY, out.kind);
    BE_CHECK_EQ_INT(4, out.count);
    BE_CHECK_EQ_STR("ccc", out.v.str_array.items[2]);
    free_decoded(&out);

    be_writer_init(&w, buf, sizeof(buf));
    BE_CHECK(be_server_encode_string_array(&w, NULL, 0u) == 0);
    out = decode_one(&w, &r, buf, sizeof(buf));
    BE_CHECK_EQ_INT(BE_VAL_STRING_ARRAY, out.kind);
    BE_CHECK_EQ_INT(0, out.count);
    free_decoded(&out);

    /* one item */
    be_writer_init(&w, buf, sizeof(buf));
    {
        const char *one[] = {"only", NULL};
        BE_CHECK(be_server_encode_string_array(&w, one, 1u) == 0);
    }
    out = decode_one(&w, &r, buf, sizeof(buf));
    BE_CHECK_EQ_INT(1, out.count);
    BE_CHECK_EQ_STR("only", out.v.str_array.items[0]);
    free_decoded(&out);

    BE_CHECK(be_server_encode_string_array(NULL, items, 1u) == BE_ERR_INTERNAL);
    be_test_ok("encode string array");
}

static void test_take_free_str(void) {
    uint8_t buf[8192];
    be_writer w;
    be_reader r;
    be_value out;
    char *s;
    long long b0, y0;

    be_test_start("server take_free_str");

    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();

    /* NULL: encodes an empty string and frees nothing */
    be_writer_init(&w, buf, sizeof(buf));
    BE_CHECK(be_server_take_free_str(&w, NULL) == 0);
    out = decode_one(&w, &r, buf, sizeof(buf));
    BE_CHECK_EQ_INT(BE_VAL_FREE_STR, out.kind);
    BE_CHECK_EQ_INT(0, out.len);
    BE_CHECK_EQ_STR("", out.v.str);
    free_decoded(&out);

    /* normal allocation: copied out, then freed in this process */
    s = (char *)malloc(6);
    memcpy(s, "hello", 6);
    be_writer_init(&w, buf, sizeof(buf));
    BE_CHECK(be_server_take_free_str(&w, s) == 0);
    out = decode_one(&w, &r, buf, sizeof(buf));
    BE_CHECK_EQ_INT(BE_VAL_FREE_STR, out.kind);
    BE_CHECK_EQ_INT(5, out.len);
    BE_CHECK_EQ_STR("hello", out.v.str);
    free_decoded(&out);

    /* long, UTF-8-ish payload (well beyond any small copy fast path) */
    {
        size_t n = 5000;
        size_t i;
        char *expect = (char *)malloc(n + 1u);
        s = (char *)malloc(n + 1u);
        for (i = 0; i < n; i++) s[i] = (char)('A' + (int)(i % 26));
        s[n] = '\0';
        memcpy(expect, s, n + 1u);
        be_writer_init(&w, buf, sizeof(buf));
        BE_CHECK(be_server_take_free_str(&w, s) == 0);
        out = decode_one(&w, &r, buf, sizeof(buf));
        BE_CHECK_EQ_INT((int)n, (int)out.len);
        BE_CHECK(memcmp(out.v.str, expect, n) == 0); /* s has been freed */
        BE_CHECK_EQ_INT(0, out.v.str[n]);
        free(expect);
        free_decoded(&out);
    }

    /* no writer: the library allocation is still freed, error reported */
    s = (char *)malloc(8);
    memcpy(s, "orphan", 7);
    BE_CHECK(be_server_take_free_str(NULL, s) == BE_ERR_INTERNAL);

    check_no_growth(b0, y0, 0, 0, "take_free_str");
    be_test_ok("server take_free_str");
}

static void test_encode_string(void) {
    uint8_t buf[256];
    be_writer w;
    be_reader r;
    be_value out;

    be_test_start("server encode_string");
    be_writer_init(&w, buf, sizeof(buf));
    BE_CHECK(be_server_encode_string(&w, "8.11.2") == 0);
    /* Decode without an arena: storage is borrowed from buf, so the flags
     * show exactly what the encoder put on the wire. */
    be_reader_init(&r, buf, w.len);
    BE_CHECK(be_reader_value(&r, &out) == 0);
    BE_CHECK_EQ_INT(BE_VAL_STRING, out.kind);
    BE_CHECK_EQ_INT(6, out.len);                 /* wire has no NUL */
    BE_CHECK(memcmp(out.v.str, "8.11.2", 6u) == 0);
    BE_CHECK_EQ_INT(0, out.flags & BE_VAL_F_OWNED); /* borrowed, never freed */

    be_writer_init(&w, buf, sizeof(buf));
    BE_CHECK(be_server_encode_string(&w, NULL) == 0);
    out = decode_one(&w, &r, buf, sizeof(buf));
    BE_CHECK_EQ_INT(BE_VAL_STRING, out.kind);
    BE_CHECK_EQ_INT(0, out.len);
    free_decoded(&out);

    BE_CHECK(be_server_encode_string(NULL, "x") == BE_ERR_INTERNAL);
    be_test_ok("server encode_string");
}

static void test_inout_builders(void) {
    be_value v;

    be_test_start("server inout builders");
    v = be_server_inout_i32(-7);
    BE_CHECK_EQ_INT(BE_VAL_I32, v.kind);
    BE_CHECK_EQ_INT(-7, v.v.i32);
    BE_CHECK(v.flags & BE_VAL_F_INOUT);

    v = be_server_inout_u32(0xFFFFFFFFu);
    BE_CHECK_EQ_INT(BE_VAL_U32, v.kind);
    BE_CHECK(v.v.u32 == 0xFFFFFFFFu);

    v = be_server_inout_i64(INT64_MAX);
    BE_CHECK_EQ_INT(BE_VAL_I64, v.kind);
    BE_CHECK(v.v.i64 == INT64_MAX);

    v = be_server_inout_bool(5);
    BE_CHECK_EQ_INT(BE_VAL_BOOL, v.kind);
    BE_CHECK_EQ_INT(1, v.v.b); /* normalized, 1 byte */
    BE_CHECK(v.flags & BE_VAL_F_INOUT);

    {
        const uint64_t bits = 0xBFF0000000000000ull; /* -1.0 */
        double d;
        memcpy(&d, &bits, 8);
        v = be_server_inout_f64(d);
        BE_CHECK_EQ_INT(BE_VAL_F64, v.kind);
        BE_CHECK(v.flags & BE_VAL_F_INOUT);
    }

    /* argument checkers */
    v = be_value_inout_i64(1);
    BE_CHECK(be_server_check_arg(&v, BE_VAL_I64) == 0);
    BE_CHECK(be_server_check_arg(&v, BE_VAL_I32) == BE_ERR_BAD_VALUE);
    BE_CHECK(be_server_check_inout_arg(&v, BE_VAL_I64) == 0);
    v = be_value_i64(1);
    BE_CHECK(be_server_check_inout_arg(&v, BE_VAL_I64) == BE_ERR_BAD_VALUE);
    BE_CHECK(be_server_check_arg(NULL, BE_VAL_I64) == BE_ERR_BAD_VALUE);

    be_test_ok("server inout builders");
}

static void test_void_ptr(void) {
    be_value v;

    be_test_start("server void ptr");
    BE_CHECK(be_server_allow_void_ptr() == 0);
    v = be_value_ptr((const void *)(uintptr_t)0x77u);
    BE_CHECK(be_server_void_ptr(&v) == NULL);
    be_server_set_allow_void_ptr(1);
    BE_CHECK(be_server_void_ptr(&v) == (void *)(uintptr_t)0x77u);
    {
        be_value u = be_value_u64(0xDEADBEEFCAFE1234ull);
        BE_CHECK(be_server_void_ptr(&u) ==
                 (void *)(uintptr_t)0xDEADBEEFCAFE1234ull);
    }
    be_server_set_allow_void_ptr(0);
    BE_CHECK(be_server_void_ptr(&v) == NULL);
    BE_CHECK(be_server_void_ptr(NULL) == NULL);
    be_test_ok("server void ptr");
}

/* ------------------------------------------------------------------ */
/* dispatch through the x86_64 mock library                            */
/* ------------------------------------------------------------------ */

typedef struct free_str_case {
    const char *name;
    uint32_t fn_id;
    const char *sig;
} free_str_case;

/* Generated from common/api.json (ret.kind == "free_str").  The shell test
 * asserts this list still matches api.json exactly. */
static const free_str_case g_free_str_cases[] = {
    {"browser_engine_backup_append_dirs", BE_FN_BROWSER_ENGINE_BACKUP_APPEND_DIRS, "sI"},
    {"browser_engine_backup_get_chat_accounts", BE_FN_BROWSER_ENGINE_BACKUP_GET_CHAT_ACCOUNTS, "I"},
    {"browser_engine_backup_get_list", BE_FN_BROWSER_ENGINE_BACKUP_GET_LIST, "I"},
    {"browser_engine_backup_get_sate", BE_FN_BROWSER_ENGINE_BACKUP_GET_SATE, "I"},
    {"browser_engine_backup_get_setting", BE_FN_BROWSER_ENGINE_BACKUP_GET_SETTING, "u"},
    {"browser_engine_backup_remove_dirs", BE_FN_BROWSER_ENGINE_BACKUP_REMOVE_DIRS, "sI"},
    {"browser_engine_choose_win_local_files", BE_FN_BROWSER_ENGINE_CHOOSE_WIN_LOCAL_FILES, "lsI"},
    {"browser_engine_decrypt", BE_FN_BROWSER_ENGINE_DECRYPT, "sI"},
    {"browser_engine_encrypt", BE_FN_BROWSER_ENGINE_ENCRYPT, "sI"},
    {"browser_engine_ent_get_default_sync_root_dir", BE_FN_BROWSER_ENGINE_ENT_GET_DEFAULT_SYNC_ROOT_DIR, "sI"},
    {"browser_engine_ent_get_sync_dir", BE_FN_BROWSER_ENGINE_ENT_GET_SYNC_DIR, "I"},
    {"browser_engine_ent_get_sync_root_dir", BE_FN_BROWSER_ENGINE_ENT_GET_SYNC_ROOT_DIR, "sI"},
    {"browser_engine_get_cmdline", BE_FN_BROWSER_ENGINE_GET_CMDLINE, "sI"},
    {"browser_engine_get_file_open_app_info", BE_FN_BROWSER_ENGINE_GET_FILE_OPEN_APP_INFO, "sI"},
    {"browser_engine_get_file_open_default_app_info", BE_FN_BROWSER_ENGINE_GET_FILE_OPEN_DEFAULT_APP_INFO, "sI"},
    {"browser_engine_get_login_auth_param", BE_FN_BROWSER_ENGINE_GET_LOGIN_AUTH_PARAM, "ssI"},
    {"browser_engine_get_param_by_id", BE_FN_BROWSER_ENGINE_GET_PARAM_BY_ID, "iI"},
    {"browser_engine_get_proxy", BE_FN_BROWSER_ENGINE_GET_PROXY, "III"},
    {"browser_engine_get_setting", BE_FN_BROWSER_ENGINE_GET_SETTING, "bssI"},
    {"browser_engine_get_speedup_info", BE_FN_BROWSER_ENGINE_GET_SPEEDUP_INFO, "bI"},
    {"browser_engine_get_sync_dir", BE_FN_BROWSER_ENGINE_GET_SYNC_DIR, "I"},
    {"browser_engine_get_sync_dir_blacklist", BE_FN_BROWSER_ENGINE_GET_SYNC_DIR_BLACKLIST, "I"},
    {"browser_engine_get_xep_value_by_key", BE_FN_BROWSER_ENGINE_GET_XEP_VALUE_BY_KEY, "sI"},
    {"browser_engine_media_get_audio_device_list", BE_FN_BROWSER_ENGINE_MEDIA_GET_AUDIO_DEVICE_LIST, "iI"},
    {"browser_engine_media_get_embedded_track_list", BE_FN_BROWSER_ENGINE_MEDIA_GET_EMBEDDED_TRACK_LIST, "iI"},
    {"browser_engine_media_get_inside_subtitlelist", BE_FN_BROWSER_ENGINE_MEDIA_GET_INSIDE_SUBTITLELIST, "iI"},
    {"browser_engine_online_edit_get_file_cache_path", BE_FN_BROWSER_ENGINE_ONLINE_EDIT_GET_FILE_CACHE_PATH, "sI"},
    {"browser_engine_sdcard_query_date_created", BE_FN_BROWSER_ENGINE_SDCARD_QUERY_DATE_CREATED, "ssI"},
    {"browser_engine_start_drag_download", BE_FN_BROWSER_ENGINE_START_DRAG_DOWNLOAD, "sIL"},
};

#define FREE_STR_CASE_COUNT \
    (sizeof(g_free_str_cases) / sizeof(g_free_str_cases[0]))

static void test_dispatch_free_str_all(void) {
    unsigned before;
    size_t i;
    long long b0, y0;

    be_test_start("dispatch all FreeStr functions");
    BE_CHECK_EQ_INT(29, FREE_STR_CASE_COUNT);

    before = mock_free_str_calls();
    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();

    for (i = 0; i < FREE_STR_CASE_COUNT; i++) {
        const free_str_case *c = &g_free_str_cases[i];
        be_value args[8];
        uint32_t argc = build_args(c->sig, args);
        be_value ret = be_value_void();
        char expect[128];
        int rc;

        rc = be_dispatch_generated(c->fn_id, argc ? args : NULL, argc, &ret);
        if (rc != 0) {
            be_test_fail(__FILE__, __LINE__, "%s: dispatch rc=%d", c->name,
                         rc);
        }
        if (ret.kind != BE_VAL_FREE_STR) {
            be_test_fail(__FILE__, __LINE__, "%s: ret kind %u", c->name,
                         (unsigned)ret.kind);
        }
        snprintf(expect, sizeof(expect), "free:%s", c->name);
        if (!ret.v.str || ret.len != strlen(expect) ||
            memcmp(ret.v.str, expect, ret.len) != 0) {
            be_test_fail(__FILE__, __LINE__, "%s: bad payload", c->name);
        }
        if ((ret.flags & BE_VAL_F_OWNED) == 0u) {
            be_test_fail(__FILE__, __LINE__, "%s: response copy not owned",
                         c->name);
        }
        check_inouts(c->sig, args);
        be_value_release(&ret);
    }

    BE_CHECK_EQ_INT((int)(before + FREE_STR_CASE_COUNT),
                    (int)mock_free_str_calls());
    check_no_growth(b0, y0, 0, 0, "all FreeStr dispatch");
    be_test_ok("dispatch all FreeStr functions");
}

static void test_dispatch_plain_string(void) {
    be_value ret = be_value_void();
    long long b0, y0;
    int i;

    be_test_start("dispatch get_version (plain string)");
    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();

    for (i = 0; i < 10; i++) {
        ret = be_value_void();
        BE_CHECK(be_dispatch_generated(BE_FN_BROWSER_ENGINE_GET_VERSION, NULL,
                                       0u, &ret) == 0);
        BE_CHECK_EQ_INT(BE_VAL_STRING, ret.kind);
        BE_CHECK_EQ_STR("8.11.2-mock", ret.v.str);
        /* static storage from the mock library: borrowed, never owned */
        BE_CHECK_EQ_INT(0, ret.flags & BE_VAL_F_OWNED);
        be_value_release(&ret); /* must not free the static pointer */
    }
    check_no_growth(b0, y0, 0, 0, "get_version dispatch");
    be_test_ok("dispatch get_version (plain string)");
}

static void test_dispatch_string_array(void) {
    const char *items[] = {"alpha", "beta", "gamma", NULL};
    be_value args[5];
    be_value ret = be_value_void();
    uint32_t rc;

    be_test_start("dispatch sharedir_dirsize (string array)");
    args[0] = be_value_str("root", 4u);
    args[1] = be_value_string_array(items, 3u);
    args[2] = be_value_i32(3);
    args[3] = be_value_inout_i64(77);
    args[4] = be_value_u64(0x1234u); /* callback token -> dummy closure */

    rc = (uint32_t)be_dispatch_generated(BE_FN_BROWSER_ENGINE_SHAREDIR_DIRSIZE,
                                          args, 5u, &ret);
    BE_CHECK_EQ_INT(0, rc);
    BE_CHECK_EQ_INT(0x51D10000u, ret.v.u32);
    BE_CHECK_EQ_INT(14, args[3].v.i64);
    BE_CHECK(args[3].flags & BE_VAL_F_INOUT);
    BE_CHECK_EQ_INT(1, mock_last_array_ok());
    be_value_release(&ret);

    /* count 0: the mock rejects it (a2 != 3), proving count=0 was encoded */
    args[1] = be_value_string_array(NULL, 0u);
    ret = be_value_void();
    (void)be_dispatch_generated(BE_FN_BROWSER_ENGINE_SHAREDIR_DIRSIZE, args, 5u,
                                &ret);
    BE_CHECK_EQ_INT(0xBAD00002u, ret.v.u32);
    be_value_release(&ret);

    be_test_ok("dispatch sharedir_dirsize (string array)");
}

static void test_dispatch_scalar_abi(void) {
    be_value args[6];
    be_value ret = be_value_void();
    uint32_t bits;
    float f;

    be_test_start("dispatch scalar ABI (f32)");
    args[0] = be_value_i32(7);
    args[1] = be_value_i32(-3);
    bits = 0x3DCCCCCDu; memcpy(&f, &bits, 4); args[2] = be_value_f32(f);
    bits = 0x80000000u; memcpy(&f, &bits, 4); args[3] = be_value_f32(f);
    bits = 0x7FC12345u; memcpy(&f, &bits, 4); args[4] = be_value_f32(f);
    bits = 0x7F7FFFFFu; memcpy(&f, &bits, 4); args[5] = be_value_f32(f);

    (void)be_dispatch_generated(BE_FN_BROWSER_ENGINE_MEDIA_SET_VIDEO_COLOR_ADJUST,
                                args, 6u, &ret);
    BE_CHECK_EQ_INT(BE_VAL_U32, ret.kind);
    BE_CHECK_EQ_INT(0xA15F32A0u, ret.v.u32); /* all four lanes bit-exact */
    be_value_release(&ret);
    be_test_ok("dispatch scalar ABI (f32)");
}

static void test_dispatch_f64_inout(void) {
    be_value args[2];
    be_value ret = be_value_void();
    double d;
    uint64_t bits;

    be_test_start("dispatch f64 inout");
    bits = 0x3FF0000000000001ull;
    memcpy(&d, &bits, 8);
    args[0] = be_value_i32(42);
    args[1] = be_value_inout_f64(d);

    (void)be_dispatch_generated(BE_FN_BROWSER_ENGINE_MEDIA_GET_FRAME_RATE, args,
                                2u, &ret);
    BE_CHECK_EQ_INT(BE_VAL_U32, ret.kind);
    BE_CHECK_EQ_INT(0xF64D0FF0u, ret.v.u32);
    BE_CHECK_EQ_INT(1, mock_last_frame_rate_ok()); /* initial bits arrived */
    BE_CHECK_EQ_INT(BE_VAL_F64, args[1].kind);
    memcpy(&bits, &args[1].v.f64, 8);
    BE_CHECK_EQ_INT(0x400921FB54442D18ull, (long long)bits);
    BE_CHECK(args[1].flags & BE_VAL_F_INOUT);
    be_value_release(&ret);
    be_test_ok("dispatch f64 inout");
}

static void test_dispatch_bool_void(void) {
    be_value args[3];
    be_value ret = be_value_void();

    be_test_start("dispatch bool/void* args");

    args[0] = be_value_bool(1);
    args[1] = be_value_bool(0);
    (void)be_dispatch_generated(BE_FN_BROWSER_ENGINE_CONFIRM_UNUSUAL_STATE, args,
                                2u, &ret);
    BE_CHECK_EQ_INT(0xB001B001u, ret.v.u32);
    be_value_release(&ret);

    args[0] = be_value_i64(99);
    args[1] = be_value_ptr(NULL);
    args[2] = be_value_ptr(NULL);
    (void)be_dispatch_generated(BE_FN_BROWSER_ENGINE_SESTON_REGISTER_DRAG_MONITOR,
                                args, 3u, &ret);
    BE_CHECK_EQ_INT(BE_VAL_I32, ret.kind);
    BE_CHECK_EQ_INT(0x0D1A6000, ret.v.i32);
    BE_CHECK_EQ_INT(1, mock_last_seston_ok());
    be_value_release(&ret);

    {
        unsigned before = mock_video_ipc_calls();
        args[0] = be_value_u64(0x1234u); /* callback token */
        args[1] = be_value_ptr(NULL);
        (void)be_dispatch_generated(
            BE_FN_BROWSER_ENGINE_VIDEO_IPC_SET_MESSAGE_CALLBACK, args, 2u,
            &ret);
        BE_CHECK_EQ_INT(BE_VAL_VOID, ret.kind);
        BE_CHECK_EQ_INT((int)(before + 1u), (int)mock_video_ipc_calls());
        be_value_release(&ret);
    }

    be_test_ok("dispatch bool/void* args");
}

static void test_server_free_guard(void) {
    be_value args[1];
    be_value ret = be_value_void();
    int rc;

    be_test_start("server browser_engine_free guard");

    /* The constructor in server/adapters.c registers the guard. */
    BE_CHECK(be_special_count() > 0u);

    /* A bridged pointer is always an arena copy here.  The guard must reject
     * the call before be_dispatch_generated() can call the real free(). */
    args[0] = be_value_str("bridged-string", 14u);
    rc = be_lib_call(BE_FN_BROWSER_ENGINE_FREE, args, 1u, &ret);
    BE_CHECK_EQ_INT(BE_ERR_BAD_VALUE, rc);
    BE_CHECK_EQ_INT(0, (int)mock_free_fn_calls());

    /* Even a malformed request must not reach the library. */
    ret = be_value_void();
    rc = be_lib_call(BE_FN_BROWSER_ENGINE_FREE, NULL, 0u, &ret);
    BE_CHECK_EQ_INT(BE_ERR_BAD_VALUE, rc);
    BE_CHECK_EQ_INT(0, (int)mock_free_fn_calls());

    be_test_ok("server browser_engine_free guard");
}

static void test_dispatch_10k(void) {    long long b0, y0;
    int i;

    be_test_start("dispatch FreeStr 10k");
    b0 = be_test_live_blocks();
    y0 = be_test_live_bytes();
    for (i = 0; i < 10000; i++) {
        be_value args[2];
        be_value ret = be_value_void();
        args[0] = be_value_str("cmdline", 7u);
        args[1] = be_value_inout_i32(i);
        if (be_dispatch_generated(BE_FN_BROWSER_ENGINE_GET_CMDLINE, args, 2u,
                                  &ret) != 0) {
            be_test_fail(__FILE__, __LINE__, "iteration %d dispatch failed", i);
        }
        if (ret.kind != BE_VAL_FREE_STR ||
            ret.len != (uint32_t)strlen("free:browser_engine_get_cmdline") ||
            memcmp(ret.v.str, "free:browser_engine_get_cmdline",
                   strlen("free:browser_engine_get_cmdline")) != 0) {
            be_test_fail(__FILE__, __LINE__, "iteration %d payload", i);
        }
        if (args[1].v.i32 != 424242) {
            be_test_fail(__FILE__, __LINE__, "iteration %d inout", i);
        }
        be_value_release(&ret);
    }
    check_no_growth(b0, y0, 0, 0, "dispatch 10k");
    be_test_ok("dispatch FreeStr 10k");
}

/* ------------------------------------------------------------------ */

int main(int argc, char **argv) {
    const char *lib = argc > 1 ? argv[1] : getenv("BE_ADAPTERS_MOCK_LIB");

    if (be_test_fake_lib_open(lib) != 0) {
        fprintf(stderr, "cannot dlopen mock library '%s': %s\n",
                lib ? lib : "(null)", be_test_fake_lib_error());
        return 3;
    }

    test_cstr();
    test_server_string_array();
    test_encode_string_array();
    test_take_free_str();
    test_encode_string();
    test_inout_builders();
    test_void_ptr();
    test_dispatch_free_str_all();
    test_dispatch_plain_string();
    test_dispatch_string_array();
    test_dispatch_scalar_abi();
    test_dispatch_f64_inout();
    test_dispatch_bool_void();
    test_server_free_guard();
    test_dispatch_10k();

    /* Direct x86_64 C ABI probe: floats/doubles must travel in SSE
     * registers with their raw IEEE-754 payloads. */
    {
        typedef uint32_t (*abi_fn)(float, double, float, double);
        abi_fn fn = (abi_fn)be_test_fake_lib_sym("mock_abi_f32_f64_bits");
        uint32_t bf, bg;
        uint64_t bd, bh;
        float f, g;
        double d, h;
        BE_CHECK(fn != NULL);
        bf = 0x3FC00000u; memcpy(&f, &bf, 4);
        bd = 0xC002000000000000ull; memcpy(&d, &bd, 8);
        bg = 0x7FC00001u; memcpy(&g, &bg, 4);
        bh = 0x8000000000000000ull; memcpy(&h, &bh, 8);
        BE_CHECK_EQ_INT(0, fn(f, d, g, h));
    }

    fprintf(stderr, "[adapters] server adapter tests passed\n");
    return 0;
}
