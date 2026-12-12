/*
 * proxy/runtime.h -- FROZEN loong64 proxy runtime interface.
 *
 * Owner: T00.  Implementation owner: T01 (runtime.c, rpc_client.c,
 * reader.c, values.c).  Lifecycle/spawn owner: T05 (spawn.c, lifecycle.c).
 *
 * Thread model
 * ------------
 *  - Any thread may call be_client_call().  A per-client write mutex keeps
 *    messages atomic; request_id allocation and the pending table are
 *    thread-safe.
 *  - The client owns one reader thread.  It dispatches RESPONSE to the
 *    waiting caller, CALLBACK to proxy/callbacks.c, and ERROR to all
 *    waiters / connection state.
 *  - Generated wrappers (T03) use the process-wide default client.
 *
 * Error handling
 * --------------
 * All functions return 0 on success or a negative BE_ERR_* value.  They
 * never abort/exit the host Electron process.  A closed connection makes
 * subsequent calls return BE_ERR_NOT_CONNECTED until connect() succeeds
 * again (T05 may restart the server first).
 */

#ifndef BE_PROXY_RUNTIME_H
#define BE_PROXY_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* client                                                              */
/* ------------------------------------------------------------------ */

typedef struct be_client be_client;

/* Process-wide client used by generated wrappers and special handlers.
 * Lazily created; never NULL (unless allocation fails). */
be_client *be_client_default(void);

/* Explicit client (tests, multiple sockets).  socket_path may be NULL:
 * the path is then discovered by T05 from BE_APP_DIR / BE_SOCKET_DIR /
 * XDG_RUNTIME_DIR, with a per-process unique name.  The returned object
 * owns a copy of the path. */
be_client *be_client_create(const char *socket_path);
void be_client_destroy(be_client *c);

/* Connect to the server, driving T05's lifecycle (spawn/reuse) when the
 * path was discovered rather than explicit.  Idempotent. */
int be_client_connect(be_client *c);

/* Close the socket and stop the reader thread.  Does not necessarily stop
 * the server (server exits on EOF); use T05's be_client_shutdown() for a
 * full teardown. */
void be_client_close(be_client *c);
int be_client_is_connected(const be_client *c);

/* -1 when closed. */
int be_client_fd(const be_client *c);

void be_client_set_socket_path(be_client *c, const char *path);
const char *be_client_socket_path(const be_client *c);
void be_client_set_timeout(be_client *c, uint32_t timeout_ms); /* 0 => default */
uint32_t be_client_timeout(const be_client *c);

/* ------------------------------------------------------------------ */
/* lifecycle hooks (T05)                                               */
/* ------------------------------------------------------------------ */

/* T01 provides weak defaults (ensure -> 0, shutdown -> no-op) so a
 * --runtime-only proxy works without proxy/lifecycle.c.  T05's strong
 * definitions spawn/reuse/kill the be-server process.
 *
 * be_client_connect() calls be_client_lifecycle_ensure() before the first
 * connect attempt when the socket path was auto-discovered; a negative
 * return becomes BE_ERR_NO_SERVER.  be_client_destroy() calls
 * be_client_lifecycle_shutdown(). */
int be_client_lifecycle_ensure(be_client *c);
void be_client_lifecycle_shutdown(be_client *c);

/* ------------------------------------------------------------------ */
/* calls                                                               */
/* ------------------------------------------------------------------ */

/* Synchronous call.
 *
 * args[0..argc) are encoded in order.  For inout arguments the caller sets
 * BE_VAL_F_INOUT and provides the initial value; on success the same slot is
 * overwritten with the updated value (decoded; strings become owned).  If
 * ret is non-NULL, it receives the return value; its kind on entry is a hint
 * (BE_VAL_VOID lets the server's value through).  Decoded strings/arrays set
 * BE_VAL_F_OWNED and must be released with be_value_release().
 *
 * Returns 0 on success, negative BE_ERR_* on transport/decode failure, or a
 * positive value if the peer explicitly sent one as a transport status. */
int be_client_call(be_client *c, uint32_t fn_id, be_value *args, uint32_t argc,
                   be_value *ret);
int be_client_call_timeout(be_client *c, uint32_t fn_id, be_value *args,
                           uint32_t argc, be_value *ret, uint32_t timeout_ms);

/* Send a HANDSHAKE request (BE_FN_ID_HANDSHAKE) and fill:
 *   *out_lib_version  malloc'd string (caller frees), or NULL if unavailable
 *   *out_warning      1 if the server reported BE_FLAG_VERSION_MISMATCH
 * A version mismatch is logged and returned as success + warning; it never
 * aborts the host process. */
int be_client_handshake(be_client *c, const char *app_version,
                        const char *electron_version,
                        char **out_lib_version, int *out_warning);

/* Diagnostics.  request_id is the last id assigned by this client (0 before
 * the first call); useful to correlate proxy-c and proxy-wire trace lines. */
uint64_t be_client_last_request_id(const be_client *c);

/* Reserved control calls implemented by T01/T05. */
int be_client_ping(be_client *c, uint32_t timeout_ms);
int be_client_release_callback(be_client *c, uint64_t token);

/* ------------------------------------------------------------------ */
/* trace hooks (implemented by T01, consumed by T18)                   */
/* ------------------------------------------------------------------ */

/*
 * Trace output is JSONL: exactly one JSON object per line, UTF-8, no
 * embedded newlines.  Destination: BE_TRACE_FILE (opened append) or stderr
 * when BE_TRACE=1.  Disabled unless BE_TRACE or BE_TRACE_FILE is set.
 *
 * Wire line (one per message, both directions):
 *   {"ts_us":<int>,"layer":"proxy-wire","dir":"tx"|"rx",
 *    "msg":"REQUEST"|"RESPONSE"|"CALLBACK"|"CALLBACK_RESULT"|"ERROR",
 *    "request_id":<uint64>,"fn_id":<uint32>,"token":<uint64>,
 *    "payload_len":<uint32>,"flags":<uint32>}
 *
 * C-layer call line (one per generated wrapper invocation):
 *   {"ts_us":<int>,"layer":"proxy-c","dir":"tx","request_id":<uint64>,
 *    "fn_id":<uint32>,"fn":"<name>","args":[<value>,...],
 *    "ret":<value>,"status":<int32>}
 *
 * A <value> is:
 *   {"kind":"i32","v":1} | {"kind":"u32"} | {"kind":"i64"} | ...
 *   {"kind":"string","len":N,"v":"..."} | {"kind":"free_str",...}
 *   {"kind":"bytes","len":N,"sha256":"..."} (bytes are hashed, not dumped)
 *   {"kind":"ptr","v":"0x..."} | {"kind":"string_array","count":N,"items":[...]}
 *   {"kind":"void"}
 *
 * T18 compares proxy-c / proxy-wire / server-wire / server-c lines by
 * request_id and fn_id; the exact key set is frozen here.
 *
 * args may be NULL when argc == 0; ret may be NULL for a void function.
 */
const char *be_trace_layer_name(be_trace_layer layer); /* "proxy-wire" ... */
const char *be_msg_type_name(uint16_t type);           /* "REQUEST" ...    */
const char *be_status_name(int32_t status);            /* "BE_ERR_IO" ...  */

void be_trace_init(void);                 /* reads BE_TRACE / BE_TRACE_FILE */
void be_trace_shutdown(void);
int be_trace_enabled(void);
/* Tests may redirect trace output; path==NULL disables. */
int be_trace_set_path(const char *path);

void be_trace_wire(be_trace_layer layer, int dir_tx, uint16_t msg_type,
                   uint64_t request_id, uint32_t fn_id, uint64_t token,
                   uint32_t flags, size_t payload_len);
void be_trace_call(be_trace_layer layer, uint32_t fn_id, const char *fn_name,
                   const be_value *args, uint32_t argc, const be_value *ret,
                   int32_t status, uint64_t request_id);
void be_trace_callback(be_trace_layer layer, int dir_tx, uint64_t token,
                       const char *proto_name, uint32_t proto_id,
                       int32_t status);

#ifdef BE_TRACE_DISABLED
#define BE_TRACE_WIRE(...) ((void)0)
#define BE_TRACE_CALL(...) ((void)0)
#define BE_TRACE_CALLBACK(...) ((void)0)
#else
#define BE_TRACE_WIRE(...) be_trace_wire(__VA_ARGS__)
#define BE_TRACE_CALL(...) be_trace_call(__VA_ARGS__)
#define BE_TRACE_CALLBACK(...) be_trace_callback(__VA_ARGS__)
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_PROXY_RUNTIME_H */
