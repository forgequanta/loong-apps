/*
 * proxy/callbacks.h -- FROZEN proxy-side callback token interface.
 *
 * Owner: T00.  Implementation owner: T04 (proxy/callbacks.c).
 *
 * Lifecycle of a callback token
 * -----------------------------
 *  1. The real app passes a koffi function pointer to a generated wrapper.
 *     The wrapper calls be_callbacks_register(fn_ptr, proto_id, &token).
 *     The registry may reuse an existing token for the same (fn_ptr, proto_id)
 *     pair; otherwise it allocates a new nonzero 64-bit token.
 *  2. The wrapper encodes only the token (as BE_VAL_U64) in the request.
 *  3. The server turns the token into a native callback pointer with a libffi
 *     closure (T04 server side).  When the library invokes it, the server
 *     sends CALLBACK {u64 token, u32 proto_id, u32 argc, values...}.
 *  4. The proxy reader thread calls be_callbacks_handle_message(), which
 *     looks up the token and invokes the generated per-proto decoder
 *     be_generated_callback_invoke() with the original function pointer.
 *  5. For the one proto that returns a string
 *     (browserEnginePlayerBufCallback), the invoker writes the result and
 *     handle_message returns BE_CALLBACK_REPLY so the reader sends
 *     CALLBACK_RESULT.
 *  6. be_callbacks_unregister(token) is called when the JS side drops the
 *     callback (or at process teardown).  Tokens are never reused after
 *     unregister; the server may keep its closure until exit (bounded leak)
 *     or release it via BE_FN_ID_CALLBACK_RELEASE.
 *
 * Threading
 * ---------
 *  - The library may invoke callbacks from arbitrary threads.
 *  - Mode BE_CB_THREAD_INLINE invokes the JS function on the reader thread
 *    (lowest latency; requires the JS side to be thread-safe).
 *  - Mode BE_CB_THREAD_MAIN queues the callback and calls the JS function
 *    from be_callbacks_pump_main(), which the Electron main loop must call
 *    periodically (T05 provides the pump hook).
 *  - The default is INLINE; T04 must prove it with the real koffi runtime
 *    and switch to MAIN if Electron asserts.
 *
 * Reentrancy
 * ----------
 *  - A JS callback may synchronously call browser_engine_* again.  That is a
 *    nested request from the reader thread.  be_client_call() consults
 *    be_callbacks_reentrancy_policy():
 *      ALLOW  -> the nested call is serviced while the outer callback waits
 *                (requires server-side nesting support);
 *      ERROR  -> the nested call fails with BE_ERR_REENTRANT;
 *      QUEUE  -> the nested call is queued to the main thread (never blocks
 *                the reader).
 *    The policy must be explicit; a deadlock is not acceptable behaviour.
 */

#ifndef BE_PROXY_CALLBACKS_H
#define BE_PROXY_CALLBACKS_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef uint64_t be_callback_token;

#define BE_CALLBACK_TOKEN_INVALID ((be_callback_token)0)

/* handle_message() return values. */
enum {
    BE_CALLBACK_NO_REPLY = 0,
    BE_CALLBACK_REPLY = 1
};

typedef enum be_callback_thread_mode {
    BE_CB_THREAD_INLINE = 0,
    BE_CB_THREAD_MAIN = 1
} be_callback_thread_mode;

typedef enum be_reentrancy_policy {
    BE_REENTRANCY_ALLOW = 0,
    BE_REENTRANCY_ERROR = 1,
    BE_REENTRANCY_QUEUE = 2
} be_reentrancy_policy;

/* ------------------------------------------------------------------ */
/* token registry                                                      */
/* ------------------------------------------------------------------ */

/* Returns 0 and a nonzero token, or a negative BE_ERR_*. */
int be_callbacks_register(void *fn_ptr, uint32_t proto_id, be_callback_token *out_token);
int be_callbacks_unregister(be_callback_token token);
/* 0 if found; fills out_fn/out_proto_id (either may be NULL). */
int be_callbacks_lookup(be_callback_token token, void **out_fn, uint32_t *out_proto_id);

/* Number of live tokens (tests/diagnostics). */
size_t be_callbacks_count(void);

/* Drop every token (process teardown). */
void be_callbacks_reset(void);

/* Convenience used by generated wrappers: register-or-reuse. */
be_callback_token be_callbacks_token_for(void *fn_ptr, uint32_t proto_id);

/* ------------------------------------------------------------------ */
/* dispatch                                                            */
/* ------------------------------------------------------------------ */

/* Called by the proxy reader thread for every BE_MSG_CALLBACK.
 *
 * h         header of the CALLBACK (type/flags/request_id are set)
 * payload   CALLBACK payload (u64 token, u32 proto_id, u32 argc, values)
 * len       payload length
 * reply     writer for the optional CALLBACK_RESULT payload; may be NULL
 *
 * Returns BE_CALLBACK_NO_REPLY, BE_CALLBACK_REPLY (reply was written), or a
 * negative BE_ERR_* (the reader turns it into an ERROR message).
 *
 * It must never block on the main thread while holding the reader lock.
 */
int be_callbacks_handle_message(const be_msg_header *h, const uint8_t *payload,
                                size_t len, be_writer *reply);

/* Implemented in T03's generated code.  Decodes the callback arguments in
 * r, invokes fn with the exact C prototype for proto_id, and, for protos
 * whose return type is a string, writes the result value into result and
 * returns 1.  Otherwise returns 0.  Negative on decode/unknown proto. */
int be_generated_callback_invoke(uint32_t proto_id, void *fn, be_reader *r,
                                 be_writer *result, void *user);

/* ------------------------------------------------------------------ */
/* threading / main-thread pump                                        */
/* ------------------------------------------------------------------ */

void be_callbacks_set_thread_mode(be_callback_thread_mode mode);
be_callback_thread_mode be_callbacks_thread_mode(void);

/* T05/Electron integration: register the function that drains queued
 * callbacks on the JS main thread.  The pump returns the number of drained
 * callbacks, or a negative BE_ERR_*. */
typedef int (*be_callback_pump_fn)(void *user);
int be_callbacks_set_main_pump(be_callback_pump_fn pump, void *user);
int be_callbacks_pump_main(void);

/* Reentrancy policy (see the header comment). */
void be_callbacks_set_reentrancy_policy(be_reentrancy_policy policy);
be_reentrancy_policy be_callbacks_reentrancy_policy(void);

/* Reader-thread marker.  T01 calls be_callbacks_mark_reader_thread(1) at the
 * top of the reader thread and (0) on exit; T04 stores it in a TLS slot.
 * Wave-1 note: proxy/runtime.c must provide weak defaults for
 *   be_callbacks_handle_message(), be_callbacks_mark_reader_thread(),
 *   be_callbacks_on_reader_thread(), be_callbacks_reentrancy_policy()
 * so a --runtime-only proxy loads without callbacks.c.  T04's strong
 * definitions override them in the full build. */
void be_callbacks_mark_reader_thread(int on);
int be_callbacks_on_reader_thread(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_PROXY_CALLBACKS_H */
