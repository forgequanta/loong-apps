/*
 * tests/unit/adapters/alloc_probe.c -- live-allocation accounting for T06.
 *
 * Owner: T06.  Compiled into both the loong64 proxy harness and the x86_64
 * server harness.  It interposes malloc/calloc/realloc/free using glibc's
 * __libc_* entry points (no dlsym recursion) and keeps a running count of
 * live blocks and bytes.  Shared objects dlopen()ed by the harness resolve
 * malloc/free to the executable's definitions, so the mock library's
 * FreeStr allocations are counted too.
 *
 * Limits: allocations made by ld.so before the program's own definitions are
 * reachable are not counted, and glibc-internal allocations that use hidden
 * aliases are not counted.  That is fine: tests take a baseline after
 * warm-up and assert that 10k iterations do not grow the live set.
 */

#include <malloc.h>
#include <stddef.h>
#include <stdlib.h>

extern void *__libc_malloc(size_t);
extern void *__libc_calloc(size_t, size_t);
extern void *__libc_realloc(void *, size_t);
extern void __libc_free(void *);

static long long g_live_blocks;
static long long g_live_bytes;

void *malloc(size_t n) {
    void *p = __libc_malloc(n);
    if (p) {
        g_live_blocks++;
        g_live_bytes += (long long)malloc_usable_size(p);
    }
    return p;
}

void *calloc(size_t a, size_t b) {
    void *p = __libc_calloc(a, b);
    if (p) {
        g_live_blocks++;
        g_live_bytes += (long long)malloc_usable_size(p);
    }
    return p;
}

void *realloc(void *q, size_t n) {
    size_t old = q ? malloc_usable_size(q) : 0u;
    void *p = __libc_realloc(q, n);
    if (p) {
        if (!q) {
            g_live_blocks++;
        } else {
            g_live_bytes -= (long long)old;
        }
        g_live_bytes += (long long)malloc_usable_size(p);
    } else if (q && n == 0u) {
        g_live_blocks--;
        g_live_bytes -= (long long)old;
    }
    return p;
}

void free(void *p) {
    if (p) {
        g_live_blocks--;
        g_live_bytes -= (long long)malloc_usable_size(p);
    }
    __libc_free(p);
}

long long be_test_live_blocks(void) { return g_live_blocks; }
long long be_test_live_bytes(void) { return g_live_bytes; }
