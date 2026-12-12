/*
 * proxy/lifecycle.h -- T05 private lifecycle interface (not frozen).
 *
 * The frozen, cross-task surface is only these two symbols from
 * proxy/runtime.h (T05 provides the strong definitions, T01 has weak
 * fallbacks):
 *
 *     int  be_client_lifecycle_ensure(be_client *c);
 *     void be_client_lifecycle_shutdown(be_client *c);
 *
 * Everything else here is diagnostic / test-friendly and may also be used
 * by T01 right after be_client_connect() succeeds:
 *
 *     be_lifecycle_verify_peer(fd)   -- SO_PEERCRED check of the server
 *
 * and by T20:
 *
 *     be_lifecycle_ensure_path()/shutdown_path()/server_pid()/spawn_count()
 *
 * Path policy: if the client has a socket path (explicit, test, or one this
 * module generated earlier) it is used verbatim.  Otherwise a path is
 * generated from BE_SOCKET_DIR / XDG_RUNTIME_DIR / a private temp dir and
 * stored on the client with be_client_set_socket_path().
 */

#ifndef BE_PROXY_LIFECYCLE_H
#define BE_PROXY_LIFECYCLE_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "proxy/runtime.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Total number of be-server processes successfully spawned by this process
 * (never decremented).  Used by tests to assert single-flight. */
unsigned long be_lifecycle_spawn_count(void);

/* Ensure a server for an explicit path, no be_client needed.  Same
 * semantics as be_client_lifecycle_ensure().  timeout_ms == 0 means the
 * default (BE_SPAWN_TIMEOUT_MS or 20000). */
int be_lifecycle_ensure_path(const char *socket_path, uint32_t timeout_ms,
                             char *err, size_t errcap);

/* Stop the server for this path (SIGTERM, then SIGKILL) and unlink the
 * socket.  Idempotent; a no-op for unknown/never-spawned paths. */
int be_lifecycle_shutdown_path(const char *socket_path);

/* pid of the server this process spawned for the path, 0 when attached to
 * somebody else's server, -1 when the path is unknown. */
pid_t be_lifecycle_server_pid(const char *socket_path);
int be_lifecycle_attached(const char *socket_path);

/* Detail of the last ensure failure on this thread. */
const char *be_lifecycle_last_error(void);

/* Fork/zygote diagnostics (Chromium forks renderers without exec()).
 * be_lifecycle_owner_pid() is the pid that created the lifecycle state
 * (0 before the first ensure); be_lifecycle_is_fork_child() is 1 in a
 * process created by fork() after that state existed.
 *
 * In such a child every mutating entry point fails fast:
 *   be_client_lifecycle_ensure / be_lifecycle_ensure_path
 *   be_lifecycle_shutdown_path  -> BE_ERR_UNSUPPORTED
 *   be_client_lifecycle_shutdown / be_lifecycle_shutdown_all -> no-op
 * The child never spawns a second server and never signals or unlinks the
 * parent's socket.  A child that genuinely needs its own bridge must exec()
 * first (fresh address space) or run the app in a separate process. */
pid_t be_lifecycle_owner_pid(void);
int be_lifecycle_is_fork_child(void);

/* SO_PEERCRED check for a connection the caller established: the peer must
 * be this uid.  T01 should call this right after connect(); it is optional
 * because proxy/runtime.h has no post-connect hook (see notes/T05.md). */
int be_lifecycle_verify_peer(int fd);

/* Kill every server this process spawned.  Registered with atexit() on the
 * first ensure; also safe to call explicitly. */
void be_lifecycle_shutdown_all(void);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_PROXY_LIFECYCLE_H */
