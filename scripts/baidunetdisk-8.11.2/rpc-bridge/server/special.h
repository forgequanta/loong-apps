/*
 * server/special.h -- FROZEN server-side special-function registry.
 *
 * Owner: T00.  Registry implementation: T02 (server/library.c, which is part
 * of the --runtime-only/--task T02 baseline).  Registration is done by T06
 * and groups/gX_*.c.
 *
 * This is the server half of proxy/special.h and deliberately has the SAME
 * handler typedef, registration function names and constructor macro, so a
 * single groups/gX_*.c file can be compiled for both targets:
 *
 *   static int g2_fetch_file_list(be_value *args, uint32_t argc,
 *                                 be_value *ret, void *user) {
 *   #ifdef BE_PROXY
 *       ... proxy-side rewriting / JS-facing behaviour ...
 *   #else
 *       ... server-side use of the real library ...
 *   #endif
 *       return 0;
 *   }
 *   BE_REGISTER_SPECIAL("browser_engine_fetch_file_list", g2_fetch_file_list);
 *
 * Server lookup order: be_lib_call() calls be_special_try_call() BEFORE
 * be_dispatch_generated(), so a group can replace a library call entirely
 * (for example to implement a helper in terms of other library functions).
 */

#ifndef BE_SERVER_SPECIAL_H
#define BE_SERVER_SPECIAL_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef BE_SPECIAL_HANDLER_DEFINED
#define BE_SPECIAL_HANDLER_DEFINED
typedef int (*be_special_handler)(be_value *args, uint32_t argc, be_value *ret,
                                  void *user);
#endif

int be_register_special(const char *fn_name, be_special_handler handler,
                        void *user);
int be_register_special_id(uint32_t fn_id, const char *fn_name,
                           be_special_handler handler, void *user);
int be_unregister_special(const char *fn_name);

/* Returns 1 if a handler ran, 0 if none, negative on handler failure. */
int be_special_try_call(uint32_t fn_id, const char *fn_name, be_value *args,
                        uint32_t argc, be_value *ret);

size_t be_special_count(void);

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

#define BE_REGISTER_SPECIAL(name, handler) \
    BE_SPECIAL_REGISTER_IMPL_((name), (handler), NULL, __COUNTER__)
#define BE_REGISTER_SPECIAL_USER(name, handler, user) \
    BE_SPECIAL_REGISTER_IMPL_((name), (handler), (user), __COUNTER__)

#endif /* BE_SPECIAL_REGISTER_MACROS */

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_SERVER_SPECIAL_H */
