/*
 * server/ffi_closure.c -- T04: x86_64 libffi closures for callback protos.
 *
 * The server receives a callback argument as a u64 token.  It must turn that
 * token into a real native function pointer with the exact C prototype of the
 * callback proto so the closed-source x86_64 library can call it from any
 * thread.  This file builds one libffi closure per token.
 *
 * Why dlopen instead of linking -lffi
 * -----------------------------------
 * build.sh (owned by T00) links the server with -pthread -ldl but not -lffi,
 * and adding a link flag is out of this task's write scope.  libffi is loaded
 * on first use with dlopen("libffi.so.6") (LATX resolves it inside the x86_64
 * root; the host's loong64 libffi is never linked or loaded into this process).
 * The structs below are the stable libffi 3.x ABI; they were verified against
 * the shipped x86_64 libffi.so.6 (x86_64 FFI_UNIX64 = 2, ffi_cif is 32 bytes,
 * ffi_prep_cif(cif, abi, nargs, rtype, arg_types)).
 *
 * Owner: T04.  Do not edit generated/callbacks.h; its typedefs are the source
 * of truth for the prototypes mirrored in the table below.
 */

#define _GNU_SOURCE 1

#include <dlfcn.h>
#include <pthread.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "common/values.h"
#include "server/callbacks.h"

/* ------------------------------------------------------------------ */
/* minimal libffi 3.x ABI                                             */
/* ------------------------------------------------------------------ */

typedef struct be_ffi_type {
    size_t size;
    unsigned short alignment;
    unsigned short type;
    struct be_ffi_type **elements;
} be_ffi_type;

typedef struct be_ffi_cif {
    unsigned abi;              /* ffi_abi: FFI_UNIX64 == 2 on x86_64 */
    unsigned nargs;
    be_ffi_type **arg_types;
    be_ffi_type *rtype;
    unsigned bytes;
    unsigned flags;
} be_ffi_cif;

typedef void (*be_ffi_closure_fun)(be_ffi_cif *, void *, void **, void *);

typedef unsigned (*be_ffi_prep_cif_fn)(be_ffi_cif *, unsigned, unsigned,
                                       be_ffi_type *, be_ffi_type **);
typedef unsigned (*be_ffi_prep_closure_loc_fn)(void *, be_ffi_cif *,
                                               be_ffi_closure_fun, void *,
                                               void *);
typedef void *(*be_ffi_closure_alloc_fn)(size_t, void **);
typedef void (*be_ffi_closure_free_fn)(void *);

#define BE_FFI_UNIX64 2u
#define BE_FFI_OK 0u

typedef struct be_ffi_api {
    int ready;
    void *handle;
    be_ffi_prep_cif_fn prep_cif;
    be_ffi_prep_closure_loc_fn prep_closure_loc;
    be_ffi_closure_alloc_fn closure_alloc;
    be_ffi_closure_free_fn closure_free;
    be_ffi_type *t_void;
    be_ffi_type *t_i32;
    be_ffi_type *t_u32;
    be_ffi_type *t_i64;
    be_ffi_type *t_u64;
    be_ffi_type *t_u8;
    be_ffi_type *t_f32;
    be_ffi_type *t_f64;
    be_ffi_type *t_ptr;
} be_ffi_api;

static be_ffi_api g_ffi;
static pthread_once_t g_ffi_once = PTHREAD_ONCE_INIT;

static void *be_ffi_sym(const char *name) {
    void *p = g_ffi.handle ? dlsym(g_ffi.handle, name) : NULL;
    if (!p) {
        fprintf(stderr, "[be-server] libffi: missing symbol %s\n", name);
    }
    return p;
}

static void be_ffi_init_once(void) {
    static const char *candidates[] = {
        "libffi.so.6",
        "/usr/lib/x86_64-linux-gnu/libffi.so.6",
        "/usr/gnemul/lat-x86_64/usr/lib/x86_64-linux-gnu/libffi.so.6",
        "libffi.so",
        NULL
    };
    int i;
    memset(&g_ffi, 0, sizeof(g_ffi));
    for (i = 0; candidates[i]; i++) {
        g_ffi.handle = dlopen(candidates[i], RTLD_NOW | RTLD_LOCAL);
        if (g_ffi.handle) break;
    }
    if (!g_ffi.handle) {
        fprintf(stderr, "[be-server] libffi: dlopen failed: %s\n", dlerror());
        return;
    }
    g_ffi.prep_cif =
        (be_ffi_prep_cif_fn)be_ffi_sym("ffi_prep_cif");
    g_ffi.prep_closure_loc =
        (be_ffi_prep_closure_loc_fn)be_ffi_sym("ffi_prep_closure_loc");
    g_ffi.closure_alloc =
        (be_ffi_closure_alloc_fn)be_ffi_sym("ffi_closure_alloc");
    g_ffi.closure_free =
        (be_ffi_closure_free_fn)be_ffi_sym("ffi_closure_free");
    g_ffi.t_void = (be_ffi_type *)be_ffi_sym("ffi_type_void");
    g_ffi.t_i32 = (be_ffi_type *)be_ffi_sym("ffi_type_sint32");
    g_ffi.t_u32 = (be_ffi_type *)be_ffi_sym("ffi_type_uint32");
    g_ffi.t_i64 = (be_ffi_type *)be_ffi_sym("ffi_type_sint64");
    g_ffi.t_u64 = (be_ffi_type *)be_ffi_sym("ffi_type_uint64");
    g_ffi.t_u8 = (be_ffi_type *)be_ffi_sym("ffi_type_uint8");
    g_ffi.t_f32 = (be_ffi_type *)be_ffi_sym("ffi_type_float");
    g_ffi.t_f64 = (be_ffi_type *)be_ffi_sym("ffi_type_double");
    g_ffi.t_ptr = (be_ffi_type *)be_ffi_sym("ffi_type_pointer");
    if (!g_ffi.prep_cif || !g_ffi.prep_closure_loc || !g_ffi.closure_alloc ||
        !g_ffi.closure_free || !g_ffi.t_void || !g_ffi.t_i32 || !g_ffi.t_u32 ||
        !g_ffi.t_i64 || !g_ffi.t_u64 || !g_ffi.t_u8 || !g_ffi.t_f32 ||
        !g_ffi.t_f64 || !g_ffi.t_ptr) {
        fprintf(stderr, "[be-server] libffi: incomplete API, closures disabled\n");
        return;
    }
    g_ffi.ready = 1;
}

/* ------------------------------------------------------------------ */
/* proto signature table (generated from common/api.json)             */
/* ------------------------------------------------------------------ */

enum be_arg_kind {
    K_I32 = 1,
    K_U32,
    K_I64,
    K_U64,
    K_BOOL,
    K_F32,
    K_F64,
    K_STRING,
    K_PTR
};

enum be_ret_kind {
    R_VOID = 0,
    R_STRING = 1
};

typedef struct be_sig {
    uint32_t proto_id;
    uint16_t argc;
    uint8_t ret_kind;
    const uint8_t *kinds;
} be_sig;

static const uint8_t sig_002b66fc[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_01470e5e[] = { K_I64, K_I32, K_STRING, K_STRING };
static const uint8_t sig_065df000[] = { K_I32 };
static const uint8_t sig_08ecdddf[] = { K_I64, K_U32, K_I32, K_STRING };
static const uint8_t sig_0a99e99f[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_0b3133ae[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_0bd88296[] = { K_I32, K_I64, K_I32, K_STRING };
static const uint8_t sig_0c269f46[] = { K_STRING };
static const uint8_t sig_0f44c8fe[] = { K_I32, K_I32, K_I32, K_STRING, K_STRING };
static const uint8_t sig_0f65a469[] = { K_STRING };
static const uint8_t sig_0f9ccffc[] = { K_I64, K_U32, K_I32 };
static const uint8_t sig_135f063f[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_142d788b[] = { K_I32, K_STRING, K_I32 };
static const uint8_t sig_14d355d2[] = { K_I64, K_I64 };
static const uint8_t sig_15f9825c[] = { K_STRING };
static const uint8_t sig_180a288a[] = { K_I64, K_I32, K_STRING, K_I32 };
static const uint8_t sig_187708f8[] = { K_I32, K_STRING };
static const uint8_t sig_19f1a910[] = { K_U32, K_I32, K_STRING };
static const uint8_t sig_1bdbe05d[] = { K_STRING, K_I64, K_STRING, K_BOOL };
static const uint8_t sig_1d05bb2f[] = { K_I32 };
static const uint8_t sig_21c3a373[] = { K_I32, K_STRING };
static const uint8_t sig_23de2174[] = { K_STRING };
static const uint8_t sig_310a1ee4[] = { K_I32, K_I32, K_I32, K_I32, K_STRING };
static const uint8_t sig_312ae20f[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_32c4a218[] = { K_STRING };
static const uint8_t sig_34c8d939[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_34eb1935[] = { K_STRING };
static const uint8_t sig_3532f0f6[] = { K_STRING, K_I32, K_PTR };
static const uint8_t sig_35b707c6[] = { K_I32, K_I32 };
static const uint8_t sig_36863995[] = { K_I32, K_STRING };
static const uint8_t sig_39871f61[] = { K_I32, K_I64, K_STRING, K_I32 };
static const uint8_t sig_3afd980b[] = { K_I64, K_I32 };
static const uint8_t sig_3be360b7[] = { K_STRING };
static const uint8_t sig_3c4b0c37[] = { K_STRING };
static const uint8_t sig_446f0300[] = { K_I64, K_STRING };
static const uint8_t sig_448d7966[] = { K_I32, K_STRING, K_I32 };
static const uint8_t sig_455eed47[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_476a9320[] = { K_I64, K_I32 };
static const uint8_t sig_4a12ba9a[] = { K_BOOL, K_STRING, K_I32 };
static const uint8_t sig_4b32b884[] = { K_I32, K_I32 };
static const uint8_t sig_4c8bebfe[] = { K_I64, K_U32, K_I32 };
static const uint8_t sig_4ca61f26[] = { K_STRING };
static const uint8_t sig_4fbacf0f[] = { K_I32, K_STRING, K_STRING };
static const uint8_t sig_5066fb86[] = { K_I64, K_I32 };
static const uint8_t sig_5196fb81[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_52349d32[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_54a3437b[] = { K_STRING };
static const uint8_t sig_579d1d26[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_580b78c9[] = { K_STRING };
static const uint8_t sig_5bcc75d2[] = { K_I32, K_I64, K_U32, K_STRING };
static const uint8_t sig_5f946af7[] = { K_STRING, K_I32, K_I64 };
static const uint8_t sig_606d9bf0[] = { K_STRING };
static const uint8_t sig_6075e4e2[] = { K_I32, K_U32, K_I32 };
static const uint8_t sig_64501446[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_65ee2168[] = { K_I64, K_I32 };
static const uint8_t sig_65f70959[] = { K_I64, K_I32 };
static const uint8_t sig_688aab7a[] = { K_BOOL };
static const uint8_t sig_68ff1508[] = { K_I32, K_STRING, K_STRING };
static const uint8_t sig_6a616c34[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_6b03fa5e[] = { K_STRING };
static const uint8_t sig_6e47d125[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_6e78460c[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_72e87e0e[] = { K_I32, K_U32, K_I32, K_I32 };
static const uint8_t sig_73b4bea1[] = { K_STRING };
static const uint8_t sig_74539b18[] = { K_STRING };
static const uint8_t sig_7489ca5d[] = { K_STRING };
static const uint8_t sig_770787e9[] = { K_STRING, K_I32 };
static const uint8_t sig_794be02e[] = { K_I32, K_I32, K_I64, K_STRING, K_STRING };
static const uint8_t sig_7adc0fb8[] = { K_STRING, K_BOOL, K_I32 };
static const uint8_t sig_7bd24bb4[] = { K_I32, K_STRING, K_I32 };
static const uint8_t sig_7c1cba6e[] = { K_I64, K_I32 };
static const uint8_t sig_7ea9c705[] = { K_STRING };
static const uint8_t sig_816b0f14[] = { K_U32, K_STRING };
static const uint8_t sig_851184ec[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_8520bfc8[] = { K_BOOL };
static const uint8_t sig_85616807[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_85e9ac7a[] = { K_I64, K_I32, K_I32 };
static const uint8_t sig_8853ad09[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_895e8ab0[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_8aba10df[] = { K_STRING, K_STRING };
static const uint8_t sig_8d8fa28d[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_90266be2[] = { K_STRING };
static const uint8_t sig_90c2b5ef[] = { K_I32, K_I32, K_I32, K_I32 };
static const uint8_t sig_90de06be[] = { K_I64, K_I32, K_I32, K_STRING };
static const uint8_t sig_9139a1d3[] = { K_I64, K_I32 };
static const uint8_t sig_955d4eb0[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_9654f16e[] = { K_I32, K_I32 };
static const uint8_t sig_97917c79[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_97db7d9b[] = { K_I64, K_I64, K_I64, K_I64 };
static const uint8_t sig_98a03b8c[] = { K_I64, K_I32 };
static const uint8_t sig_9aa9f95a[] = { K_STRING };
static const uint8_t sig_a177b4b8[] = { K_I32, K_STRING };
static const uint8_t sig_a65f8fb2[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_a76280d3[] = { K_I32, K_I64, K_STRING, K_I32 };
static const uint8_t sig_ab15bce2[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_aed79a1b[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_b04c14a6[] = { K_STRING };
static const uint8_t sig_b2a2b017[] = { K_STRING };
static const uint8_t sig_b4507b7e[] = { K_I32, K_I32, K_STRING };
static const uint8_t sig_b88808a6[] = { K_I32, K_STRING };
static const uint8_t sig_b8b4e4dd[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_b8d3ce6e[] = { K_I32, K_I64, K_STRING, K_I32 };
static const uint8_t sig_b98ae6e5[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_b9c77f17[] = { K_I32, K_I32, K_STRING };
static const uint8_t sig_baece993[] = { K_I32, K_I64 };
static const uint8_t sig_bd3cc8cc[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_c03a65b8[] = { K_I64, K_I32, K_BOOL };
static const uint8_t sig_c1fd4298[] = { K_I32, K_I32, K_STRING };
static const uint8_t sig_c2c7c882[] = { K_I32, K_I32, K_STRING, K_I32, K_STRING, K_STRING, K_I32, K_BOOL, K_I32, K_BOOL };
static const uint8_t sig_c91dd316[] = { K_I64, K_STRING };
static const uint8_t sig_cba6d00a[] = { K_STRING };
static const uint8_t sig_cd02c754[] = { K_STRING };
static const uint8_t sig_cdb5ad05[] = { K_I64, K_U32, K_I32, K_STRING };
static const uint8_t sig_cff75c94[] = { K_STRING, K_I32 };
static const uint8_t sig_d0132584[] = { K_I32 };
static const uint8_t sig_d09ab410[] = { K_I64, K_I64 };
static const uint8_t sig_d49d8180[] = { K_I64, K_U32, K_I32 };
static const uint8_t sig_d6dcf8a7[] = { K_STRING };
static const uint8_t sig_d79273f7[] = { K_I32, K_STRING };
static const uint8_t sig_d937eb26[] = { K_I32, K_I64, K_STRING };
static const uint8_t sig_d9f8c40b[] = { K_I64, K_I32 };
static const uint8_t sig_db5a55c6[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_ddf79f4b[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_e2dff279[] = { K_I64, K_I32, K_I32, K_STRING, K_STRING };
static const uint8_t sig_e3a53276[] = { K_I64, K_I32, K_STRING };
static const uint8_t sig_e4cebdab[] = { K_I64, K_U32, K_I32, K_STRING };
static const uint8_t sig_e51b94d9[] = { K_I64, K_I32 };
static const uint8_t sig_e5b200c0[] = { K_I32, K_STRING };
static const uint8_t sig_e5f4a3d7[] = { K_I32, K_I64, K_U32, K_STRING };
static const uint8_t sig_e64d0c2e[] = { K_I64, K_STRING };
static const uint8_t sig_e78bba58[] = { K_I64, K_STRING };
static const uint8_t sig_e8cc71ab[] = { K_I32, K_STRING };
static const uint8_t sig_e9672af8[] = { K_I32, K_I64 };
static const uint8_t sig_e980b57e[] = { K_STRING, K_I32, K_I32, K_STRING, K_I32, K_I32, K_I32, K_BOOL };
static const uint8_t sig_ea5c6051[] = { K_I32, K_I32 };
static const uint8_t sig_ea875a5c[] = { K_I32, K_I32, K_STRING, K_I32, K_STRING, K_STRING, K_I32, K_BOOL, K_I32, K_BOOL };
static const uint8_t sig_ec0d20b9[] = { K_U32, K_STRING };
static const uint8_t sig_eceb3ba2[] = { K_STRING };
static const uint8_t sig_ef6865b0[] = { K_I32, K_I64, K_I32, K_STRING };

static const be_sig g_sigs[] = {
    { 0x002B66FCu, 3u, R_VOID, sig_002b66fc },
    { 0x01470E5Eu, 4u, R_VOID, sig_01470e5e },
    { 0x065DF000u, 1u, R_VOID, sig_065df000 },
    { 0x08ECDDDFu, 4u, R_VOID, sig_08ecdddf },
    { 0x0A99E99Fu, 3u, R_VOID, sig_0a99e99f },
    { 0x0B3133AEu, 3u, R_VOID, sig_0b3133ae },
    { 0x0BD88296u, 4u, R_VOID, sig_0bd88296 },
    { 0x0C269F46u, 1u, R_VOID, sig_0c269f46 },
    { 0x0F44C8FEu, 5u, R_VOID, sig_0f44c8fe },
    { 0x0F65A469u, 1u, R_VOID, sig_0f65a469 },
    { 0x0F9CCFFCu, 3u, R_VOID, sig_0f9ccffc },
    { 0x135F063Fu, 3u, R_VOID, sig_135f063f },
    { 0x142D788Bu, 3u, R_VOID, sig_142d788b },
    { 0x14D355D2u, 2u, R_VOID, sig_14d355d2 },
    { 0x15F9825Cu, 1u, R_VOID, sig_15f9825c },
    { 0x180A288Au, 4u, R_VOID, sig_180a288a },
    { 0x187708F8u, 2u, R_VOID, sig_187708f8 },
    { 0x19F1A910u, 3u, R_VOID, sig_19f1a910 },
    { 0x1BDBE05Du, 4u, R_VOID, sig_1bdbe05d },
    { 0x1D05BB2Fu, 1u, R_VOID, sig_1d05bb2f },
    { 0x21C3A373u, 2u, R_VOID, sig_21c3a373 },
    { 0x23DE2174u, 1u, R_VOID, sig_23de2174 },
    { 0x310A1EE4u, 5u, R_VOID, sig_310a1ee4 },
    { 0x312AE20Fu, 3u, R_VOID, sig_312ae20f },
    { 0x32C4A218u, 1u, R_VOID, sig_32c4a218 },
    { 0x34C8D939u, 3u, R_VOID, sig_34c8d939 },
    { 0x34EB1935u, 1u, R_VOID, sig_34eb1935 },
    { 0x3532F0F6u, 3u, R_VOID, sig_3532f0f6 },
    { 0x35B707C6u, 2u, R_VOID, sig_35b707c6 },
    { 0x36863995u, 2u, R_VOID, sig_36863995 },
    { 0x39871F61u, 4u, R_VOID, sig_39871f61 },
    { 0x3AFD980Bu, 2u, R_VOID, sig_3afd980b },
    { 0x3BE360B7u, 1u, R_VOID, sig_3be360b7 },
    { 0x3C4B0C37u, 1u, R_VOID, sig_3c4b0c37 },
    { 0x446F0300u, 2u, R_VOID, sig_446f0300 },
    { 0x448D7966u, 3u, R_VOID, sig_448d7966 },
    { 0x455EED47u, 3u, R_VOID, sig_455eed47 },
    { 0x476A9320u, 2u, R_VOID, sig_476a9320 },
    { 0x4A12BA9Au, 3u, R_VOID, sig_4a12ba9a },
    { 0x4B32B884u, 2u, R_VOID, sig_4b32b884 },
    { 0x4C8BEBFEu, 3u, R_VOID, sig_4c8bebfe },
    { 0x4CA61F26u, 1u, R_VOID, sig_4ca61f26 },
    { 0x4FBACF0Fu, 3u, R_VOID, sig_4fbacf0f },
    { 0x5066FB86u, 2u, R_VOID, sig_5066fb86 },
    { 0x5196FB81u, 3u, R_VOID, sig_5196fb81 },
    { 0x52349D32u, 3u, R_VOID, sig_52349d32 },
    { 0x54A3437Bu, 1u, R_VOID, sig_54a3437b },
    { 0x579D1D26u, 3u, R_VOID, sig_579d1d26 },
    { 0x580B78C9u, 1u, R_VOID, sig_580b78c9 },
    { 0x5BCC75D2u, 4u, R_VOID, sig_5bcc75d2 },
    { 0x5F946AF7u, 3u, R_VOID, sig_5f946af7 },
    { 0x606D9BF0u, 1u, R_VOID, sig_606d9bf0 },
    { 0x6075E4E2u, 3u, R_STRING, sig_6075e4e2 },
    { 0x64501446u, 3u, R_VOID, sig_64501446 },
    { 0x65EE2168u, 2u, R_VOID, sig_65ee2168 },
    { 0x65F70959u, 2u, R_VOID, sig_65f70959 },
    { 0x688AAB7Au, 1u, R_VOID, sig_688aab7a },
    { 0x68FF1508u, 3u, R_VOID, sig_68ff1508 },
    { 0x6A616C34u, 3u, R_VOID, sig_6a616c34 },
    { 0x6B03FA5Eu, 1u, R_VOID, sig_6b03fa5e },
    { 0x6E47D125u, 3u, R_VOID, sig_6e47d125 },
    { 0x6E78460Cu, 3u, R_VOID, sig_6e78460c },
    { 0x72E87E0Eu, 4u, R_VOID, sig_72e87e0e },
    { 0x73B4BEA1u, 1u, R_VOID, sig_73b4bea1 },
    { 0x74539B18u, 1u, R_VOID, sig_74539b18 },
    { 0x7489CA5Du, 1u, R_VOID, sig_7489ca5d },
    { 0x76CB0968u, 0u, R_VOID, NULL },
    { 0x770787E9u, 2u, R_VOID, sig_770787e9 },
    { 0x794BE02Eu, 5u, R_VOID, sig_794be02e },
    { 0x7ADC0FB8u, 3u, R_VOID, sig_7adc0fb8 },
    { 0x7BD24BB4u, 3u, R_VOID, sig_7bd24bb4 },
    { 0x7C1CBA6Eu, 2u, R_VOID, sig_7c1cba6e },
    { 0x7EA9C705u, 1u, R_VOID, sig_7ea9c705 },
    { 0x816B0F14u, 2u, R_VOID, sig_816b0f14 },
    { 0x851184ECu, 3u, R_VOID, sig_851184ec },
    { 0x8520BFC8u, 1u, R_VOID, sig_8520bfc8 },
    { 0x85616807u, 3u, R_VOID, sig_85616807 },
    { 0x85E9AC7Au, 3u, R_VOID, sig_85e9ac7a },
    { 0x8853AD09u, 3u, R_VOID, sig_8853ad09 },
    { 0x895E8AB0u, 3u, R_VOID, sig_895e8ab0 },
    { 0x8ABA10DFu, 2u, R_VOID, sig_8aba10df },
    { 0x8D8FA28Du, 3u, R_VOID, sig_8d8fa28d },
    { 0x90266BE2u, 1u, R_VOID, sig_90266be2 },
    { 0x90C2B5EFu, 4u, R_VOID, sig_90c2b5ef },
    { 0x90DE06BEu, 4u, R_VOID, sig_90de06be },
    { 0x9139A1D3u, 2u, R_VOID, sig_9139a1d3 },
    { 0x955D4EB0u, 3u, R_VOID, sig_955d4eb0 },
    { 0x9654F16Eu, 2u, R_VOID, sig_9654f16e },
    { 0x97917C79u, 3u, R_VOID, sig_97917c79 },
    { 0x97DB7D9Bu, 4u, R_VOID, sig_97db7d9b },
    { 0x98A03B8Cu, 2u, R_VOID, sig_98a03b8c },
    { 0x9AA9F95Au, 1u, R_VOID, sig_9aa9f95a },
    { 0xA177B4B8u, 2u, R_VOID, sig_a177b4b8 },
    { 0xA2447A73u, 0u, R_VOID, NULL },
    { 0xA65F8FB2u, 3u, R_VOID, sig_a65f8fb2 },
    { 0xA76280D3u, 4u, R_VOID, sig_a76280d3 },
    { 0xAB0F6A29u, 0u, R_VOID, NULL },
    { 0xAB15BCE2u, 3u, R_VOID, sig_ab15bce2 },
    { 0xAED79A1Bu, 3u, R_VOID, sig_aed79a1b },
    { 0xB04C14A6u, 1u, R_VOID, sig_b04c14a6 },
    { 0xB2A2B017u, 1u, R_VOID, sig_b2a2b017 },
    { 0xB4507B7Eu, 3u, R_VOID, sig_b4507b7e },
    { 0xB88808A6u, 2u, R_VOID, sig_b88808a6 },
    { 0xB8B4E4DDu, 3u, R_VOID, sig_b8b4e4dd },
    { 0xB8D3CE6Eu, 4u, R_VOID, sig_b8d3ce6e },
    { 0xB98AE6E5u, 3u, R_VOID, sig_b98ae6e5 },
    { 0xB9C77F17u, 3u, R_VOID, sig_b9c77f17 },
    { 0xBAECE993u, 2u, R_VOID, sig_baece993 },
    { 0xBD3CC8CCu, 3u, R_VOID, sig_bd3cc8cc },
    { 0xC03A65B8u, 3u, R_VOID, sig_c03a65b8 },
    { 0xC1FD4298u, 3u, R_VOID, sig_c1fd4298 },
    { 0xC2C7C882u, 10u, R_VOID, sig_c2c7c882 },
    { 0xC91DD316u, 2u, R_VOID, sig_c91dd316 },
    { 0xCBA6D00Au, 1u, R_VOID, sig_cba6d00a },
    { 0xCD02C754u, 1u, R_VOID, sig_cd02c754 },
    { 0xCDB5AD05u, 4u, R_VOID, sig_cdb5ad05 },
    { 0xCFF75C94u, 2u, R_VOID, sig_cff75c94 },
    { 0xD0132584u, 1u, R_VOID, sig_d0132584 },
    { 0xD09AB410u, 2u, R_VOID, sig_d09ab410 },
    { 0xD49D8180u, 3u, R_VOID, sig_d49d8180 },
    { 0xD6DCF8A7u, 1u, R_VOID, sig_d6dcf8a7 },
    { 0xD79273F7u, 2u, R_VOID, sig_d79273f7 },
    { 0xD937EB26u, 3u, R_VOID, sig_d937eb26 },
    { 0xD9F8C40Bu, 2u, R_VOID, sig_d9f8c40b },
    { 0xDB5A55C6u, 3u, R_VOID, sig_db5a55c6 },
    { 0xDDF79F4Bu, 3u, R_VOID, sig_ddf79f4b },
    { 0xE2DFF279u, 5u, R_VOID, sig_e2dff279 },
    { 0xE3A53276u, 3u, R_VOID, sig_e3a53276 },
    { 0xE4CEBDABu, 4u, R_VOID, sig_e4cebdab },
    { 0xE51B94D9u, 2u, R_VOID, sig_e51b94d9 },
    { 0xE5B200C0u, 2u, R_VOID, sig_e5b200c0 },
    { 0xE5F4A3D7u, 4u, R_VOID, sig_e5f4a3d7 },
    { 0xE64D0C2Eu, 2u, R_VOID, sig_e64d0c2e },
    { 0xE78BBA58u, 2u, R_VOID, sig_e78bba58 },
    { 0xE8CC71ABu, 2u, R_VOID, sig_e8cc71ab },
    { 0xE9672AF8u, 2u, R_VOID, sig_e9672af8 },
    { 0xE980B57Eu, 8u, R_VOID, sig_e980b57e },
    { 0xEA5C6051u, 2u, R_VOID, sig_ea5c6051 },
    { 0xEA875A5Cu, 10u, R_VOID, sig_ea875a5c },
    { 0xEC0D20B9u, 2u, R_VOID, sig_ec0d20b9 },
    { 0xECEB3BA2u, 1u, R_VOID, sig_eceb3ba2 },
    { 0xEEC5D7CAu, 0u, R_VOID, NULL },
    { 0xEF6865B0u, 4u, R_VOID, sig_ef6865b0 },
};


#define BE_SIG_COUNT (sizeof(g_sigs) / sizeof(g_sigs[0]))

static const be_sig *be_sig_find(uint32_t proto_id) {
    size_t lo = 0, hi = BE_SIG_COUNT;
    while (lo < hi) {
        size_t mid = lo + (hi - lo) / 2u;
        if (g_sigs[mid].proto_id == proto_id) return &g_sigs[mid];
        if (g_sigs[mid].proto_id < proto_id) lo = mid + 1u;
        else hi = mid;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* one closure                                                        */
/* ------------------------------------------------------------------ */

typedef struct be_closure_ctx {
    uint64_t token;
    uint32_t proto_id;
    uint16_t argc;
    uint8_t ret_kind;
    be_ffi_cif cif;
    be_ffi_type **arg_types;
    void *closure;
    void *code;
} be_closure_ctx;

static be_ffi_type *be_ffi_type_for(uint8_t kind) {
    switch (kind) {
    case K_I32: return g_ffi.t_i32;
    case K_U32: return g_ffi.t_u32;
    case K_I64: return g_ffi.t_i64;
    case K_U64: return g_ffi.t_u64;
    case K_BOOL: return g_ffi.t_u8;
    case K_F32: return g_ffi.t_f32;
    case K_F64: return g_ffi.t_f64;
    case K_STRING: return g_ffi.t_ptr;
    case K_PTR: return g_ffi.t_ptr;
    default: return NULL;
    }
}

static be_value be_ffi_arg_value(uint8_t kind, void *slot) {
    switch (kind) {
    case K_I32:
        return be_value_i32(*(int32_t *)slot);
    case K_U32:
        return be_value_u32(*(uint32_t *)slot);
    case K_I64:
        return be_value_i64(*(int64_t *)slot);
    case K_U64:
        return be_value_u64(*(uint64_t *)slot);
    case K_BOOL:
        return be_value_bool(*(uint8_t *)slot != 0u);
    case K_F32:
        return be_value_f32(*(float *)slot);
    case K_F64:
        return be_value_f64(*(double *)slot);
    case K_STRING: {
        const char *s = *(const char **)slot;
        return be_value_str(s, s ? (uint32_t)strlen(s) : 0u);
    }
    case K_PTR:
        return be_value_ptr(*(void **)slot);
    default:
        return be_value_void();
    }
}

/*
 * libffi closure body.  Runs on whatever thread the real library used.
 * Converts the C arguments into be_value[] and calls be_callbacks_send().
 * For the single string-returning proto it stores the NUL-terminated buffer
 * owned by server/callbacks.c in the return slot; that buffer stays valid
 * until the next callback on this thread (frozen contract).
 */
static void be_ffi_closure_body(be_ffi_cif *cif, void *ret, void **args,
                                void *user) {
    be_closure_ctx *ctx = (be_closure_ctx *)user;
    be_value stack_values[16];
    be_value *values = stack_values;
    uint16_t i;
    be_value result;

    (void)cif;
    if (!ctx) {
        if (ctx == NULL && ret != NULL) {
            /* Nothing sensible to return; leave the slot untouched only for a
             * void proto.  A string proto must get NULL. */
        }
        return;
    }
    if (ctx->argc > 16u) {
        values = (be_value *)calloc(ctx->argc, sizeof(*values));
        if (!values) {
            if (ctx->ret_kind == R_STRING && ret) *(const char **)ret = NULL;
            return;
        }
    }
    {
        const be_sig *sig = be_sig_find(ctx->proto_id);
        if (sig) {
            for (i = 0; i < ctx->argc; i++) {
                values[i] = be_ffi_arg_value(sig->kinds[i], args[i]);
            }
        }
    }

    result = be_value_void();
    if (ctx->ret_kind == R_STRING) {
        if (be_callbacks_send(ctx->token, ctx->proto_id, values, ctx->argc, 1,
                              &result) == 0 &&
            result.kind == BE_VAL_STRING && result.v.str) {
            if (ret) *(const char **)ret = result.v.str;
        } else {
            if (ret) *(const char **)ret = NULL;
        }
        be_value_release(&result);
    } else {
        (void)be_callbacks_send(ctx->token, ctx->proto_id, values, ctx->argc, 0,
                                NULL);
    }

    if (values != stack_values) free(values);
}

/* ------------------------------------------------------------------ */
/* public: make/release a closure                                     */
/* ------------------------------------------------------------------ */

static int be_ctx_register(void *code, be_closure_ctx *ctx);
static be_closure_ctx *be_ctx_take(void *code);

int be_generated_make_closure(uint64_t token, uint32_t proto_id, void *user,
                              void **out_fn) {
    const be_sig *sig;
    be_closure_ctx *ctx;
    be_ffi_type *rtype;
    uint16_t i;
    unsigned st;

    (void)user;
    if (out_fn) *out_fn = NULL;
    if (!out_fn) return BE_ERR_BAD_VALUE;
    if (proto_id == 0u) return BE_ERR_CALLBACK;

    pthread_once(&g_ffi_once, be_ffi_init_once);
    if (!g_ffi.ready) return BE_ERR_UNSUPPORTED;

    sig = be_sig_find(proto_id);
    if (!sig) {
        fprintf(stderr, "[be-server] no callback signature for proto 0x%08X\n",
                (unsigned)proto_id);
        return BE_ERR_UNSUPPORTED;
    }

    ctx = (be_closure_ctx *)calloc(1, sizeof(*ctx));
    if (!ctx) return BE_ERR_INTERNAL;
    ctx->token = token;
    ctx->proto_id = proto_id;
    ctx->argc = sig->argc;
    ctx->ret_kind = sig->ret_kind;

    if (sig->argc) {
        ctx->arg_types = (be_ffi_type **)calloc(sig->argc,
                                                sizeof(*ctx->arg_types));
        if (!ctx->arg_types) {
            free(ctx);
            return BE_ERR_INTERNAL;
        }
        for (i = 0; i < sig->argc; i++) {
            ctx->arg_types[i] = be_ffi_type_for(sig->kinds[i]);
            if (!ctx->arg_types[i]) {
                free(ctx->arg_types);
                free(ctx);
                return BE_ERR_UNSUPPORTED;
            }
        }
    }

    rtype = (sig->ret_kind == R_STRING) ? g_ffi.t_ptr : g_ffi.t_void;
    st = g_ffi.prep_cif(&ctx->cif, BE_FFI_UNIX64, sig->argc, rtype,
                        ctx->arg_types);
    if (st != BE_FFI_OK) {
        fprintf(stderr, "[be-server] ffi_prep_cif(proto 0x%08X) failed: %u\n",
                (unsigned)proto_id, st);
        free(ctx->arg_types);
        free(ctx);
        return BE_ERR_UNSUPPORTED;
    }

    ctx->closure = g_ffi.closure_alloc(256u, &ctx->code);
    if (!ctx->closure || !ctx->code) {
        free(ctx->arg_types);
        free(ctx);
        return BE_ERR_INTERNAL;
    }
    st = g_ffi.prep_closure_loc(ctx->closure, &ctx->cif, be_ffi_closure_body,
                                ctx, ctx->code);
    if (st != BE_FFI_OK) {
        fprintf(stderr,
                "[be-server] ffi_prep_closure_loc(proto 0x%08X) failed: %u\n",
                (unsigned)proto_id, st);
        g_ffi.closure_free(ctx->closure);
        free(ctx->arg_types);
        free(ctx);
        return BE_ERR_UNSUPPORTED;
    }

    if (be_ctx_register(ctx->code, ctx) != 0) {
        g_ffi.closure_free(ctx->closure);
        free(ctx->arg_types);
        free(ctx);
        return BE_ERR_INTERNAL;
    }
    *out_fn = ctx->code;
    return 0;
}


/* ------------------------------------------------------------------ */
/* code pointer -> context registry (for CALLBACK_RELEASE)            */
/* ------------------------------------------------------------------ */

typedef struct be_ctx_node {
    struct be_ctx_node *next;
    void *code;
    be_closure_ctx *ctx;
} be_ctx_node;

static pthread_mutex_t g_ctx_mu = PTHREAD_MUTEX_INITIALIZER;
static be_ctx_node *g_ctx_list;

static int be_ctx_register(void *code, be_closure_ctx *ctx) {
    be_ctx_node *n = (be_ctx_node *)malloc(sizeof(*n));
    if (!n) return -1;
    n->code = code;
    n->ctx = ctx;
    pthread_mutex_lock(&g_ctx_mu);
    n->next = g_ctx_list;
    g_ctx_list = n;
    pthread_mutex_unlock(&g_ctx_mu);
    return 0;
}

static be_closure_ctx *be_ctx_take(void *code) {
    be_ctx_node **pp;
    be_closure_ctx *ctx = NULL;
    pthread_mutex_lock(&g_ctx_mu);
    pp = &g_ctx_list;
    while (*pp) {
        if ((*pp)->code == code) {
            be_ctx_node *n = *pp;
            *pp = n->next;
            ctx = n->ctx;
            free(n);
            break;
        }
        pp = &(*pp)->next;
    }
    pthread_mutex_unlock(&g_ctx_mu);
    return ctx;
}

/* Used by server/callbacks.c to drop a cached closure (CALLBACK_RELEASE). */
void be_ffi_closure_release(void *fn) {
    be_closure_ctx *ctx;
    if (!fn) return;
    ctx = be_ctx_take(fn);
    if (!ctx) return;
    if (g_ffi.closure_free && ctx->closure) g_ffi.closure_free(ctx->closure);
    free(ctx->arg_types);
    free(ctx);
}
