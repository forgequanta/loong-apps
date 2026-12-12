/*
 * proxy/special.h -- FROZEN proxy-side special-function registry.
 *
 * Owner: T00.  Registry implementation: T01 (proxy/runtime.c, which is part
 * of the --runtime-only/--task T01 baseline).  Registration is done by T06
 * and the G1..G7 group files.  Registration is constructor-based so there is
 * NO central mutable table that parallel tasks would have to edit:
 *
 *   static int my_handler(be_value *args, uint32_t argc, be_value *ret,
 *                         void *user) { ... return 0; }
 *   BE_REGISTER_SPECIAL("browser_engine_sharedir_dirsize", my_handler);
 *
 * Each translation unit that uses the macro registers itself before main()
 * through __attribute__((constructor)).  The registry itself is append-only
 * after startup and protected by a mutex.
 *
 * Lookup is by fn_id first, then by name (names are needed because a
 * function may be called by a wrapper that only knows the name during
 * bootstrap).  A generated wrapper calls:
 *
 *   if (be_special_try_call(fn_id, name, args, argc, ret) == 1) return ...;
 *
 * A special handler has the SAME signature on the proxy and server side so
 * group files can be compiled for both targets (use #ifdef BE_PROXY /
 * BE_SERVER inside the handler body).
 */

#ifndef BE_PROXY_SPECIAL_H
#define BE_PROXY_SPECIAL_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Same typedef is declared in server/special.h.  Keep them identical and
 * keep the guard, so a translation unit may include both headers. */
#ifndef BE_SPECIAL_HANDLER_DEFINED
#define BE_SPECIAL_HANDLER_DEFINED
typedef int (*be_special_handler)(be_value *args, uint32_t argc, be_value *ret,
                                  void *user);
#endif

/* Register by name (the common case; fn_id is resolved from the frozen
 * name -> fn_id table that T03 generates).  Returns 0, or negative:
 *   BE_ERR_DUPLICATE  the same name is already registered with a different
 *                     handler/user, or the same fn_id is taken;
 *   BE_ERR_BAD_VALUE  NULL name/handler.
 * Registering the identical (name, fn_id, handler, user) twice is a no-op
 * and returns 0 (constructor duplication safety). */
int be_register_special(const char *fn_name, be_special_handler handler,
                        void *user);

/* Explicit fn_id variant for generated tables and tests. */
int be_register_special_id(uint32_t fn_id, const char *fn_name,
                           be_special_handler handler, void *user);

/* Remove one registration (tests only; production registrations live for
 * the process lifetime).  Returns 0 or BE_ERR_NOT_FOUND. */
int be_unregister_special(const char *fn_name);

/* Returns 1 if a handler ran (ret updated), 0 if no handler is registered,
 * or a negative BE_ERR_* if the handler itself failed.  Handler return
 * values: 0 = success (ret filled), negative = failure. */
int be_special_try_call(uint32_t fn_id, const char *fn_name, be_value *args,
                        uint32_t argc, be_value *ret);

size_t be_special_count(void);

/* ------------------------------------------------------------------ */
/* constructor helpers                                                 */
/* ------------------------------------------------------------------ */

#ifndef BE_SPECIAL_REGISTER_MACROS
#define BE_SPECIAL_REGISTER_MACROS

#if defined(__GNUC__) || defined(__clang__)
#define BE_CONSTRUCTOR __attribute__((constructor))
#else
#error "constructor-based special registration needs GCC/Clang attributes"
#endif

#define BE_CAT2_(a, b) a##b
#define BE_CAT_(a, b) BE_CAT2_(a, b)
#define BE_SPECIAL_REGISTER_IMPL_(name, handler, user, n)                       \
    static void BE_CAT_(be_special_ctor_, n)(void) BE_CONSTRUCTOR;              \
    static void BE_CAT_(be_special_ctor_, n)(void) {                            \
        (void)be_register_special((name), (handler), (user));                   \
    }

/* Usage: BE_REGISTER_SPECIAL("browser_engine_foo", foo_handler);
 *        BE_REGISTER_SPECIAL_USER("browser_engine_foo", foo_handler, ctx); */
#define BE_REGISTER_SPECIAL(name, handler) \
    BE_SPECIAL_REGISTER_IMPL_((name), (handler), NULL, __COUNTER__)
#define BE_REGISTER_SPECIAL_USER(name, handler, user) \
    BE_SPECIAL_REGISTER_IMPL_((name), (handler), (user), __COUNTER__)

#endif /* BE_SPECIAL_REGISTER_MACROS */

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_PROXY_SPECIAL_H */
