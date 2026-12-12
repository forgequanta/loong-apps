/*
 * tests/unit/callbacks/cb_closure_harness.c -- T04: build every closure.
 *
 * Linked with server/ffi_closure.c only (plus a stub for be_callbacks_send)
 * and run as x86_64.  For every proto id passed on argv it must produce a
 * callable libffi closure with the exact CIF, then release it cleanly.
 */

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "common/protocol.h"
#include "common/values.h"
#include "server/callbacks.h"

extern void be_ffi_closure_release(void *fn);

/* ffi_closure.c only calls this from the closure body, which this harness
 * never invokes. */
int be_callbacks_send(uint64_t token, uint32_t proto_id,
                      const be_value *args, uint32_t argc, int want_result,
                      be_value *result) {
    (void)token;
    (void)proto_id;
    (void)args;
    (void)argc;
    (void)want_result;
    if (result) *result = be_value_void();
    return 0;
}

void be_value_release(be_value *v) { (void)v; }

int main(int argc, char **argv) {
    int i;
    int ok = 0;
    for (i = 1; i < argc; i++) {
        uint32_t proto = (uint32_t)strtoul(argv[i], NULL, 0);
        void *fn = NULL;
        int rc = be_generated_make_closure(0x100000000ull + (uint64_t)i, proto,
                                           NULL, &fn);
        if (rc != 0 || !fn) {
            fprintf(stderr, "FAIL proto 0x%08X rc=%d fn=%p\n", proto, rc, fn);
            return 1;
        }
        be_ffi_closure_release(fn);
        ok++;
    }
    {
        void *fn = NULL;
        int rc = be_generated_make_closure(1u, 0xDEADBEEFu, NULL, &fn);
        if (rc == 0 || fn != NULL) {
            fprintf(stderr, "FAIL unknown proto accepted rc=%d fn=%p\n", rc, fn);
            return 1;
        }
    }
    printf("CLOSURES ok=%d\n", ok);
    return 0;
}
