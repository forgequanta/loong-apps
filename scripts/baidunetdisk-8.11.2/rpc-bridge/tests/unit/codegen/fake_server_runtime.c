/*
 * tests/unit/codegen/fake_server_runtime.c -- T03 codegen test harness.
 *
 * Stands in for T02 (library/symbol loader, arena) + T04 (token -> native
 * function pointer) so generated/server_dispatch.c can be linked with
 * -Wl,--no-undefined and executed on the host.  Strong definitions here
 * override the weak stubs the generated file carries; the weak T06 adapters
 * (be_server_cstr / be_server_string_array / ...) are the ones under test.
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

/* ------------------------------------------------------------------ */
/* observations                                                       */
/* ------------------------------------------------------------------ */

int be_test_lib_calls;
int be_test_trace_calls;
int be_test_special_calls;
int be_test_special_mode;
uint32_t be_test_special_value;
int be_test_token_calls;
int be_test_token_fail;
uint64_t be_test_last_token;
uint32_t be_test_last_proto;
int be_test_token_count;
uint64_t be_test_tokens[8];
uint32_t be_test_protos[8];
uint32_t be_test_rec_u32;
int64_t be_test_rec_i64;
char be_test_rec_str[256];
int be_test_rec_cb_count;
void *be_test_rec_cb[4];
uint32_t be_test_rec_count;
char be_test_rec_items[4][64];
int64_t be_test_inout_i64_out;
int be_test_call_info_calls;
char be_test_info_name[128];
char be_test_info_symbol[128];
int32_t be_test_info_status;
int32_t be_test_info_lib_status;

static char g_cb_marker;

/* ------------------------------------------------------------------ */
/* arena (same contract as T02's server/values.c)                     */
/* ------------------------------------------------------------------ */

struct be_arena_chunk {
    struct be_arena_chunk *next;
    size_t cap;
    size_t used;
    unsigned char data[];
};

struct be_arena {
    struct be_arena_chunk *head;
    size_t initial_cap;
};

static size_t be_test_align(size_t n)
{
    return (n + 15u) & ~(size_t)15u;
}

be_arena *be_arena_create(size_t initial_cap)
{
    be_arena *a = (be_arena *)calloc(1u, sizeof(*a));
    if (!a) return NULL;
    a->initial_cap = initial_cap ? initial_cap : 1024u;
    return a;
}

void be_arena_destroy(be_arena *a)
{
    struct be_arena_chunk *c;
    if (!a) return;
    c = a->head;
    while (c) {
        struct be_arena_chunk *next = c->next;
        free(c);
        c = next;
    }
    free(a);
}

void *be_arena_alloc(be_arena *a, size_t size)
{
    struct be_arena_chunk *c;
    size_t need;
    if (!a) return NULL;
    need = be_test_align(size ? size : 1u);
    for (c = a->head; c; c = c->next) {
        if (c->cap - c->used >= need) {
            void *p = c->data + c->used;
            c->used += need;
            return p;
        }
    }
    {
        size_t cap = need > a->initial_cap ? need : a->initial_cap;
        c = (struct be_arena_chunk *)malloc(sizeof(*c) + cap);
        if (!c) return NULL;
        c->cap = cap;
        c->used = need;
        c->next = a->head;
        a->head = c;
        return c->data;
    }
}

char *be_arena_strndup(be_arena *a, const char *src, uint32_t len)
{
    char *p;
    if (!a) return NULL;
    p = (char *)be_arena_alloc(a, (size_t)len + 1u);
    if (!p) return NULL;
    if (src && len) memcpy(p, src, len);
    p[len] = '\0';
    return p;
}

/* ------------------------------------------------------------------ */
/* fake library                                                       */
/* ------------------------------------------------------------------ */

static uint32_t lib_action_message(uint32_t a0, const char *a1)
{
    be_test_lib_calls++;
    be_test_rec_u32 = a0;
    snprintf(be_test_rec_str, sizeof(be_test_rec_str), "%s", a1 ? a1 : "(null)");
    return 0x1234u;
}

static uint32_t lib_global_init(be_cb_BROWSERENGINEINTERNALLOGCALLBACK a0,
                                be_cb_BROWSERENGINECOMMONEVENTCALLBACK a1,
                                const char *a2)
{
    void *p0 = NULL;
    void *p1 = NULL;
    be_test_lib_calls++;
    memcpy(&p0, &a0, sizeof(a0) < sizeof(p0) ? sizeof(a0) : sizeof(p0));
    memcpy(&p1, &a1, sizeof(a1) < sizeof(p1) ? sizeof(a1) : sizeof(p1));
    be_test_rec_cb[0] = p0;
    be_test_rec_cb[1] = p1;
    be_test_rec_cb_count = 2;
    snprintf(be_test_rec_str, sizeof(be_test_rec_str), "%s", a2 ? a2 : "(null)");
    return 0x33u;
}

static uint32_t lib_media_total_frames(int32_t a0, int64_t *a1)
{
    be_test_lib_calls++;
    be_test_rec_i64 = a0;
    if (a1) *a1 = be_test_inout_i64_out;
    return 0x55u;
}

static char *lib_get_param_by_id(int32_t a0, int32_t *a1)
{
    char *p;
    be_test_lib_calls++;
    be_test_rec_i64 = a0;
    if (a1) *a1 = 7;
    p = (char *)malloc(10u);
    if (p) memcpy(p, "cfg-value", 10u);
    return p;
}

static const char *lib_get_version(void)
{
    be_test_lib_calls++;
    return "version-1.2.3";
}

static uint32_t lib_sharedir_dirsize(
    const char *a0, char **a1, int32_t a2, int64_t *a3,
    be_cb_BROWSERENGINESHAREDIRDIRSIZECALLBACK a4)
{
    void *pcb = NULL;
    uint32_t i;
    be_test_lib_calls++;
    snprintf(be_test_rec_str, sizeof(be_test_rec_str), "%s", a0 ? a0 : "(null)");
    be_test_rec_count = (uint32_t)(a2 < 0 ? 0 : a2);
    for (i = 0; i < be_test_rec_count && i < 4u; ++i) {
        snprintf(be_test_rec_items[i], sizeof(be_test_rec_items[i]), "%s",
                 (a1 && a1[i]) ? a1[i] : "(null)");
    }
    memcpy(&pcb, &a4, sizeof(a4) < sizeof(pcb) ? sizeof(a4) : sizeof(pcb));
    be_test_rec_cb[2] = pcb;
    if (a3) *a3 = be_test_inout_i64_out;
    return 0x77u;
}

static void lib_video_ipc(be_cb_BROWSERENGINEVIDEOIPCMESSAGECALLBACK a0,
                          void *a1)
{
    void *pcb = NULL;
    be_test_lib_calls++;
    memcpy(&pcb, &a0, sizeof(a0) < sizeof(pcb) ? sizeof(a0) : sizeof(pcb));
    be_test_rec_cb[3] = pcb;
    be_test_rec_u32 = (uint32_t)(uintptr_t)a1;
}

void *be_lib_symbol(const char *name)
{
    if (strcmp(name, "browser_engine_action_message") == 0)
        return (void *)(uintptr_t)lib_action_message;
    if (strcmp(name, "browser_engine_global_init") == 0)
        return (void *)(uintptr_t)lib_global_init;
    if (strcmp(name, "browser_engine_media_get_total_frames") == 0)
        return (void *)(uintptr_t)lib_media_total_frames;
    if (strcmp(name, "browser_engine_get_param_by_id") == 0)
        return (void *)(uintptr_t)lib_get_param_by_id;
    if (strcmp(name, "browser_engine_get_version") == 0)
        return (void *)(uintptr_t)lib_get_version;
    if (strcmp(name, "browser_engine_sharedir_dirsize") == 0)
        return (void *)(uintptr_t)lib_sharedir_dirsize;
    if (strcmp(name, "browser_engine_video_ipc_set_message_callback") == 0)
        return (void *)(uintptr_t)lib_video_ipc;
    return NULL; /* browser_engine_minos_logid: symbol-missing path */
}

/* ------------------------------------------------------------------ */
/* T04 token -> native pointer                                        */
/* ------------------------------------------------------------------ */

int be_callbacks_token_to_fn(uint64_t token, uint32_t proto_id, void **out_fn)
{
    be_test_token_calls++;
    be_test_last_token = token;
    be_test_last_proto = proto_id;
    if (be_test_token_fail) {
        if (out_fn) *out_fn = NULL;
        return BE_ERR_CALLBACK;
    }
    if (be_test_token_count < 8) {
        be_test_tokens[be_test_token_count] = token;
        be_test_protos[be_test_token_count] = proto_id;
        be_test_token_count++;
    }
    if (out_fn) *out_fn = &g_cb_marker;
    return 0;
}

/* ------------------------------------------------------------------ */
/* specials + trace                                                   */
/* ------------------------------------------------------------------ */

int be_special_try_call(uint32_t fn_id, const char *fn_name, be_value *args,
                        uint32_t argc, be_value *ret)
{
    (void)fn_id; (void)fn_name; (void)args; (void)argc;
    be_test_special_calls++;
    if (!be_test_special_mode) return 0;
    if (ret) *ret = be_value_u32(be_test_special_value);
    return 1;
}

/* Strong override of the generated weak annotation hook (T02's role). */
void be_server_call_info_set(const char *fn_name, const char *symbol,
                             int32_t status, int32_t lib_status)
{
    be_test_call_info_calls++;
    snprintf(be_test_info_name, sizeof(be_test_info_name), "%s",
             fn_name ? fn_name : "");
    snprintf(be_test_info_symbol, sizeof(be_test_info_symbol), "%s",
             symbol ? symbol : "");
    be_test_info_status = status;
    be_test_info_lib_status = lib_status;
}

/* Kept for completeness: the generated dispatcher must NOT call this. */
void be_trace_call_ex(be_trace_layer layer, uint32_t fn_id, const char *fn_name,
                      const char *symbol, const be_value *args, uint32_t argc,
                      const be_value *ret, int32_t status, uint64_t request_id,
                      int32_t lib_status)
{
    (void)layer; (void)fn_id; (void)fn_name; (void)symbol; (void)args;
    (void)argc; (void)ret; (void)status; (void)request_id; (void)lib_status;
    be_test_trace_calls++;
}
