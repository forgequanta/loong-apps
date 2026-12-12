/*
 * tests/unit/adapters/test_util.c -- shared test helpers for T06.
 *
 * Owner: T06.
 */

#include "adapter_test.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>

void be_test_fail(const char *file, int line, const char *fmt, ...) {
    va_list ap;
    fprintf(stderr, "FAIL %s:%d: ", file, line);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    exit(1);
}

void be_test_start(const char *name) {
    fprintf(stderr, "[adapters] RUN %s\n", name);
}

void be_test_ok(const char *name) {
    fprintf(stderr, "[adapters] ok  %s\n", name);
}
