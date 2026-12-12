/*
 * T18 phase 1 -- direct x86_64 self-check harness for tests/mock/libmockabi.so.
 *
 * This program is compiled for x86_64 and runs through the host's binfmt
 * (LATX) like any other x86 ELF.  It is intentionally independent of the
 * RPC bridge: phase 2 will add the bridge side and compare this transcript
 * with the bridge transcript.
 *
 * It exercises one representative function for every api.json value kind:
 *   void, i32/u32/i64/u64, bool, f32/f64 (NaN/Inf/-0), string, FreeStr,
 *   string_array, void*, inout (i32/u32/i64/bool/f64), zero-arg callback,
 *   multi-arg callback, multi-callback function, string-returning callback.
 *
 * Behaviour contract checked here:
 *   - the same inputs produce the same transcript across calls and processes;
 *   - FreeStr results are malloc()ed and safe to free() with libc free;
 *   - plain string results are stable and must NOT be freed;
 *   - inout pointers are written back;
 *   - callbacks are called with the proto signature and deterministic args.
 *
 * Usage: direct_selftest <path-to-libmockabi.so>
 */

#define _GNU_SOURCE
#include <dlfcn.h>
#include <inttypes.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int g_failures = 0;

#define CHECK(cond)                                                          \
    do {                                                                     \
        if (!(cond)) {                                                       \
            fprintf(stderr, "CHECK FAILED %s:%d: %s\n", __FILE__, __LINE__, \
                    #cond);                                                  \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

#define CHECK_STREQ(a, b)                                                    \
    do {                                                                     \
        const char *check_a_ = (a);                                          \
        const char *check_b_ = (b);                                          \
        if (!check_a_ || !check_b_ || strcmp(check_a_, check_b_) != 0) {     \
            fprintf(stderr, "CHECK FAILED %s:%d: \"%s\" != \"%s\"\n",        \
                    __FILE__, __LINE__, check_a_ ? check_a_ : "(null)",      \
                    check_b_ ? check_b_ : "(null)");                         \
            g_failures++;                                                    \
        }                                                                    \
    } while (0)

static void *sym(void *lib, const char *name)
{
    dlerror();
    void *p = dlsym(lib, name);
    const char *err = dlerror();
    if (err || !p) {
        fprintf(stderr, "dlsym(%s) failed: %s\n", name, err ? err : "null");
        exit(2);
    }
    return p;
}

/* ---- callback implementations (exact api.json proto signatures) ---- */

typedef void (*cb_dirsize_t)(int64_t, int32_t, const char *);
typedef void (*cb_refresh_t)(void);
typedef const char *(*cb_playerbuf_t)(int32_t, uint32_t, int32_t);
typedef void (*cb_video_t)(const char *, int32_t, void *);
typedef void (*cb_audio_file_t)(const char *);
typedef void (*cb_audio_end_t)(const char *);
typedef void (*cb_search10_t)(int32_t, int32_t, const char *, int32_t,
                              const char *, const char *, int32_t, bool,
                              int32_t, bool);

static int g_dirsize_calls;
static int64_t g_dirsize_last_i64;
static int32_t g_dirsize_last_i32;
static char g_dirsize_last_str[256];

static int g_refresh_calls;

static int g_buf_calls;
static int32_t g_buf_last_a;
static uint32_t g_buf_last_b;
static int32_t g_buf_last_c;
static char g_buf_ret[160];

static int g_video_calls;
static char g_video_last_str[256];
static int32_t g_video_last_i32;
static void *g_video_last_ptr;

static int g_audio_file_calls;
static int g_audio_end_calls;
static char g_audio_last_str[256];

static int g_search_calls;
static int32_t g_search_last_ints[3];
static bool g_search_last_bools[2];
static char g_search_last_strs[3][256];

static void copy_str(char *dst, size_t cap, const char *src)
{
    if (!src) {
        snprintf(dst, cap, "(null)");
        return;
    }
    snprintf(dst, cap, "%s", src);
}

static void cb_dirsize(int64_t a, int32_t b, const char *s)
{
    g_dirsize_calls++;
    g_dirsize_last_i64 = a;
    g_dirsize_last_i32 = b;
    copy_str(g_dirsize_last_str, sizeof(g_dirsize_last_str), s);
}

static void cb_refresh(void) { g_refresh_calls++; }

static const char *cb_playerbuf(int32_t a, uint32_t b, int32_t c)
{
    g_buf_calls++;
    g_buf_last_a = a;
    g_buf_last_b = b;
    g_buf_last_c = c;
    snprintf(g_buf_ret, sizeof(g_buf_ret), "cb-player-buf:%d:%u:%d", a, b, c);
    return g_buf_ret;
}

static void cb_video(const char *s, int32_t n, void *p)
{
    g_video_calls++;
    copy_str(g_video_last_str, sizeof(g_video_last_str), s);
    g_video_last_i32 = n;
    g_video_last_ptr = p;
}

static void cb_audio_file(const char *s)
{
    g_audio_file_calls++;
    copy_str(g_audio_last_str, sizeof(g_audio_last_str), s);
}

static void cb_audio_end(const char *s)
{
    g_audio_end_calls++;
    copy_str(g_audio_last_str, sizeof(g_audio_last_str), s);
}

static void cb_search10(int32_t a0, int32_t a1, const char *s2, int32_t a3,
                        const char *s4, const char *s5, int32_t a6, bool a7,
                        int32_t a8, bool a9)
{
    g_search_calls++;
    g_search_last_ints[0] = a0;
    g_search_last_ints[1] = a1;
    g_search_last_ints[2] = a3;
    (void)a6;
    (void)a8;
    g_search_last_bools[0] = a7;
    g_search_last_bools[1] = a9;
    copy_str(g_search_last_strs[0], sizeof(g_search_last_strs[0]), s2);
    copy_str(g_search_last_strs[1], sizeof(g_search_last_strs[1]), s4);
    copy_str(g_search_last_strs[2], sizeof(g_search_last_strs[2]), s5);
}

/* ------------------------------- tests ------------------------------- */

static const char *test_get_version(void *lib)
{
    typedef const char *(*fn_t)(void);
    fn_t fn = (fn_t)sym(lib, "browser_engine_get_version");
    const char *a = fn();
    const char *b = fn();
    CHECK(a != NULL);
    CHECK(a == b || (a && b && strcmp(a, b) == 0)); /* thread-local cache */
    CHECK(a && strncmp(a, "mock-string:browser_engine_get_version:", 39) == 0);
    /* Plain string return: never free(). */
    return a;
}

static void test_get_param_by_id(void *lib)
{
    typedef char *(*fn_t)(int32_t, int32_t *);
    fn_t fn = (fn_t)sym(lib, "browser_engine_get_param_by_id");
    int32_t c1 = 7;
    char *r1 = fn(73, &c1);
    CHECK(r1 != NULL);
    CHECK(strstr(r1, "browser_engine_get_param_by_id") != NULL);
    char *copy = strdup(r1);
    CHECK(copy != NULL);
    free(r1); /* FreeStr: malloc'ed by the library, libc free is correct. */

    int32_t c2 = 7;
    char *r2 = fn(73, &c2);
    CHECK(r2 != NULL);
    CHECK_STREQ(copy, r2);
    CHECK(c1 == c2);
    free(r2);
    printf("get_param_by_id: ret=%s inout=%d calls=2\n", copy, c1);
    free(copy);
}

static void test_minos_logid(void *lib)
{
    typedef uint64_t (*fn_t)(void);
    fn_t fn = (fn_t)sym(lib, "browser_engine_minos_logid");
    uint64_t a = fn();
    uint64_t b = fn();
    CHECK(a == b);
    CHECK(a != 0);
    printf("minos_logid: %" PRIu64 "\n", a);
}

static void test_frame_rate(void *lib)
{
    typedef uint32_t (*fn_t)(int32_t, double *);
    fn_t fn = (fn_t)sym(lib, "browser_engine_media_get_frame_rate");
    double d1 = 1.5;
    uint32_t r1 = fn(9, &d1);
    CHECK(d1 == 2.75); /* nan -> -0, otherwise +1.25 */
    double d2 = 1.5;
    uint32_t r2 = fn(9, &d2);
    CHECK(r1 == r2);
    CHECK(d1 == d2);
    double dn = NAN;
    uint32_t rn = fn(9, &dn);
    CHECK(dn == 0.0 && signbit(dn)); /* NaN becomes -0.0 deterministically */
    printf("media_get_frame_rate: ret=%u inout=%.17g nan_inout=%.17g\n", r1, d1,
           dn);
    (void)rn;
}

static void test_float_bits(void *lib)
{
    typedef uint32_t (*fn_t)(int32_t, int32_t, float, float, float, float);
    fn_t fn = (fn_t)sym(lib, "browser_engine_media_set_video_color_adjust");
    uint32_t r1 = fn(1, 2, NAN, INFINITY, -0.0f, -INFINITY);
    uint32_t r2 = fn(1, 2, NAN, INFINITY, -0.0f, -INFINITY);
    CHECK(r1 == r2);
    uint32_t zero = fn(1, 2, 0.0f, 0.0f, 0.0f, 0.0f);
    uint32_t negzero = fn(1, 2, -0.0f, -0.0f, -0.0f, -0.0f);
    CHECK(zero != negzero); /* -0.0 must not be normalised to +0.0 */
    printf("media_set_video_color_adjust: special=%u zero=%u negzero=%u\n", r1,
           zero, negzero);
}

static void test_sharedir(void *lib)
{
    typedef uint32_t (*fn_t)(const char *, const char **, int32_t, int64_t *,
                             cb_dirsize_t);
    fn_t fn = (fn_t)sym(lib, "browser_engine_sharedir_dirsize");
    const char *items[] = {"a", "bb", NULL};
    int64_t sz1 = 10;
    g_dirsize_calls = 0;
    uint32_t r1 = fn("/tmp/sharedir", items, 2, &sz1, cb_dirsize);
    CHECK(g_dirsize_calls == 2); /* multi-page style: "dirsize" */
    CHECK(g_dirsize_last_str[0] != '\0');
    CHECK(strncmp(g_dirsize_last_str, "mock-cb:3174877388:",
                  strlen("mock-cb:3174877388:")) == 0);
    int64_t sz2 = 10;
    g_dirsize_calls = 0;
    uint32_t r2 = fn("/tmp/sharedir", items, 2, &sz2, cb_dirsize);
    CHECK(g_dirsize_calls == 2);
    CHECK(r1 == r2);
    CHECK(sz1 == sz2);

    int64_t sz3 = 10;
    uint32_t r3 = fn("/tmp/sharedir", NULL, 0, &sz3, NULL);
    CHECK(r3 != r1); /* count/contents participate in the result */
    printf("sharedir_dirsize: ret=%u inout=%" PRId64 " empty_ret=%u "
           "cb_calls=%d cb_str=%s\n",
           r1, sz1, r3, 2, g_dirsize_last_str);
}

static void test_playerbuf_callback(void *lib)
{
    typedef uint32_t (*fn_t)(int32_t, cb_playerbuf_t);
    fn_t fn = (fn_t)sym(lib, "browser_engine_media_set_buf_callback");
    g_buf_calls = 0;
    uint32_t r1 = fn(5, cb_playerbuf);
    CHECK(g_buf_calls == 1);
    int32_t first_a = g_buf_last_a;
    uint32_t first_b = g_buf_last_b;
    int32_t first_c = g_buf_last_c;
    uint32_t r2 = fn(5, cb_playerbuf);
    CHECK(g_buf_calls == 2);
    CHECK(r1 == r2);
    CHECK(g_buf_last_a == first_a);
    CHECK(g_buf_last_b == first_b);
    CHECK(g_buf_last_c == first_c);
    printf("media_set_buf_callback: ret=%u last=%d,%u,%d\n", r1,
           g_buf_last_a, g_buf_last_b, g_buf_last_c);
}

static void test_video_ipc(void *lib)
{
    typedef void (*fn_t)(cb_video_t, void *);
    fn_t fn = (fn_t)sym(lib, "browser_engine_video_ipc_set_message_callback");
    g_video_calls = 0;
    fn(cb_video, NULL);
    CHECK(g_video_calls == 1);
    CHECK(g_video_last_ptr == NULL);
    CHECK(strncmp(g_video_last_str, "mock-cb:892530934:",
                  strlen("mock-cb:892530934:")) == 0);
    printf("video_ipc: calls=%d str=%s int=%d ptr=%p\n", g_video_calls,
           g_video_last_str, g_video_last_i32, g_video_last_ptr);
}

static void test_zero_arg_callback(void *lib)
{
    typedef uint32_t (*fn_t)(cb_refresh_t);
    fn_t fn = (fn_t)sym(lib, "browser_engine_register_refresh_list_callback");
    g_refresh_calls = 0;
    uint32_t r1 = fn(cb_refresh);
    uint32_t r2 = fn(cb_refresh);
    CHECK(g_refresh_calls == 2);
    CHECK(r1 == r2);
    printf("register_refresh_list_callback: ret=%u calls=%d\n", r1,
           g_refresh_calls);
}

static void test_multi_arg_callback(void *lib)
{
    typedef uint32_t (*fn_t)(const char *, const char *, const char *, int32_t,
                             uint32_t, bool, int32_t, int32_t, int64_t *,
                             cb_search10_t);
    fn_t fn = (fn_t)sym(lib, "browser_engine_common_search_file_list");
    int64_t tok1 = 11;
    g_search_calls = 0;
    uint32_t r1 = fn("a", "b", "c", 1, 2u, true, 3, 4, &tok1, cb_search10);
    CHECK(g_search_calls == 2); /* "search" => two pages */
    CHECK(strncmp(g_search_last_strs[0], "mock-cb:3267872898:",
                  strlen("mock-cb:3267872898:")) == 0);
    int64_t tok2 = 11;
    g_search_calls = 0;
    uint32_t r2 = fn("a", "b", "c", 1, 2u, true, 3, 4, &tok2, cb_search10);
    CHECK(g_search_calls == 2);
    CHECK(r1 == r2);
    CHECK(tok1 == tok2);
    printf("common_search_file_list: ret=%u tok=%" PRId64 " calls=%d s2=%s\n",
           r1, tok1, g_search_calls, g_search_last_strs[0]);
}

static void test_multi_callback_fn(void *lib)
{
    typedef uint32_t (*fn_t)(cb_audio_file_t, cb_audio_end_t, int64_t *);
    fn_t fn = (fn_t)sym(lib, "browser_engine_audio_trans_register_callback");
    int64_t v1 = 3;
    g_audio_file_calls = 0;
    g_audio_end_calls = 0;
    uint32_t r1 = fn(cb_audio_file, cb_audio_end, &v1);
    CHECK(g_audio_file_calls == 1);
    CHECK(g_audio_end_calls == 1);
    int64_t v2 = 3;
    uint32_t r2 = fn(cb_audio_file, cb_audio_end, &v2);
    CHECK(r1 == r2);
    CHECK(v1 == v2);
    printf("audio_trans_register_callback: ret=%u inout=%" PRId64
           " file_calls=%d end_calls=%d last=%s\n",
           r1, v1, g_audio_file_calls, g_audio_end_calls, g_audio_last_str);
}

static void test_inout_scalars(void *lib)
{
    typedef uint32_t (*fn_t)(bool *);
    fn_t fn = (fn_t)sym(lib, "browser_engine_backup_get_version_state");
    bool b1 = false;
    uint32_t r1 = fn(&b1);
    bool b2 = false;
    uint32_t r2 = fn(&b2);
    CHECK(b1 == true); /* always flips */
    CHECK(r1 == r2);
    CHECK(b1 == b2);

    typedef uint32_t (*fn_t2)(uint32_t *, int32_t *);
    fn_t2 fn2 = (fn_t2)sym(lib, "browser_engine_ent_get_sync_state");
    uint32_t u1 = 0;
    int32_t i1 = -1;
    uint32_t r3 = fn2(&u1, &i1);
    uint32_t u2 = 0;
    int32_t i2 = -1;
    uint32_t r4 = fn2(&u2, &i2);
    CHECK(r3 == r4);
    CHECK(u1 == u2 && i1 == i2);
    printf("inout_scalars: bool=%d ret=%u u32=%u i32=%d\n", (int)b1, r1, u1, i1);
}

static void test_free_str_echo(void *lib)
{
    typedef char *(*fn_t)(const char *, int32_t *);
    fn_t fn = (fn_t)sym(lib, "browser_engine_backup_append_dirs");
    int32_t c1 = 2;
    char *r1 = fn("echo-arg", &c1);
    CHECK(r1 != NULL);
    CHECK(strstr(r1, "browser_engine_backup_append_dirs") != NULL);
    CHECK(strstr(r1, ":echo-arg") != NULL);

    typedef char *(*fn_t2)(bool, const char *, const char *, int32_t *);
    fn_t2 fn2 = (fn_t2)sym(lib, "browser_engine_get_setting");
    int32_t c2 = 3;
    char *r2 = fn2(true, "/tmp/settings", "key", &c2);
    CHECK(r2 != NULL);
    CHECK(strstr(r2, "/tmp/settings") != NULL);
    printf("free_str: append=%s setting=%s inout=%d,%d\n", r1, r2, c1, c2);
    free(r1);
    free(r2);
}

static void test_void_ptr(void *lib)
{
    typedef int32_t (*fn_t)(int64_t, void *, void *);
    fn_t fn = (fn_t)sym(lib, "browser_engine_seston_register_drag_monitor");
    int32_t a = fn(123, NULL, NULL);
    int32_t b = fn(123, NULL, NULL);
    int32_t c = fn(124, NULL, NULL);
    CHECK(a == b);
    CHECK(a != c); /* the i64 argument is observed */
    printf("seston_register_drag_monitor: %d %d %d\n", a, b, c);
}

int main(int argc, char **argv)
{
    if (argc != 2) {
        fprintf(stderr, "usage: %s <libmockabi.so>\n", argv[0]);
        return 2;
    }
    void *lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);
    if (!lib) {
        fprintf(stderr, "dlopen(%s) failed: %s\n", argv[1], dlerror());
        return 2;
    }

    printf("version: %s\n", test_get_version(lib));
    test_get_param_by_id(lib);
    test_minos_logid(lib);
    test_frame_rate(lib);
    test_float_bits(lib);
    test_sharedir(lib);
    test_playerbuf_callback(lib);
    test_video_ipc(lib);
    test_zero_arg_callback(lib);
    test_multi_arg_callback(lib);
    test_multi_callback_fn(lib);
    test_inout_scalars(lib);
    test_free_str_echo(lib);
    test_void_ptr(lib);

    dlclose(lib);
    if (g_failures != 0) {
        printf("SELFTEST FAIL: %d failures\n", g_failures);
        return 1;
    }
    printf("SELFTEST PASS\n");
    return 0;
}
