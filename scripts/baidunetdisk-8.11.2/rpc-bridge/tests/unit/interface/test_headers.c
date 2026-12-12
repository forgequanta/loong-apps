/*
 * T00: compile-time contract test for every frozen public header.
 *
 * This file intentionally includes all public headers together (both proxy
 * and server sides) to catch conflicting declarations, missing includes and
 * macro redefinitions.  test_headers.sh compiles it with zig cc for:
 *   - loongarch64-linux-gnu  with -DBE_PROXY
 *   - x86_64-linux-gnu.2.28  with -DBE_SERVER
 */

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/runtime.h"
#include "proxy/callbacks.h"
#include "proxy/special.h"
#include "proxy/adapters.h"
#include "server/runtime.h"
#include "server/callbacks.h"
#include "server/special.h"
#include "server/adapters.h"

/* ---- wire header -------------------------------------------------- */

_Static_assert(BE_HEADER_SIZE == 28u, "header must stay 28 bytes");
_Static_assert(sizeof(be_msg_header) == 28u, "be_msg_header must be packed");
_Static_assert(BE_PROTOCOL_MAGIC == 0x42454E31u, "magic must be BEN1");
_Static_assert(BE_PROTOCOL_VERSION == 1u, "protocol version");
_Static_assert(BE_MAX_MESSAGE == 16u * 1024u * 1024u, "16 MiB cap");

/* ---- message types ------------------------------------------------ */

_Static_assert(BE_MSG_REQUEST == 1, "REQUEST");
_Static_assert(BE_MSG_RESPONSE == 2, "RESPONSE");
_Static_assert(BE_MSG_CALLBACK == 3, "CALLBACK");
_Static_assert(BE_MSG_CALLBACK_RESULT == 4, "CALLBACK_RESULT");
_Static_assert(BE_MSG_ERROR == 5, "ERROR");

/* ---- reserved ids ------------------------------------------------- */

_Static_assert((BE_FN_ID_HANDSHAKE & BE_FN_ID_RESERVED_MASK) == BE_FN_ID_RESERVED_MASK,
               "handshake id is reserved");
_Static_assert(BE_FN_ID_PING != BE_FN_ID_HANDSHAKE, "distinct control ids");

/* ---- errors ------------------------------------------------------- */

_Static_assert(BE_OK == 0, "OK is zero");
_Static_assert(BE_ERR_PROTOCOL < 0, "transport errors are negative");
_Static_assert(BE_BROWSER_ERROR_UNKNOWN_FN >= BE_BROWSER_ERROR_BASE,
               "browser error space");

/* ---- values ------------------------------------------------------- */

_Static_assert(BE_VAL_VOID == 0, "void kind");
_Static_assert(BE_VAL_FREE_STR > BE_VAL_STRING, "free_str is distinct");
_Static_assert(sizeof(be_value) >= 24, "be_value must carry 64-bit scalars");
_Static_assert(sizeof(((be_value *)0)->v.i64) == 8, "i64 storage");

/* ---- trace layers ------------------------------------------------- */

_Static_assert(BE_TRACE_LAYER_PROXY_WIRE == 1, "proxy-wire layer");
_Static_assert(BE_TRACE_LAYER_SERVER_C == 4, "server-c layer");

/* ---- functions referenced with their declared prototypes ---------- */
/* Taking addresses here fails to compile if a declaration is malformed or
 * changes type between proxy/server headers.  The test does not link. */

static int (*const fn_be_client_call)(be_client *, uint32_t, be_value *,
                                      uint32_t, be_value *) = be_client_call;
static int (*const fn_be_client_connect)(be_client *) = be_client_connect;
static void (*const fn_be_client_close)(be_client *) = be_client_close;
static int (*const fn_be_client_handshake)(be_client *, const char *,
                                           const char *, char **, int *) =
    be_client_handshake;
static int (*const fn_be_callbacks_register)(void *, uint32_t,
                                             be_callback_token *) =
    be_callbacks_register;
static int (*const fn_be_callbacks_handle_message)(const be_msg_header *,
                                                   const uint8_t *, size_t,
                                                   be_writer *) =
    be_callbacks_handle_message;
static int (*const fn_be_register_special)(const char *, be_special_handler,
                                           void *) = be_register_special;
static int (*const fn_be_special_try_call)(uint32_t, const char *,
                                           be_value *, uint32_t, be_value *) =
    be_special_try_call;
static int (*const fn_be_server_run)(const be_server_config *) = be_server_run;
static int (*const fn_be_lib_call)(uint32_t, be_value *, uint32_t, be_value *) =
    be_lib_call;
static int (*const fn_be_dispatch_generated)(uint32_t, be_value *, uint32_t,
                                             be_value *) = be_dispatch_generated;
static int (*const fn_be_callbacks_send)(uint64_t, uint32_t, const be_value *,
                                         uint32_t, int, be_value *) =
    be_callbacks_send;
static int (*const fn_be_generated_make_closure)(uint64_t, uint32_t, void *,
                                                 void **) =
    be_generated_make_closure;

/* ---- inline helpers actually work -------------------------------- */

static be_value make_values(void) {
    be_value v = be_value_i32(-7);
    be_value a[3];
    a[0] = be_value_u64(0x1122334455667788ull);
    a[1] = be_value_free_str("abc", 3);
    a[2] = be_value_inout_i64(-1);
    return (v.kind == BE_VAL_I32 && a[0].v.u64 == 0x1122334455667788ull &&
            a[1].kind == BE_VAL_FREE_STR && (a[2].flags & BE_VAL_F_INOUT))
               ? v
               : be_value_void();
}

int be_interface_test_main(void) {
    be_value v = make_values();
    (void)fn_be_client_call;
    (void)fn_be_client_connect;
    (void)fn_be_client_close;
    (void)fn_be_client_handshake;
    (void)fn_be_callbacks_register;
    (void)fn_be_callbacks_handle_message;
    (void)fn_be_register_special;
    (void)fn_be_special_try_call;
    (void)fn_be_server_run;
    (void)fn_be_lib_call;
    (void)fn_be_dispatch_generated;
    (void)fn_be_callbacks_send;
    (void)fn_be_generated_make_closure;
    return v.kind == BE_VAL_I32 ? 0 : 1;
}
