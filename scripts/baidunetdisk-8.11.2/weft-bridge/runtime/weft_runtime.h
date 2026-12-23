/*
 * runtime/weft_runtime.h -- loong64 Weft shim runtime.
 *
 * The generated wrappers (generated/weft_shim.c) call into this small runtime
 * to lazily initialize Weft, resolve x86 method stubs and register host
 * callbacks.  There is no RPC protocol / server process / serialization here:
 * Weft executes the x86_64 library in the same process/address space.
 */
#ifndef BE_WEFT_RUNTIME_H
#define BE_WEFT_RUNTIME_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Lazily create the Weft context and dlopen the x86 library.
 * Returns true when the real library is ready.  Thread-safe. */
bool weft_rt_ensure(void);

/* Resolve a wrapper stub for `name` with `weft_signature`.
 * The pointer is cached in a generated per-function slot by the caller; this
 * helper serializes the actual Weft lookup.  Returns NULL on failure. */
void *weft_rt_resolve(const char *name, const char *weft_signature);

/* Register a host callback pointer for a frozen callback proto id.
 * `sig` is the Weft signature of the callback prototype.  NULL pointers
 * return 0 (caller passes NULL through to the x86 side). */
int weft_rt_register_cb(void *fn_ptr, uint32_t proto_id, const char *sig);

/* Remove one callback bridge and shut down/release the current Weft context
 * so a later weft_rt_ensure() can reload it. */
int weft_rt_unregister_cb(void *fn_ptr);
void weft_rt_shutdown(void);

/* Implemented by generated/weft_shim.c: returns the Weft signature for a
 * callback proto id, or NULL for an unknown id. */
const char *weft_generated_cb_sig(uint32_t proto_id);

/* Opt-in diagnostics: BE_WEFT_LOG=1 or BE_DEBUG=1. */
void weft_rt_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void weft_rt_error(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

#ifdef __cplusplus
}
#endif

#endif
