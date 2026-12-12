/*
 * server/runtime.h -- FROZEN x86_64 be-server runtime interface.
 *
 * Owner: T00.  Implementation owner: T02 (main.c, rpc_server.c, library.c,
 * values.c).
 *
 * Call chain (frozen; generated code must follow it)
 * ---------------------------------------------------
 *
 *   rpc_server.c decodes REQUEST
 *        |
 *        v
 *   be_lib_call(fn_id, args, argc, ret)          [T02, this header]
 *        |
 *        +-- 1. be_special_try_call(fn_id, name, args, argc, ret)
 *        |        registered by T06 / G1..G7 / groups/gX_*.c at startup
 *        |        (constructor registry, no central table)
 *        |
 *        +-- 2. be_dispatch_generated(fn_id, args, argc, ret)   [T03]
 *                 |
 *                 +-- dlsym(name) / cached symbol table        [T02]
 *                 +-- libffi closure setup for callback args   [T04]
 *                 +-- real libbrowserengine function
 *                 +-- encode ret/inout into be_value
 *
 *   rpc_server.c encodes RESPONSE
 *
 * The server is an x86_64 dynamically linked ELF (zig cc -target
 * x86_64-linux-gnu.2.28).  It must never be statically linked: static glibc
 * mixed with the real library's dynamic glibc crashes in global_init().
 *
 * Startup order frozen for T02:
 *   1. read config (socket, lib path, client cmdline);
 *   2. dlopen the real library (RTLD_NOW | RTLD_GLOBAL);
 *   3. dlsym the core symbols (global_init/get_version/get_param_by_id);
 *   4. call global_init once with the forwarded client cmdline and the
 *      server's own log/event trampolines;
 *   5. bind/listen the Unix socket (0600), write the ready byte;
 *   6. accept one client and serve until EOF/SIGTERM.
 * A client may still call global_init itself; the server must make that
 * idempotent or return the already-initialized status without crashing.
 */

#ifndef BE_SERVER_RUNTIME_H
#define BE_SERVER_RUNTIME_H

#include <stddef.h>
#include <stdint.h>

#include "common/protocol.h"
#include "common/values.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------ */
/* configuration                                                       */
/* ------------------------------------------------------------------ */

enum {
    BE_SERVER_F_NONE = 0u,
    BE_SERVER_F_NO_AUTO_INIT = 1u << 0, /* do not call global_init at start */
    BE_SERVER_F_VERBOSE = 1u << 1,      /* verbose stderr logging          */
    BE_SERVER_F_STAY_ON_EOF = 1u << 2,  /* accept another client after EOF */
    BE_SERVER_F_NO_PDEATHSIG = 1u << 3  /* tests: do not arm PDEATHSIG     */
};

typedef struct be_server_config {
    const char *socket_path;    /* required; never a compile-time default   */
    const char *lib_path;       /* NULL => BE_LIB_PATH or <exe dir>/libbrowserengine-x86_64.so */
    const char *client_cmdline; /* NULL => BE_CLIENT_CMDLINE or own cmdline  */
    const char *app_dir;        /* NULL => derived from argv[0]/dladdr       */
    uint32_t flags;             /* BE_SERVER_F_*                             */
    int ready_fd;               /* >=0: write one byte when listening; -1 none */
    int listen_fd;              /* >=0: use this pre-bound fd (tests); -1 none */
} be_server_config;

/* Fill cfg from argv/env (T02).  Returns 0 or negative BE_ERR_*. */
int be_server_config_from_args(int argc, char **argv, be_server_config *cfg);

/* Blocking server main loop.  Returns 0 on clean shutdown (EOF + not
 * STAY_ON_EOF, or SIGTERM) or a negative BE_ERR_*.  Never daemonizes. */
int be_server_run(const be_server_config *cfg);

/* request/stop from a signal handler or test thread (async-signal-safe). */
void be_server_request_stop(void);

/* ------------------------------------------------------------------ */
/* library                                                             */
/* ------------------------------------------------------------------ */

/* Load the real x86_64 library.  Idempotent.  Must be called before
 * be_lib_call(); be_server_run() does it. */
int be_server_lib_open(const char *path);
void be_server_lib_close(void);
int be_server_lib_is_open(void);

/* dlsym with caching.  Returns NULL if missing; use be_server_lib_error()
 * for the last dlerror() text. */
void *be_lib_symbol(const char *name);
const char *be_server_lib_error(void);

/* browser_engine_get_version() or NULL. */
const char *be_lib_version(void);

/* Result of the startup global_init: 0 = ok, nonzero = library status,
 * negative = bridge error. */
int be_server_global_init_status(void);
int be_server_global_init_done(void);

/* ------------------------------------------------------------------ */
/* dispatch                                                            */
/* ------------------------------------------------------------------ */

/* The single entry point used by rpc_server.c for every REQUEST.
 *
 *   be_lib_call -> special -> be_dispatch_generated -> real symbol
 *
 * Returns 0 when the call completed (ret holds the return value), or a
 * negative BE_ERR_* (BE_ERR_UNKNOWN_FN, BE_ERR_LIB_SYMBOL, ...).  The real
 * library's error code is data, not a transport status: it is stored in ret
 * (e.g. BE_VAL_U32) and must be sent back untouched. */
int be_lib_call(uint32_t fn_id, be_value *args, uint32_t argc, be_value *ret);

/* Implemented by T03's generated/server_dispatch.c.  Resolves the symbol via
 * be_lib_symbol() and invokes it with the exact C prototype, encoding ret
 * and inout values.  Callback arguments are tokens (BE_VAL_U64); the
 * generated code obtains native pointers from server/callbacks.h. */
int be_dispatch_generated(uint32_t fn_id, be_value *args, uint32_t argc,
                          be_value *ret);

/* Name lookup used by trace output; implemented by T03 in
 * generated/server_dispatch.c (returns NULL for unknown ids). */
const char *be_generated_fn_name(uint32_t fn_id);

/* Same for callback protos. */
const char *be_generated_proto_name(uint32_t proto_id);

/* Server identity for the handshake response. */
const char *be_server_client_cmdline(void);
const char *be_server_app_dir(void);

/* ------------------------------------------------------------------ */
/* trace hooks (implemented by T02, consumed by T18)                   */
/* ------------------------------------------------------------------ */

/*
 * Identical JSONL schema to proxy/runtime.h, with layer "server-wire" and
 * "server-c".  server-c lines record the exact C values passed to the real
 * library (after decoding) and the raw return/inout values, which is what
 * T18 compares against the proxy-c layer.
 *
 * One extra server-c key is allowed: "symbol":"browser_engine_xxx" (the
 * dlsym name) and "lib_status":<int32> for the library's own error code.
 */
typedef be_trace_layer be_server_trace_layer;

/* args may be NULL when argc == 0; ret may be NULL for a void function. */
const char *be_trace_layer_name(be_trace_layer layer);
const char *be_msg_type_name(uint16_t type);
const char *be_status_name(int32_t status);

void be_trace_init(void);
void be_trace_shutdown(void);
int be_trace_enabled(void);
int be_trace_set_path(const char *path);

void be_trace_wire(be_server_trace_layer layer, int dir_tx, uint16_t msg_type,
                   uint64_t request_id, uint32_t fn_id, uint64_t token,
                   uint32_t flags, size_t payload_len);
void be_trace_call(be_server_trace_layer layer, uint32_t fn_id,
                   const char *fn_name, const be_value *args, uint32_t argc,
                   const be_value *ret, int32_t status, uint64_t request_id);
void be_trace_call_ex(be_server_trace_layer layer, uint32_t fn_id,
                      const char *fn_name, const char *symbol,
                      const be_value *args, uint32_t argc,
                      const be_value *ret, int32_t status,
                      uint64_t request_id, int32_t lib_status);
void be_trace_callback(be_server_trace_layer layer, int dir_tx, uint64_t token,
                       const char *proto_name, uint32_t proto_id,
                       int32_t status);

#ifdef BE_TRACE_DISABLED
#define BE_TRACE_WIRE(...) ((void)0)
#define BE_TRACE_CALL(...) ((void)0)
#define BE_TRACE_CALL_EX(...) ((void)0)
#define BE_TRACE_CALLBACK(...) ((void)0)
#else
#define BE_TRACE_WIRE(...) be_trace_wire(__VA_ARGS__)
#define BE_TRACE_CALL(...) be_trace_call(__VA_ARGS__)
#define BE_TRACE_CALL_EX(...) be_trace_call_ex(__VA_ARGS__)
#define BE_TRACE_CALLBACK(...) be_trace_callback(__VA_ARGS__)
#endif

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_SERVER_RUNTIME_H */
