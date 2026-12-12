/*
 * proxy/adapters.h -- FROZEN proxy-side special-type adapters.
 *
 * Owner: T00.  Implementation owner: T06 (proxy/adapters.c).
 *
 * These helpers are what generated proxy wrappers call for the awkward
 * corners of the API:
 *
 *   FreeStr return       -> be_adapter_take_free_str()
 *   plain string return  -> be_adapter_string()
 *   string[] argument    -> be_adapter_string_array()
 *   void* argument       -> be_adapter_void_ptr() (always NULL)
 *   inout scalar         -> be_adapter_inout_*()
 *
 * Ownership rules:
 *  - be_client_call() returns decoded strings with BE_VAL_F_OWNED (malloc).
 *  - A FreeStr return is handed to koffi, which will free() it with the
 *    client libc.  be_adapter_take_free_str() therefore transfers the
 *    malloc'd pointer and clears the value so nothing double-frees.
 *  - A plain string return is NOT owned by the caller.  be_adapter_string()
 *    keeps a per-thread cache (NUL-terminated) valid until the next call on
 *    the same thread; it frees the decoded buffer internally.
 *  - String arrays are C char* arrays; each item is NUL-terminated by the
 *    caller (koffi guarantees this for pointer("str")).
 *  - void* arguments are always transmitted as null.  The real API only
 *    uses them for values JS passes as null; refusing to forward an
 *    arbitrary pointer avoids cross-process address leaks.
 */

#ifndef BE_PROXY_ADAPTERS_H
#define BE_PROXY_ADAPTERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

/* FreeStr: returns a malloc'd NUL-terminated copy owned by the caller.
 * On success *ret is reset to void so be_value_release() will not free it.
 * Returns NULL for null/invalid values. */
char *be_adapter_take_free_str(be_value *ret);

/* Plain string: thread-local NUL-terminated copy, valid until the next call
 * to this function on the same thread.  Never returns NULL for a valid
 * string value (returns "" for null).  Releases ret's owned storage. */
const char *be_adapter_string(be_value *ret);

/* Bytes return: borrowed pointer into ret, len written to *out_len. */
const void *be_adapter_bytes(const be_value *ret, uint32_t *out_len);

/* String array argument.  items may be NULL only when count == 0. */
be_value be_adapter_string_array(const char *const *items, uint32_t count);

/* void* argument: always NULL (see header comment). */
void *be_adapter_void_ptr(const be_value *v);

/* inout response -> caller's pointer.  Return 0 on success, negative if the
 * decoded kind does not match the expected C type. */
int be_adapter_inout_i32(const be_value *v, int32_t *out);
int be_adapter_inout_u32(const be_value *v, uint32_t *out);
int be_adapter_inout_i64(const be_value *v, int64_t *out);
int be_adapter_inout_bool(const be_value *v, bool *out); /* C bool (_Bool), 1 byte */
int be_adapter_inout_f64(const be_value *v, double *out);

/* Validate an encoded argument vector before sending it (used by tests and
 * generated code in debug builds).  Returns 0 or BE_ERR_BAD_VALUE. */
int be_adapter_validate_args(const be_value *args, uint32_t argc);

/* Release a decoded value (thin wrapper around be_value_release for
 * symmetry with the server side). */
void be_adapter_release(be_value *v);

/* Debug switch: when set to nonzero, void* arguments are forwarded as their
 * numeric token instead of NULL.  Only for adapter tests; production stays
 * at 0. */
void be_adapter_set_allow_void_ptr(int allow);
int be_adapter_allow_void_ptr(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_PROXY_ADAPTERS_H */
