/*
 * proxy/spawn_internal.h -- T05 private interface: path discovery, socket
 * naming/security, be-server spawning and connection helpers.
 *
 * This header is NOT frozen and is owned by T05.  It is deliberately not
 * included by any frozen public header; only proxy/spawn.c,
 * proxy/lifecycle.c and the lifecycle test probe use it.
 *
 * Everything in here is about *processes and sockets*, never about the RPC
 * payloads (see common/protocol.h).
 *
 * Environment contract (documented in docs/rpc-bridge/notes/T05.md):
 *
 *   BE_APP_DIR            app root override
 *   BE_SERVER_PATH        full path of be-server
 *   BE_LIB_PATH           full path of the real x86_64 library
 *   BE_X86_LIB_DIR        directory with x86_64 media dependencies
 *   BE_SOCKET_DIR         socket directory override
 *   BE_LOG / BE_LOG_FILE  server stderr redirection (see be_spawn_server)
 *   BE_SPAWN_TIMEOUT_MS   readiness deadline (default 20000)
 *
 * The spawned server receives:
 *   argv = [server_path, socket_path]
 *   env  BE_SOCKET_PATH=<socket>   (same value as argv[1], belt and braces)
 *        BE_LIB_PATH, BE_APP_DIR, BE_X86_LIB_DIR
 *        LD_LIBRARY_PATH=<x86_lib_dir>:<app_dir>[:<inherited>]
 *        BE_CLIENT_CMDLINE=exe|arg1|arg2...   (from /proc/self/cmdline)
 *        BE_READY_FD=<n>          write one byte once listening (optional)
 *        DISPLAY, XAUTHORITY, HOME, XDG_*, LANG, DBUS_SESSION_BUS_ADDRESS
 *        and the other session basics listed in proxy/spawn.c
 */

#ifndef BE_PROXY_SPAWN_INTERNAL_H
#define BE_PROXY_SPAWN_INTERNAL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "common/protocol.h"

#ifdef __cplusplus
extern "C" {
#endif

#define BE_PATH_CAP 4096
#define BE_ERR_DETAIL_CAP 512
#define BE_SOCKET_NAME_CAP 64
#define BE_SUN_PATH_MAX 108 /* sizeof(sockaddr_un.sun_path), NUL included */
#define BE_CLIENT_CMDLINE_CAP (32u * 1024u)
#define BE_SPAWN_TIMEOUT_DEFAULT_MS 20000u
#define BE_SPAWN_TIMEOUT_MIN_MS 500u
#define BE_SPAWN_TIMEOUT_MAX_MS 120000u
#define BE_SHUTDOWN_GRACE_MS 3000u

/* Result of be_socket_probe(). */
enum be_socket_state {
    BE_SOCK_ABSENT = 0,  /* no filesystem entry                         */
    BE_SOCK_STALE = 1,   /* socket inode present, nothing listening     */
    BE_SOCK_LIVE = 2,    /* a listener (or a connectable socket) exists */
    BE_SOCK_HOSTILE = 3, /* symlink: refuse to follow or use            */
    BE_SOCK_NOT_SOCK = 4 /* regular file/dir at the path: refuse        */
};

typedef struct be_paths {
    char app_dir[BE_PATH_CAP];
    char server[BE_PATH_CAP];
    char lib[BE_PATH_CAP];
    char x86_lib_dir[BE_PATH_CAP];
    int app_dir_from_env;
    int app_dir_from_dladdr;
} be_paths;

/* Fill *out from BE_APP_DIR / dladdr(/proc/self maps) / cwd.
 * When need_server != 0 the server path must exist and be executable;
 * otherwise BE_ERR_NO_SERVER (with a human readable detail) is returned.
 * Never aborts. */
int be_paths_discover(be_paths *out, char *err, size_t errcap, int need_server);

/* Build a unique socket path:
 *   <base>/be-<pid>-<8 hex>.sock
 * bases tried in order: BE_SOCKET_DIR, XDG_RUNTIME_DIR, TMPDIR/be-<uid>,
 * /tmp/be-<uid>-<pid>.  A base that is not a private (0700, owned) dir gets
 * a private per-process subdirectory.  The final path is always
 * <= BE_SUN_PATH_MAX-1 bytes; the first base that cannot satisfy that is
 * skipped (documented fallback, logged when BE_DEBUG is set). */
int be_socket_path_make(const be_paths *p, char *out, size_t outcap,
                        char *err, size_t errcap);

/* mkdir/verify the parent directory of an explicit socket path. */
int be_socket_prepare_path(const char *path, char *err, size_t errcap);

/* lstat + liveness probe.  A live listener is never disturbed: when the
 * kernel reports SO_ACCEPTCON for the path we do not even connect. */
int be_socket_probe(const char *path, int *state, char *err, size_t errcap);

/* Remove provably dead be-*.sock files (see spawn.c).  Returns the number of
 * entries removed; never touches live listeners or other users' files. */
int be_socket_sweep_stale(void);

/* 1 = listening, 0 = not listening, -1 = /proc/net/unix unavailable. */
int be_socket_listening(const char *path);

/* chmod 0600 and verify the path is a socket (never a symlink). */
int be_socket_harden(const char *path, char *err, size_t errcap);

/* Security policy for a socket we attach to but did not create: must be a
 * socket owned by us and not group/world writable. */
int be_socket_check_owner(const char *path, char *err, size_t errcap);

/* fork/exec be-server.  On success returns the child pid (>0) and, when
 * out_ready_fd is not NULL, a read end of the readiness pipe (the child
 * gets BE_READY_FD and should write one byte after listen()).  On failure
 * returns -1 and fills err.  Never calls exit() in the caller. */
pid_t be_spawn_server(const be_paths *p, const char *socket_path,
                      int *out_ready_fd, char *err, size_t errcap);

/* Wait until the server listens: ready byte, or /proc/net/unix SO_ACCEPTCON,
 * whichever comes first.  Fails fast if the child dies. */
int be_socket_wait_ready(const char *path, pid_t pid, int ready_fd,
                         uint32_t timeout_ms, char *err, size_t errcap);

/* Connect with retry/backoff until the socket appears or the deadline.
 * Verifies SO_PEERCRED: uid must be ours; when expect_pid > 0 the peer pid
 * must match too. */
int be_connect_path(const char *path, pid_t expect_pid, uint32_t timeout_ms,
                    int *out_fd, char *err, size_t errcap);

/* SO_PEERCRED check.  expect_uid == (uid_t)-1 means "must equal geteuid()".
 * expect_pid <= 0 means "do not check the pid". */
int be_peer_verify(int fd, pid_t expect_pid, uid_t expect_uid,
                   char *err, size_t errcap);
int be_peer_cred(int fd, pid_t *out_pid, uid_t *out_uid, char *err,
                 size_t errcap);

/* 1 = alive, 0 = dead/gone.  Reaps a zombie child when we are the parent.
 * Under Electron, libuv may reap first; liveness then falls back to
 * kill(pid, 0) (see notes/T05.md). */
int be_proc_alive(pid_t pid);

/* SIGTERM, wait grace_ms, SIGKILL, reap.  Idempotent. */
int be_proc_terminate(pid_t pid, uint32_t grace_ms);

/* Diagnostic logging (only with BE_DEBUG / BE_LOG). */
int be_spawn_log_enabled(void);
void be_spawn_log(const char *fmt, ...);

#ifdef __cplusplus
} /* extern "C" */
#endif

#endif /* BE_PROXY_SPAWN_INTERNAL_H */
