/*
 * tests/mock/mock_adapters.c -- x86_64 mock of libbrowserengine for T06.
 *
 * Owner: T06.  Build as a shared object for x86_64-linux-gnu.2.28 and let the
 * server adapters test harness dlopen() it through its fake be_lib_symbol().
 *
 * What it is for:
 *  - one exact-prototype implementation of EVERY FreeStr-returning function
 *    in common/api.json, so server_dispatch -> adapter -> library allocation
 *    can be exercised for all of them (not just a sample);
 *  - a plain-string return (browser_engine_get_version) backed by static
 *    storage: freeing it would abort in glibc, which proves "never free";
 *  - a string[] argument checker (sharedir_dirsize);
 *  - float/double/bool ABI checks that compare raw IEEE-754 bit patterns, so
 *    passing f32/f64 as int64 (or bool as a 4-byte int) fails loudly;
 *  - void* argument checks for seston_register_drag_monitor and
 *    video_ipc_set_message_callback.
 *
 * All FreeStr results are allocated with malloc() so the server-side
 * free() is observable with the test's allocation probe.
 */

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__GNUC__) || defined(__clang__)
#define MOCK_EXPORT __attribute__((visibility("default")))
#else
#define MOCK_EXPORT
#endif

static unsigned g_free_str_calls;
static unsigned g_video_ipc_calls;
static int g_last_seston_ok;
static int g_last_frame_rate_ok;
static int g_last_array_ok;
static int g_last_bool_ok;

static char *mock_dup(const char *s) {
    size_t n = strlen(s);
    char *p = (char *)malloc(n + 1u);
    if (!p) return NULL;
    memcpy(p, s, n + 1u);
    return p;
}

/* Every FreeStr function returns "free:<name>" and stamps its inout i32
 * with 424242 / its inout i64 with -424242 so the test can prove the value
 * travelled through the response as an inout. */
#define MOCK_FREE_STR(fn)                                                     \
    do {                                                                      \
        g_free_str_calls++;                                                   \
        return mock_dup("free:" fn);                                          \
    } while (0)

#define MOCK_I32_OUT(p) do { if (p) *(p) = 424242; } while (0)
#define MOCK_I64_OUT(p) do { if (p) *(p) = -424242; } while (0)

/* ---- the 29 FreeStr-returning functions (exact prototypes) ---------- */

MOCK_EXPORT char *browser_engine_backup_append_dirs(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_backup_append_dirs");
}
MOCK_EXPORT char *browser_engine_backup_get_chat_accounts(int32_t *a0) {
    MOCK_I32_OUT(a0); MOCK_FREE_STR("browser_engine_backup_get_chat_accounts");
}
MOCK_EXPORT char *browser_engine_backup_get_list(int32_t *a0) {
    MOCK_I32_OUT(a0); MOCK_FREE_STR("browser_engine_backup_get_list");
}
MOCK_EXPORT char *browser_engine_backup_get_sate(int32_t *a0) {
    MOCK_I32_OUT(a0); MOCK_FREE_STR("browser_engine_backup_get_sate");
}
MOCK_EXPORT char *browser_engine_backup_get_setting(uint32_t a0) {
    (void)a0; MOCK_FREE_STR("browser_engine_backup_get_setting");
}
MOCK_EXPORT char *browser_engine_backup_remove_dirs(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_backup_remove_dirs");
}
MOCK_EXPORT char *browser_engine_choose_win_local_files(int64_t a0, const char *a1,
                                                        int32_t *a2) {
    (void)a0; (void)a1; MOCK_I32_OUT(a2);
    MOCK_FREE_STR("browser_engine_choose_win_local_files");
}
MOCK_EXPORT char *browser_engine_decrypt(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_decrypt");
}
MOCK_EXPORT char *browser_engine_encrypt(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_encrypt");
}
MOCK_EXPORT char *browser_engine_ent_get_default_sync_root_dir(const char *a0,
                                                                int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1);
    MOCK_FREE_STR("browser_engine_ent_get_default_sync_root_dir");
}
MOCK_EXPORT char *browser_engine_ent_get_sync_dir(int32_t *a0) {
    MOCK_I32_OUT(a0); MOCK_FREE_STR("browser_engine_ent_get_sync_dir");
}
MOCK_EXPORT char *browser_engine_ent_get_sync_root_dir(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_ent_get_sync_root_dir");
}
MOCK_EXPORT char *browser_engine_get_cmdline(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_get_cmdline");
}
MOCK_EXPORT char *browser_engine_get_file_open_app_info(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_get_file_open_app_info");
}
MOCK_EXPORT char *browser_engine_get_file_open_default_app_info(const char *a0,
                                                                int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1);
    MOCK_FREE_STR("browser_engine_get_file_open_default_app_info");
}
MOCK_EXPORT char *browser_engine_get_login_auth_param(const char *a0, const char *a1,
                                                      int32_t *a2) {
    (void)a0; (void)a1; MOCK_I32_OUT(a2);
    MOCK_FREE_STR("browser_engine_get_login_auth_param");
}
MOCK_EXPORT char *browser_engine_get_param_by_id(int32_t a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_get_param_by_id");
}
MOCK_EXPORT char *browser_engine_get_proxy(int32_t *a0, int32_t *a1, int32_t *a2) {
    MOCK_I32_OUT(a0); MOCK_I32_OUT(a1); MOCK_I32_OUT(a2);
    MOCK_FREE_STR("browser_engine_get_proxy");
}
MOCK_EXPORT char *browser_engine_get_setting(bool a0, const char *a1, const char *a2,
                                             int32_t *a3) {
    (void)a1; (void)a2;
    MOCK_I32_OUT(a3);
    g_last_bool_ok = (a0 == true) ? 1 : 0; /* bool argument witness */
    MOCK_FREE_STR("browser_engine_get_setting");
}
MOCK_EXPORT char *browser_engine_get_speedup_info(bool a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_get_speedup_info");
}
MOCK_EXPORT char *browser_engine_get_sync_dir(int32_t *a0) {
    MOCK_I32_OUT(a0); MOCK_FREE_STR("browser_engine_get_sync_dir");
}
MOCK_EXPORT char *browser_engine_get_sync_dir_blacklist(int32_t *a0) {
    MOCK_I32_OUT(a0); MOCK_FREE_STR("browser_engine_get_sync_dir_blacklist");
}
MOCK_EXPORT char *browser_engine_get_xep_value_by_key(const char *a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_get_xep_value_by_key");
}
MOCK_EXPORT char *browser_engine_media_get_audio_device_list(int32_t a0, int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_FREE_STR("browser_engine_media_get_audio_device_list");
}
MOCK_EXPORT char *browser_engine_media_get_embedded_track_list(int32_t a0,
                                                               int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1);
    MOCK_FREE_STR("browser_engine_media_get_embedded_track_list");
}
MOCK_EXPORT char *browser_engine_media_get_inside_subtitlelist(int32_t a0,
                                                               int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1);
    MOCK_FREE_STR("browser_engine_media_get_inside_subtitlelist");
}
MOCK_EXPORT char *browser_engine_online_edit_get_file_cache_path(const char *a0,
                                                                 int32_t *a1) {
    (void)a0; MOCK_I32_OUT(a1);
    MOCK_FREE_STR("browser_engine_online_edit_get_file_cache_path");
}
MOCK_EXPORT char *browser_engine_sdcard_query_date_created(const char *a0,
                                                           const char *a1,
                                                           int32_t *a2) {
    (void)a0; (void)a1; MOCK_I32_OUT(a2);
    MOCK_FREE_STR("browser_engine_sdcard_query_date_created");
}
MOCK_EXPORT char *browser_engine_start_drag_download(const char *a0, int32_t *a1,
                                                     int64_t *a2) {
    (void)a0; MOCK_I32_OUT(a1); MOCK_I64_OUT(a2);
    MOCK_FREE_STR("browser_engine_start_drag_download");
}

/* ---- plain string return: static storage, must never be freed ------ */

static char g_version[] = "8.11.2-mock";

MOCK_EXPORT const char *browser_engine_get_version(void) {
    return g_version;
}

/* The real library's free(): must NEVER be reached for a bridged pointer.
 * The server special guard prevents it; this counter proves that. */
static unsigned g_free_fn_calls;

MOCK_EXPORT uint32_t browser_engine_free(const char *p) {
    (void)p;
    g_free_fn_calls++;
    return 0;
}

/* ---- string[] argument (sharedir_dirsize) -------------------------- */

MOCK_EXPORT uint32_t browser_engine_sharedir_dirsize(const char *a0, char **a1,
                                                     int32_t a2, int64_t *a3,
                                                     void *a4) {
    static const char *const expected[] = {"alpha", "beta", "gamma"};
    int64_t sum = 0;
    int32_t i;

    g_last_array_ok = 0;
    if (!a0 || strcmp(a0, "root") != 0) return 0xBAD00001u;
    if (!a1 || a2 != 3) return 0xBAD00002u;
    if (!a4) return 0xBAD00003u;
    for (i = 0; i < a2; i++) {
        if (!a1[i] || strcmp(a1[i], expected[i]) != 0) return 0xBAD00004u;
        sum += (int64_t)strlen(a1[i]);
    }
    if (a1[a2] != NULL) return 0xBAD00005u; /* adapter must NULL-terminate */
    if (!a3) return 0xBAD00006u;
    if (*a3 != 77) return 0xBAD00007u; /* initial inout value arrived */
    *a3 = sum;                         /* 5 + 4 + 5 = 14 */
    g_last_array_ok = 1;
    return 0x51D10000u;
}

/* ---- scalar ABI: float lanes + double inout ------------------------ */

MOCK_EXPORT uint32_t browser_engine_media_set_video_color_adjust(
    int32_t a0, int32_t a1, float a2, float a3, float a4, float a5) {
    uint32_t b2, b3, b4, b5;
    if (a0 != 7 || a1 != -3) return 0xA15F0001u;
    memcpy(&b2, &a2, 4);
    memcpy(&b3, &a3, 4);
    memcpy(&b4, &a4, 4);
    memcpy(&b5, &a5, 4);
    if (b2 != 0x3DCCCCCDu) return 0xA15F0002u; /* 0.1f   */
    if (b3 != 0x80000000u) return 0xA15F0003u; /* -0.0f  */
    if (b4 != 0x7FC12345u) return 0xA15F0004u; /* NaN payload */
    if (b5 != 0x7F7FFFFFu) return 0xA15F0005u; /* FLT_MAX */
    return 0xA15F32A0u;
}

MOCK_EXPORT uint32_t browser_engine_media_get_frame_rate(int32_t a0, double *a1) {
    uint64_t bits = 0;
    const uint64_t pi = 0x400921FB54442D18ull; /* M_PI */
    g_last_frame_rate_ok = 0;
    if (a0 != 42 || !a1) return 0xF64D0001u;
    memcpy(&bits, a1, 8);
    if (bits != 0x3FF0000000000001ull) return 0xF64D0002u;
    memcpy(a1, &pi, 8);
    g_last_frame_rate_ok = 1;
    return 0xF64D0FF0u;
}

/* ---- bool arguments ------------------------------------------------ */

MOCK_EXPORT uint32_t browser_engine_confirm_unusual_state(bool a0, bool a1) {
    /* A bool must be exactly 0/1.  Anything else means the bridge widened or
     * truncated the value incorrectly. */
    unsigned v0 = a0 ? 1u : 0u;
    unsigned v1 = a1 ? 1u : 0u;
    if (a0 != (v0 != 0u)) return 0xB0010001u;
    if (a1 != (v1 != 0u)) return 0xB0010002u;
    if (v0 == 1u && v1 == 0u) return 0xB001B001u;
    return 0xB001B002u;
}

/* ---- void* arguments ----------------------------------------------- */

MOCK_EXPORT int32_t browser_engine_seston_register_drag_monitor(int64_t a0, void *a1,
                                                               void *a2) {
    g_last_seston_ok = (a0 == 99 && a1 == NULL && a2 == NULL) ? 1 : 0;
    return g_last_seston_ok ? 0x0D1A6000 : 0x0D1A6001;
}

MOCK_EXPORT void browser_engine_video_ipc_set_message_callback(void *a0, void *a1) {
    if (a0 != NULL && a1 == NULL) g_video_ipc_calls++;
}

/* ---- direct C-ABI probe -------------------------------------------- */

/*
 * The harness calls this through a function pointer typed exactly as below.
 * Both floats and doubles must arrive in SSE registers with their IEEE-754
 * payload intact.  If any caller passed them as int64 (general purpose
 * registers) the SSE lane would be garbage/zero and the comparison fails.
 */
MOCK_EXPORT uint32_t mock_abi_f32_f64_bits(float f, double d, float g, double h) {
    uint32_t bf, bg;
    uint64_t bd, bh;
    memcpy(&bf, &f, 4);
    memcpy(&bd, &d, 8);
    memcpy(&bg, &g, 4);
    memcpy(&bh, &h, 8);
    if (bf != 0x3FC00000u) return 0xAB10001u;            /* 1.5f  */
    if (bd != 0xC002000000000000ull) return 0xAB10002u;  /* -2.25 */
    if (bg != 0x7FC00001u) return 0xAB10003u;            /* NaN payload */
    if (bh != 0x8000000000000000ull) return 0xAB10004u;  /* -0.0  */
    return 0;
}

/* ---- witnesses ----------------------------------------------------- */

MOCK_EXPORT unsigned mock_free_str_calls(void) { return g_free_str_calls; }
MOCK_EXPORT unsigned mock_video_ipc_calls(void) { return g_video_ipc_calls; }
MOCK_EXPORT int mock_last_seston_ok(void) { return g_last_seston_ok; }
MOCK_EXPORT int mock_last_frame_rate_ok(void) { return g_last_frame_rate_ok; }
MOCK_EXPORT int mock_last_array_ok(void) { return g_last_array_ok; }
MOCK_EXPORT int mock_last_bool_ok(void) { return g_last_bool_ok; }
MOCK_EXPORT unsigned mock_free_fn_calls(void) { return g_free_fn_calls; }
