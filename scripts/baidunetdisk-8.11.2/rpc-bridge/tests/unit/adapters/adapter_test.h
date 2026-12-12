/*
 * tests/unit/adapters/adapter_test.h -- shared harness declarations for T06.
 *
 * Owner: T06.  Not part of the frozen interfaces.
 */

#ifndef BE_TEST_ADAPTER_TEST_H
#define BE_TEST_ADAPTER_TEST_H

#include <stdint.h>
#include <string.h>

#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

/* What the fake be_client_call() should place in *ret. */
enum be_fake_mode {
    BE_FAKE_FREE_STR = 0, /* malloc'd BE_VAL_FREE_STR + BE_VAL_F_OWNED     */
    BE_FAKE_STRING = 1,   /* malloc'd BE_VAL_STRING   + BE_VAL_F_OWNED     */
    BE_FAKE_U32 = 2,
    BE_FAKE_I32 = 3,
    BE_FAKE_U64 = 4,
    BE_FAKE_VOID = 5
};

/* Fake proxy runtime controls (fake_proxy_runtime.c).  Thread-local so the
 * concurrency test can drive be_client_call() from many threads without a
 * data race on the last-call snapshot. */
extern int be_fake_mode;
extern _Thread_local unsigned be_fake_calls;

uint32_t be_fake_last_fn(void);
uint32_t be_fake_last_argc(void);
const be_value *be_fake_last_args(void); /* snapshot taken before mutation */

/* Number of be_client_call() invocations that carried fn_id
 * BE_FN_BROWSER_ENGINE_FREE.  Must stay 0: that call is served locally. */
unsigned be_fake_free_fn_calls(void);

/* Allocation accounting (alloc_probe.c). */
long long be_test_live_blocks(void);
long long be_test_live_bytes(void);

/* Server-side fake library resolution (fake_server_env.c). */
int be_test_fake_lib_open(const char *path);
void *be_test_fake_lib_sym(const char *name);
const char *be_test_fake_lib_error(void);

/* Test exit helper: prints the first failure and exits non-zero. */
void be_test_fail(const char *file, int line, const char *fmt, ...);

#define BE_CHECK(cond)                                                        \
    do {                                                                      \
        if (!(cond)) be_test_fail(__FILE__, __LINE__, "check failed: %s",     \
                                  #cond);                                     \
    } while (0)

#define BE_CHECK_EQ_INT(expect, actual)                                       \
    do {                                                                      \
        long long be_e_ = (long long)(expect);                                \
        long long be_a_ = (long long)(actual);                                \
        if (be_e_ != be_a_)                                                   \
            be_test_fail(__FILE__, __LINE__, "%s: expected %lld, got %lld",   \
                         #actual, be_e_, be_a_);                              \
    } while (0)

#define BE_CHECK_EQ_STR(expect, actual)                                       \
    do {                                                                      \
        const char *be_e_ = (expect);                                         \
        const char *be_a_ = (actual);                                         \
        if (!be_a_ || strcmp(be_e_, be_a_) != 0)                              \
            be_test_fail(__FILE__, __LINE__, "%s: expected \"%s\", got \"%s\"",\
                         #actual, be_e_, be_a_ ? be_a_ : "(null)");           \
    } while (0)

void be_test_start(const char *name);
void be_test_ok(const char *name);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_TEST_ADAPTER_TEST_H */
