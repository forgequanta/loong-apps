/*
 * server/callbacks.h -- FROZEN server-side callback bridge.
 *
 * Owner: T00.  Implementation owners: T04 (server/callbacks.c,
 * server/ffi_closure.c) and T03 (generated closure bodies in
 * generated/server_dispatch.c).
 *
 * How a token becomes a native function pointer
 * ---------------------------------------------
 *  1. The proxy encodes a callback argument as BE_VAL_U64 token (the u64
 *     token allocated by proxy/callbacks.h).
 *  2. Generated server dispatch sees a callback argument and calls
 *     be_callbacks_token_to_fn(token, proto_id, &fn).  If this token has no
 *     closure yet, T04 creates one with be_generated_make_closure() (libffi
 *     or static trampoline) and caches token -> fn.
 *  3. The real library invokes fn from any thread.  The generated closure
 *     body converts its C arguments to be_value[] and calls
 *     be_callbacks_send(token, proto_id, args, argc, want_result, &result).
 *  4. be_callbacks_send writes a CALLBACK message.  For protos that return
 *     a string (browserEnginePlayerBufCallback) it waits for
 *     CALLBACK_RESULT and stores the string in a thread-local buffer whose
 *     pointer the closure returns; otherwise it returns immediately.
 *
 * Threading and reentrancy
 * ------------------------
 *  - Closures run on library threads, never on the server's request loop
 *    thread.  All socket writes share the connection write mutex.
 *  - While waiting for CALLBACK_RESULT the server must continue to read
 *    nested REQUESTs (JS may call back into the library from the callback).
 *    T02/T04 implement this; a callback that cannot make progress must fail
 *    with BE_ERR_BUSY rather than deadlock.
 *  - Tokens are process-lifetime by default.  The proxy may release one with
 *    BE_FN_ID_CALLBACK_RELEASE; T02 routes that control request to
 *    be_callbacks_release().
 */

#ifndef BE_SERVER_CALLBACKS_H
#define BE_SERVER_CALLBACKS_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t be_server_callback_token;

/* ------------------------------------------------------------------ */
/* closure registry                                                    */
/* ------------------------------------------------------------------ */

/* Get (creating if needed) the native function pointer for token/proto.
 * Returns 0 and *out_fn != NULL, or negative BE_ERR_*. */
int be_callbacks_token_to_fn(uint64_t token, uint32_t proto_id, void **out_fn);

/* Drop the closure for a token.  Safe if absent (BE_ERR_NOT_FOUND).  Do not
 * release a token while the library may still call it. */
int be_callbacks_release(uint64_t token);

size_t be_callbacks_count(void);
void be_callbacks_reset(void);

/* Implemented by T03 in generated/server_dispatch.c.  Creates a callable
 * function pointer with the exact prototype of proto_id.  The closure's
 * user data must round-trip token and proto_id to be_callbacks_send(). */
int be_generated_make_closure(uint64_t token, uint32_t proto_id, void *user,
                              void **out_fn);

/* ------------------------------------------------------------------ */
/* sending a CALLBACK                                                  */
/* ------------------------------------------------------------------ */

/* Encode and send CALLBACK {u64 token, u32 proto_id, u32 argc, values...}.
 *
 * want_result  nonzero only for protos whose C return type is a string.
 * result       on success with want_result, receives a BE_VAL_STRING whose
 *              storage is owned by a thread-local cache in T04 and remains
 *              valid until the next callback on the same thread.  The
 *              generated closure returns result.v.str to the library.
 *
 * Returns 0 on success (even if the proxy had no handler for the token),
 * or negative BE_ERR_TIMEOUT / BE_ERR_DISCONNECTED / BE_ERR_BUSY.
 */
int be_callbacks_send(uint64_t token, uint32_t proto_id, const be_value *args,
                      uint32_t argc, int want_result, be_value *result);

/* Same, but with an explicit timeout in milliseconds (0 = default). */
int be_callbacks_send_timeout(uint64_t token, uint32_t proto_id,
                              const be_value *args, uint32_t argc,
                              int want_result, be_value *result,
                              uint32_t timeout_ms);

/* ------------------------------------------------------------------ */
/* logging trampolines used by global_init                             */
/* ------------------------------------------------------------------ */

/* The server must install its own log/event callbacks before calling
 * browser_engine_global_init().  These are ordinary C functions with the
 * real prototypes; T02 passes them to the library.  They forward to the
 * proxy as CALLBACK messages using reserved pseudo-tokens:
 *   BE_SERVER_TOKEN_LOG   (uint64)-1
 *   BE_SERVER_TOKEN_EVENT (uint64)-2
 * or simply log to stderr when no client is connected yet. */
#define BE_SERVER_TOKEN_LOG ((uint64_t)~0ull)
#define BE_SERVER_TOKEN_EVENT ((uint64_t)~0ull - 1ull)

void be_server_on_log(uint32_t level, const char *message);
void be_server_on_event(int32_t type, const char *message, int32_t code);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_SERVER_CALLBACKS_H */
