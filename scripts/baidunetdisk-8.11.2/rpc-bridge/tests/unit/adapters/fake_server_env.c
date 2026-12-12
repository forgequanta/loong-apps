/*
 * tests/unit/adapters/fake_server_env.c -- minimal server environment for T06.
 *
 * Owner: T06.  Replaces T02's library loader and T04's closure registry with
 * just enough behaviour to drive generated/server_dispatch.c against the
 * x86_64 mock library.  The generated weak fallbacks are overridden by the
 * strong definitions here / in server/adapters.c.
 */

#include "adapter_test.h"

#include <dlfcn.h>
#include <stddef.h>

#include "server/callbacks.h"
#include "server/runtime.h"
#include "server/special.h"

static void *g_lib;

/* A non-NULL stand-in for a libffi closure: the mock library never calls it;
 * dispatch only requires be_callbacks_token_to_fn() to yield a real pointer. */
static void mock_closure(void) {}

int be_test_fake_lib_open(const char *path) {
    if (g_lib) return 0;
    if (!path) return -1;
    g_lib = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    return g_lib ? 0 : -1;
}

const char *be_test_fake_lib_error(void) {
    const char *e = dlerror();
    return e ? e : "(no dlerror)";
}

void *be_test_fake_lib_sym(const char *name) {
    if (!g_lib || !name) return NULL;
    return dlsym(g_lib, name);
}

void *be_lib_symbol(const char *name) {
    return be_test_fake_lib_sym(name);
}

int be_callbacks_token_to_fn(uint64_t token, uint32_t proto_id, void **out_fn) {
    (void)token;
    (void)proto_id;
    if (out_fn) *out_fn = (void *)(uintptr_t)&mock_closure;
    return 0;
}

/* Mirrors T02's be_lib_call() order closely enough for the adapter tests:
 * special registry first, then generated dispatch.  The real T02 also does
 * lazy global_init / call-info bookkeeping, which is irrelevant here. */
int be_lib_call(uint32_t fn_id, be_value *args, uint32_t argc, be_value *ret) {
    be_value tmp = be_value_void();
    int hit;

    if (!ret) ret = &tmp;
    *ret = be_value_void();
    hit = be_special_try_call(fn_id, be_generated_fn_name(fn_id), args, argc,
                              ret);
    if (hit != 0) return hit < 0 ? hit : 0;
    return be_dispatch_generated(fn_id, args, argc, ret);
}
