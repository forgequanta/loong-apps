/*
 * server/adapters.h -- FROZEN server-side special-type adapters.
 *
 * Owner: T00.  Implementation owner: T06 (server/adapters.c).
 *
 * Used by generated server dispatch (T03) around the real library call:
 *
 *   decoded args (arena-backed)
 *     -> be_server_cstr() / be_server_string_array() / be_server_void_ptr()
 *     -> real function
 *     -> FreeStr?  be_server_take_free_str()  (copies bytes, then free())
 *        string?   be_server_encode_string()  (copies bytes, never frees)
 *     -> inout: build be_value with be_value_inout_*() and let the runtime
 *        encode it after the call.
 *
 * The real library's FreeStr allocations belong to the x86 process's libc;
 * they must be freed there, after the bytes are on the wire.  Plain string
 * returns are usually static/borrowed and must NOT be freed.
 */

#ifndef BE_SERVER_ADAPTERS_H
#define BE_SERVER_ADAPTERS_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

/* NUL-terminated copy of a decoded string, allocated in the request arena.
 * NULL for null/non-string. */
const char *be_server_cstr(be_arena *arena, const be_value *v);

/* Allocate char*[count+1] (NULL-terminated for C convenience) in the arena
 * and fill it with NUL-terminated copies.  *out_count receives the count.
 * Returns NULL for a null value (count 0). */
const char **be_server_string_array(be_arena *arena, const be_value *v,
                                    uint32_t *out_count);

/* void* argument.  Always NULL in production (see proxy/adapters.h).
 * When the adapter debug switch is enabled, the u64 token is reconstructed
 * (only useful in adapter tests). */
void *be_server_void_ptr(const be_value *v);
void be_server_set_allow_void_ptr(int allow);
int be_server_allow_void_ptr(void);

/* Encode a FreeStr return: writes the string bytes (length from strlen),
 * then calls free() on value.  Safe with NULL (encodes an empty string and
 * does not free).  Returns 0 or negative BE_ERR_*. */
int be_server_take_free_str(be_writer *w, char *value);

/* Encode a plain string return; never frees value. */
int be_server_encode_string(be_writer *w, const char *value);

/* Encode a char* array return (not currently exposed by the API, but the
 * symmetric counterpart of the string[] argument).  Does not free items. */
int be_server_encode_string_array(be_writer *w, const char *const *items,
                                  uint32_t count);

/* Argument kind checks used by generated dispatch in debug builds. */
int be_server_check_arg(const be_value *v, be_value_kind expected);
int be_server_check_inout_arg(const be_value *v, be_value_kind expected);

/* Convenience for building inout response values from the raw C scalar. */
be_value be_server_inout_i32(int32_t value);
be_value be_server_inout_u32(uint32_t value);
be_value be_server_inout_i64(int64_t value);
be_value be_server_inout_bool(int value);
be_value be_server_inout_f64(double value);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_SERVER_ADAPTERS_H */
