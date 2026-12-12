/*
 * server/rpc_server.c -- T02: Unix-socket server loop for be-server.
 *
 * Owner: T02 (this file).  Interface: server/runtime.h, common/protocol.h.
 *
 * Layout
 * ------
 *   be_server_config_from_args()  argv/env -> be_server_config
 *   be_server_run()               dlopen + auto global_init + bind/listen +
 *                                 accept one client + sequential request loop
 *   be_server_request_stop()      async-signal-safe stop (SIGTERM/SIGINT)
 *
 * Wire behaviour (frozen)
 * -----------------------
 *   - 28-byte header + payload_len, short reads handled everywhere.
 *   - REQUEST          -> decode argc values (arena) -> be_lib_call ->
 *                         RESPONSE {i32 status, ret value, inout values...}
 *   - HANDSHAKE/PING   -> reserved fn_ids, own response payloads
 *   - CALLBACK_RELEASE -> be_callbacks_release(token) (weak no-op until T04)
 *   - CALLBACK_RESULT  -> hand a string result to a waiting closure (T04)
 *   - ERROR            -> protocol/transport failure; logged; connection is
 *                         closed when the peer cannot be resynchronised
 *   - unknown fn_id    -> RESPONSE status BE_ERR_UNKNOWN_FN (never a crash)
 *   - version > max    -> ERROR(BE_ERR_VERSION) and close
 *   - version mismatch -> BE_FLAG_VERSION_MISMATCH, warning, keep serving
 *
 * Exit path
 * ---------
 * The real library installs atexit/static destructors that crash under LATX
 * after main returns (observed SIGBUS).  main.c therefore uses _exit() after
 * be_server_run() returns; this file only unlinks the socket and restores
 * state.
 *
 * Hook surface for T04 (server/callbacks.c, not in a frozen header yet)
 * --------------------------------------------------------------------
 *   int  be_server_conn_active(void);
 *   int  be_server_conn_fd(void);
 *   int  be_server_conn_send(uint16_t type, uint32_t flags,
 *                            uint64_t request_id, uint32_t fn_id,
 *                            const void *payload, uint32_t len);
 *   int  be_server_wait_callback_result(uint64_t token, uint32_t timeout_ms,
 *                                       be_value *out);
 * T04's be_callbacks_send() uses conn_send + (for string-returning protos)
 * wait_callback_result.  When called from the request-loop thread the wait
 * pumps nested REQUEST/CALLBACK_RESULT frames instead of dead-locking; from
 * a library thread it blocks on a condition variable while the loop thread
 * keeps reading.  See docs/rpc-bridge/notes/T02.md.
 */

#define _GNU_SOURCE 1

#include "server/runtime.h"
#include "server/callbacks.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

/* Implemented in server/library.c (T02); deliberately not public headers. */
extern int be_server_auto_global_init(void);
extern void be_server_fast_exit(int status);
extern int be_server_thread_exit_count(void);
extern const char *be_server_exit_policy_label(void);
extern void be_t02_set_auto_init(int enabled);
extern int be_server_auto_init_enabled(void);
extern void be_t02_set_app_dir(const char *dir);
extern void be_t02_set_client_cmdline(const char *cmdline);
extern size_t be_value_wire_size(const be_value *v);
extern void be_server_call_info_clear(void);
extern const char *be_server_call_info_name(void);
extern const char *be_server_call_info_symbol(void);
extern int32_t be_server_call_info_status(void);
extern int32_t be_server_call_info_lib_status(void);

#define T02_MAX_ARGS 4096u
/* Internal-only config bit (the frozen BE_SERVER_F_* enum has no slot). */
#define T02_SERVER_F_AUTO_INIT (1u << 8)

/* ------------------------------------------------------------------ */
/* connection state                                                    */
/* ------------------------------------------------------------------ */

static volatile sig_atomic_t g_stop;
static int g_wake_pipe[2] = {-1, -1};
static int g_listen_fd = -1;
static int g_listen_fd_owned;
static int g_conn_fd = -1;
static int g_conn_active;
static pthread_mutex_t g_write_mu = PTHREAD_MUTEX_INITIALIZER;
static char g_socket_path[sizeof(((struct sockaddr_un *)0)->sun_path)];
static pthread_t g_loop_thread;
static int g_loop_thread_valid;

/* Shutdown diagnostics / watchdogs (T02 follow-up). */
enum {
    T02_REASON_NONE = 0,
    T02_REASON_EOF,
    T02_REASON_CLIENT_ERROR,
    T02_REASON_STOP,
    T02_REASON_PARENT_GONE
};
static volatile sig_atomic_t g_stop_signal;
static volatile sig_atomic_t g_shutdown_reason = T02_REASON_NONE;
static pthread_t g_watchdog_thread;
static int g_watchdog_started;
static void t02_set_reason(int reason);

/* Process hygiene (T02 follow-up: netdisk_service zombies / lost PDEATHSIG).
 * The closed library forks helper processes but does not reap them, and it can
 * replace our SIGCHLD disposition.  T02 becomes the reaper and re-installs
 * itself (chaining to a pre-existing handler) after every library call. */
static pid_t g_original_parent;
static int g_pdeathsig_enabled = 1;
static int g_test_helper_spawned;
static int g_auto_init_mode;
static struct sigaction g_sigchld_prev;
static int g_sigchld_prev_valid;
static void t02_sigchld_handler(int sig, siginfo_t *info, void *uctx);

static int t02_sigchld_is_ours(void) {
    struct sigaction cur;
    if (sigaction(SIGCHLD, NULL, &cur) != 0) return 0;
    return (cur.sa_flags & SA_SIGINFO) && cur.sa_sigaction == t02_sigchld_handler;
}

static void t02_sigchld_handler(int sig, siginfo_t *info, void *uctx) {
    int saved_errno = errno;
    while (waitpid(-1, NULL, WNOHANG) > 0) {
        /* reap library helpers / test children */
    }
    /* Chain to a handler that existed before we took over (best effort; the
     * library handler may itself call waitpid and see ECHILD). */
    if (g_sigchld_prev_valid) {
        if (g_sigchld_prev.sa_flags & SA_SIGINFO) {
            if (g_sigchld_prev.sa_sigaction)
                g_sigchld_prev.sa_sigaction(sig, info, uctx);
        } else if (g_sigchld_prev.sa_handler &&
                   g_sigchld_prev.sa_handler != SIG_DFL &&
                   g_sigchld_prev.sa_handler != SIG_IGN) {
            g_sigchld_prev.sa_handler(sig);
        }
    }
    errno = saved_errno;
}

/* Install/repair our SIGCHLD reaper.  Called before the library is opened and
 * again after every library call, because global_init or a helper may install
 * its own disposition.  A pre-existing non-default handler is remembered and
 * called after we reap (documented trade-off: we consume the exit status). */
static void t02_install_sigchld(const char *where) {
    struct sigaction cur;
    struct sigaction sa;
    if (t02_sigchld_is_ours()) return;
    if (sigaction(SIGCHLD, NULL, &cur) != 0) {
        fprintf(stderr, "[be-server] sigaction(SIGCHLD, query) failed: %s\n",
                strerror(errno));
        return;
    }
    if (cur.sa_handler != SIG_DFL && cur.sa_handler != SIG_IGN) {
        g_sigchld_prev = cur;
        g_sigchld_prev_valid = 1;
    } else {
        g_sigchld_prev_valid = 0;
    }
    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = t02_sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_SIGINFO | SA_RESTART | SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &sa, NULL) != 0) {
        fprintf(stderr, "[be-server] sigaction(SIGCHLD, install) failed: %s\n",
                strerror(errno));
        return;
    }
    fprintf(stderr,
            "[be-server] SIGCHLD reaper installed at %s (prev=%s)\n", where,
            g_sigchld_prev_valid ? "chained handler" : "default");
}

/* Re-check parent death + SIGCHLD ownership after anything the library did.
 * PR_SET_PDEATHSIG can be cleared by the library or lost across its forks. */
void be_server_process_hygiene(const char *where) {
    int sig = 0;
    if (!t02_sigchld_is_ours()) t02_install_sigchld(where);
    if (!g_pdeathsig_enabled) return;
    if (prctl(PR_GET_PDEATHSIG, &sig, 0, 0, 0) == 0 && sig != SIGTERM) {
        if (prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) == 0) {
            fprintf(stderr,
                    "[be-server] re-armed PR_SET_PDEATHSIG at %s (was %d)\n",
                    where, sig);
        }
    }
    {
        pid_t pp = getppid();
        if (pp == 1 || (g_original_parent > 1 && pp != g_original_parent)) {
            fprintf(stderr,
                    "[be-server] original parent %d gone (now %d) at %s; "
                    "stopping\n",
                    (int)g_original_parent, (int)pp, where);
            t02_set_reason(T02_REASON_PARENT_GONE);
            be_server_request_stop();
        }
    }
}

/* T02-only test hook: fork/exec a long-lived helper right after accept, the
 * way the real library spawns netdisk_service.  Gated by
 * BE_SERVER_TEST_SPAWN_CHILD=<seconds>. */
static void t02_maybe_spawn_test_helper(void) {
    const char *v = getenv("BE_SERVER_TEST_SPAWN_CHILD");
    pid_t pid;
    if (!v || !*v || g_test_helper_spawned) return;
    g_test_helper_spawned = 1;
    pid = fork();
    if (pid == 0) {
        execl("/bin/sleep", "sleep", v, (char *)NULL);
        _exit(127);
    }
    if (pid > 0) {
        fprintf(stderr, "[be-server][test] spawned helper pid=%d (sleep %s)\n",
                (int)pid, v);
    } else {
        fprintf(stderr, "[be-server][test] fork helper failed: %s\n",
                strerror(errno));
    }
}

/* ------------------------------------------------------------------ */
/* async-signal-safe stop                                              */
/* ------------------------------------------------------------------ */

static void t02_set_reason(int reason) {
    if (g_shutdown_reason == T02_REASON_NONE) g_shutdown_reason = reason;
}

/* async-signal-safe stop: no stdio/allocation, only flag + self-pipe. */
static void t02_request_stop_async(void) {
    g_stop = 1;
    if (g_wake_pipe[1] >= 0) {
        char c = 1;
        ssize_t r = write(g_wake_pipe[1], &c, 1u);
        (void)r;
    }
}

void be_server_request_stop(void) {
    if (g_shutdown_reason == T02_REASON_NONE) g_shutdown_reason = T02_REASON_STOP;
    g_stop = 1;
    if (g_wake_pipe[1] >= 0) {
        char c = 1;
        ssize_t r = write(g_wake_pipe[1], &c, 1u);
        (void)r;
    }
}

/* ---- tiny async-signal-safe formatter (no stdio/allocation) ---------- */

static size_t t02_put_str(char *b, size_t n, const char *s) {
    while (s && *s && n < 220u) b[n++] = *s++;
    return n;
}

static size_t t02_put_dec(char *b, size_t n, long v) {
    char tmp[20];
    int i = 0;
    unsigned long u = v < 0 ? (unsigned long)(-v) : (unsigned long)v;
    if (v < 0 && n < 220u) b[n++] = '-';
    do {
        tmp[i++] = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u && i < (int)sizeof(tmp));
    while (i > 0 && n < 220u) b[n++] = tmp[--i];
    return n;
}

static size_t t02_put_hex(char *b, size_t n, unsigned long long v) {
    static const char *hex = "0123456789abcdef";
    char tmp[18];
    int i = 0;
    if (!v) return t02_put_str(b, n, "0");
    while (v && i < (int)sizeof(tmp)) {
        tmp[i++] = hex[v & 0xfull];
        v >>= 4;
    }
    while (i > 0 && n < 220u) b[n++] = tmp[--i];
    return n;
}

static const char *t02_signal_name(int sig) {
    switch (sig) {
    case SIGSEGV: return "SIGSEGV";
    case SIGBUS: return "SIGBUS";
    case SIGABRT: return "SIGABRT";
    case SIGILL: return "SIGILL";
    case SIGFPE: return "SIGFPE";
    case SIGTERM: return "SIGTERM";
    case SIGINT: return "SIGINT";
    case SIGHUP: return "SIGHUP";
    case SIGQUIT: return "SIGQUIT";
    case SIGUSR1: return "SIGUSR1";
    case SIGUSR2: return "SIGUSR2";
    default: return "SIG?";
    }
}

static int t02_signal_is_graceful(int sig) {
    /* These carry an intentional shutdown: log, clean up, then re-raise so
     * the caller still observes the same signal.  Real faults below do not
     * attempt cleanup. */
    return sig == SIGTERM || sig == SIGINT || sig == SIGHUP || sig == SIGQUIT ||
           sig == SIGUSR1 || sig == SIGUSR2;
}

static void t02_write_signal_line(int sig, const siginfo_t *si, int with_reason) {
    char b[256];
    size_t n = 0;
    n = t02_put_str(b, n, "[be-server] fatal signal ");
    n = t02_put_dec(b, n, sig);
    n = t02_put_str(b, n, " (");
    n = t02_put_str(b, n, t02_signal_name(sig));
    n = t02_put_str(b, n, ")");
    if (si && si->si_addr) {
        n = t02_put_str(b, n, " addr=0x");
        n = t02_put_hex(b, n, (unsigned long long)(uintptr_t)si->si_addr);
    }
    n = t02_put_str(b, n, " pid=");
    n = t02_put_dec(b, n, (long)getpid());
    n = t02_put_str(b, n, "\n");
    if (with_reason) {
        n = t02_put_str(b, n, "[be-server] shutdown reason=signal:");
        n = t02_put_dec(b, n, sig);
        n = t02_put_str(b, n, "\n");
    }
    if (n > 0) {
        ssize_t r = write(2, b, n);
        (void)r;
    }
}

static void t02_signal_handler(int sig, siginfo_t *si, void *uctx) {
    (void)uctx;
    if (t02_signal_is_graceful(sig)) {
        t02_write_signal_line(sig, si, 0);
        g_stop_signal = sig;
        t02_request_stop_async();
        return;
    }
    /* Fatal fault: report, restore the default action and die with it.  No
     * cleanup is attempted here (not async-signal-safe). */
    t02_write_signal_line(sig, si, 1);
    {
        struct sigaction dfl;
        memset(&dfl, 0, sizeof(dfl));
        sigemptyset(&dfl.sa_mask);
        dfl.sa_handler = SIG_DFL;
        sigaction(sig, &dfl, NULL);
        syscall(SYS_tgkill, getpid(), (pid_t)syscall(SYS_gettid), sig);
    }
}

static void t02_drain_wake_pipe(void) {
    char buf[64];
    if (g_wake_pipe[0] < 0) return;
    while (read(g_wake_pipe[0], buf, sizeof(buf)) > 0) {
        /* drain */
    }
}

static const char *t02_reason_text(void) {
    static char buf[32];
    if (g_stop_signal) {
        snprintf(buf, sizeof(buf), "signal:%d", (int)g_stop_signal);
        return buf;
    }
    switch (g_shutdown_reason) {
    case T02_REASON_EOF: return "eof";
    case T02_REASON_CLIENT_ERROR: return "client-error";
    case T02_REASON_PARENT_GONE: return "parent-gone";
    case T02_REASON_STOP: return "stop";
    default: return "stop";
    }
}

/* PDEATHSIG is tied to the thread that forked us, not the process, so keep a
 * 1 s parent watchdog as the reliable fallback. */
static void *t02_watchdog_main(void *arg) {
    (void)arg;
    while (!g_stop) {
        int i;
        for (i = 0; i < 10 && !g_stop; i++) usleep(100000);
        if (g_stop) break;
        {
            pid_t pp = getppid();
            if (pp == 1 || (g_original_parent > 1 && pp != g_original_parent)) {
                fprintf(stderr,
                        "[be-server] parent watchdog: original parent %d gone "
                        "(now %d); shutting down\n",
                        (int)g_original_parent, (int)pp);
                t02_set_reason(T02_REASON_PARENT_GONE);
                be_server_request_stop();
                break;
            }
        }
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* raw I/O                                                             */
/* ------------------------------------------------------------------ */

/* Socket writes use MSG_NOSIGNAL so a vanished peer yields EPIPE instead of
 * SIGPIPE (SIGPIPE is also ignored globally). */
static int t02_send_full(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = send(fd, p + off, len - off, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return BE_ERR_IO;
        }
        if (n == 0) return BE_ERR_IO;
        off += (size_t)n;
    }
    return 0;
}

static int t02_write_full(int fd, const void *buf, size_t len) {
    const char *p = (const char *)buf;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, p + off, len - off);
        if (n < 0) {
            if (errno == EINTR) continue;
            return BE_ERR_IO;
        }
        if (n == 0) return BE_ERR_IO;
        off += (size_t)n;
    }
    return 0;
}

/* Wait until fd is readable.  timeout_ms < 0 = infinite.  Returns 1 readable,
 * 0 timeout, negative BE_ERR_* (including BE_ERR_CANCELLED on stop). */
static int t02_wait_readable(int fd, int timeout_ms) {
    struct pollfd pfd[2];
    nfds_t nfds = 1;
    int rc;
    pfd[0].fd = fd;
    pfd[0].events = POLLIN;
    pfd[0].revents = 0;
    if (g_wake_pipe[0] >= 0) {
        pfd[1].fd = g_wake_pipe[0];
        pfd[1].events = POLLIN;
        pfd[1].revents = 0;
        nfds = 2;
    }
    for (;;) {
        rc = poll(pfd, nfds, timeout_ms);
        if (rc >= 0) break;
        if (errno == EINTR) {
            if (g_stop) return BE_ERR_CANCELLED;
            continue;
        }
        return BE_ERR_IO;
    }
    if (nfds == 2 && (pfd[1].revents & POLLIN)) {
        t02_drain_wake_pipe();
    }
    if (g_stop) return BE_ERR_CANCELLED;
    if (rc == 0) return 0;
    if (pfd[0].revents & (POLLIN | POLLHUP | POLLERR)) return 1;
    return 0;
}

/* Read exactly len bytes with a deadline (used by the callback-result pump).
 * timeout_ms < 0 means no deadline. */
static int t02_read_exact_timeout(int fd, void *buf, size_t len,
                                  int timeout_ms) {
    char *p = (char *)buf;
    size_t off = 0;
    struct timespec start, now;
    long long deadline_ms = -1;
    clock_gettime(CLOCK_MONOTONIC, &start);
    if (timeout_ms >= 0) deadline_ms = (long long)timeout_ms;
    while (off < len) {
        int wait_ms = -1;
        if (deadline_ms >= 0) {
            long long elapsed;
            clock_gettime(CLOCK_MONOTONIC, &now);
            elapsed = (long long)(now.tv_sec - start.tv_sec) * 1000ll +
                      (long long)(now.tv_nsec - start.tv_nsec) / 1000000ll;
            wait_ms = (int)(deadline_ms - elapsed);
            if (wait_ms < 0) wait_ms = 0;
        }
        {
            int w = t02_wait_readable(fd, wait_ms);
            ssize_t n;
            if (w < 0) return w;
            if (w == 0) return BE_ERR_TIMEOUT;
            n = read(fd, p + off, len - off);
            if (n < 0) {
                if (errno == EINTR) continue;
                return BE_ERR_IO;
            }
            if (n == 0) return BE_ERR_DISCONNECTED;
            off += (size_t)n;
        }
        if (deadline_ms >= 0) {
            long long elapsed;
            clock_gettime(CLOCK_MONOTONIC, &now);
            elapsed = (long long)(now.tv_sec - start.tv_sec) * 1000ll +
                      (long long)(now.tv_nsec - start.tv_nsec) / 1000000ll;
            if (off < len && elapsed >= deadline_ms) return BE_ERR_TIMEOUT;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* frame send / receive                                                */
/* ------------------------------------------------------------------ */

static uint64_t t02_payload_token(uint16_t type, const uint8_t *payload,
                                  uint32_t len) {
    if ((type == BE_MSG_CALLBACK || type == BE_MSG_CALLBACK_RESULT) &&
        payload && len >= 8u) {
        return (uint64_t)payload[0] | ((uint64_t)payload[1] << 8) |
               ((uint64_t)payload[2] << 16) | ((uint64_t)payload[3] << 24) |
               ((uint64_t)payload[4] << 32) | ((uint64_t)payload[5] << 40) |
               ((uint64_t)payload[6] << 48) | ((uint64_t)payload[7] << 56);
    }
    return 0u;
}

int be_server_conn_active(void) { return g_conn_active; }

int be_server_conn_fd(void) { return g_conn_active ? g_conn_fd : -1; }

int be_server_conn_send(uint16_t type, uint32_t flags, uint64_t request_id,
                        uint32_t fn_id, const void *payload, uint32_t len) {
    be_msg_header h;
    int rc;
    if (!g_conn_active || g_conn_fd < 0) return BE_ERR_NOT_CONNECTED;
    if (len > BE_MAX_MESSAGE) return BE_ERR_MSG_TOO_LARGE;
    if (len && !payload) return BE_ERR_INTERNAL;
    be_header_init(&h, type, flags, request_id, fn_id, len);
    BE_TRACE_WIRE(BE_TRACE_LAYER_SERVER_WIRE, 1, type, request_id, fn_id,
                  t02_payload_token(type, (const uint8_t *)payload, len), flags,
                  len);
    pthread_mutex_lock(&g_write_mu);
    rc = t02_send_full(g_conn_fd, &h, sizeof(h));
    if (rc == 0 && len) rc = t02_send_full(g_conn_fd, payload, len);
    pthread_mutex_unlock(&g_write_mu);
    if (rc != 0) {
        t02_set_reason(T02_REASON_CLIENT_ERROR);
        fprintf(stderr, "[be-server] write to client failed: %s\n",
                strerror(errno));
        g_conn_active = 0;
    }
    return rc;
}

static void t02_send_error(uint64_t request_id, uint32_t fn_id, int32_t status,
                           const char *detail);

/* Read one complete message.  On success *out_payload is malloc'd (or NULL
 * for len 0) and must be freed by the caller. */
static int t02_next_message(int timeout_ms, be_msg_header *out_h,
                            uint8_t **out_payload) {
    be_msg_header h;
    uint8_t *payload = NULL;
    int version_mismatch = 0;
    int rc;
    memset(&h, 0, sizeof(h));
    *out_payload = NULL;
    rc = t02_read_exact_timeout(g_conn_fd, &h, sizeof(h), timeout_ms);
    if (rc != 0) return rc;
    rc = be_header_validate(&h, &version_mismatch);
    if (rc != 0) {
        if (h.magic == BE_PROTOCOL_MAGIC) {
            char detail[128];
            snprintf(detail, sizeof(detail),
                     "bad frame: type=%u version=%u len=%u",
                     (unsigned)h.type, (unsigned)h.version,
                     (unsigned)h.payload_len);
            t02_send_error(h.request_id, h.fn_id, rc, detail);
        }
        fprintf(stderr, "[be-server] protocol error: %s\n", be_status_name(rc));
        return rc;
    }
    if (version_mismatch) {
        fprintf(stderr,
                "[be-server] warning: peer protocol version %u differs from "
                "%u; continuing\n",
                (unsigned)h.version, (unsigned)BE_PROTOCOL_VERSION);
    }
    if (h.payload_len) {
        payload = (uint8_t *)malloc(h.payload_len);
        if (!payload) return BE_ERR_INTERNAL;
        rc = t02_read_exact_timeout(g_conn_fd, payload, h.payload_len,
                                    timeout_ms);
        if (rc != 0) {
            free(payload);
            return rc;
        }
    }
    BE_TRACE_WIRE(BE_TRACE_LAYER_SERVER_WIRE, 0, h.type, h.request_id, h.fn_id,
                  t02_payload_token(h.type, payload, h.payload_len), h.flags,
                  h.payload_len);
    *out_h = h;
    *out_payload = payload;
    return 0;
}

/* ------------------------------------------------------------------ */
/* inline error helper                                                 */
/* ------------------------------------------------------------------ */

static void t02_send_error(uint64_t request_id, uint32_t fn_id, int32_t status,
                           const char *detail) {
    size_t n = detail ? strlen(detail) : 0u;
    uint8_t *buf;
    if (n > 4096u) n = 4096u;
    buf = (uint8_t *)malloc(4u + n);
    if (!buf) return;
    buf[0] = (uint8_t)(status & 0xff);
    buf[1] = (uint8_t)((status >> 8) & 0xff);
    buf[2] = (uint8_t)((status >> 16) & 0xff);
    buf[3] = (uint8_t)((status >> 24) & 0xff);
    if (n) memcpy(buf + 4, detail, n);
    (void)be_server_conn_send(BE_MSG_ERROR, 0u, request_id, fn_id, buf,
                              (uint32_t)(4u + n));
    free(buf);
}

/* ------------------------------------------------------------------ */
/* callback-result waiters (used by T04's be_callbacks_send)           */
/* ------------------------------------------------------------------ */

typedef struct t02_cb_wait {
    struct t02_cb_wait *next;
    uint64_t token;
    int done;
    int32_t status;
    be_value result;
} t02_cb_wait;

static t02_cb_wait *g_cb_waits;
static pthread_mutex_t g_cb_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cb_cv = PTHREAD_COND_INITIALIZER;

static int t02_dup_owned(const be_value *src, be_value *dst) {
    *dst = *src;
    dst->flags &= (uint8_t)~(BE_VAL_F_OWNED | BE_VAL_F_NULL);
    switch (src->kind) {
    case BE_VAL_VOID:
        break;
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR: {
        char *p;
        if (!src->v.str) {
            dst->flags |= BE_VAL_F_NULL;
            break;
        }
        p = (char *)malloc((size_t)src->len + 1u);
        if (!p) return BE_ERR_INTERNAL;
        memcpy(p, src->v.str, src->len);
        p[src->len] = '\0';
        dst->v.str = p;
        dst->flags |= BE_VAL_F_OWNED;
        break;
    }
    case BE_VAL_BYTES: {
        uint8_t *p;
        if (!src->v.bytes) {
            dst->flags |= BE_VAL_F_NULL;
            break;
        }
        p = (uint8_t *)malloc(src->len ? src->len : 1u);
        if (!p) return BE_ERR_INTERNAL;
        if (src->len) memcpy(p, src->v.bytes, src->len);
        dst->v.bytes = p;
        dst->flags |= BE_VAL_F_OWNED;
        break;
    }
    case BE_VAL_STRING_ARRAY: {
        char **items;
        uint32_t i;
        items = (char **)calloc((size_t)src->count + 1u, sizeof(char *));
        if (!items) return BE_ERR_INTERNAL;
        for (i = 0; i < src->count; i++) {
            const char *item = src->v.str_array.items[i];
            size_t n = item ? strlen(item) : 0u;
            items[i] = (char *)malloc(n + 1u);
            if (!items[i]) {
                uint32_t j;
                for (j = 0; j < i; j++) free(items[j]);
                free(items);
                return BE_ERR_INTERNAL;
            }
            if (n) memcpy(items[i], item, n);
            items[i][n] = '\0';
        }
        items[src->count] = NULL;
        dst->v.str_array.items = (const char *const *)items;
        dst->flags |= BE_VAL_F_OWNED;
        break;
    }
    default:
        break;
    }
    return 0;
}

static void t02_on_callback_result(const uint8_t *payload, uint32_t len) {
    be_reader r;
    uint64_t token = 0;
    int32_t status = 0;
    be_value value = be_value_void();
    t02_cb_wait *w;
    be_reader_init(&r, payload, len);
    if (be_reader_u64(&r, &token) || be_reader_i32(&r, &status) ||
        be_reader_value(&r, &value)) {
        fprintf(stderr, "[be-server] malformed CALLBACK_RESULT dropped\n");
        return;
    }
    BE_TRACE_CALLBACK(BE_TRACE_LAYER_SERVER_WIRE, 0, token, NULL, 0u, status);
    pthread_mutex_lock(&g_cb_mu);
    for (w = g_cb_waits; w; w = w->next) {
        if (w->token == token) {
            if (!w->done) {
                if (t02_dup_owned(&value, &w->result) != 0) {
                    w->result = be_value_void();
                }
                w->status = status;
                w->done = 1;
            }
            break;
        }
    }
    if (!w) {
        fprintf(stderr,
                "[be-server] CALLBACK_RESULT for unknown token %llu dropped\n",
                (unsigned long long)token);
    }
    pthread_cond_broadcast(&g_cb_cv);
    pthread_mutex_unlock(&g_cb_mu);
}

int be_server_wait_callback_result(uint64_t token, uint32_t timeout_ms,
                                   be_value *out) {
    t02_cb_wait wait_node;
    t02_cb_wait *w;
    int rc = 0;
    int on_loop_thread;
    struct timespec deadline;

    if (timeout_ms == 0u) timeout_ms = BE_DEFAULT_TIMEOUT_MS;
    memset(&wait_node, 0, sizeof(wait_node));
    wait_node.token = token;
    wait_node.result = be_value_void();

    pthread_mutex_lock(&g_cb_mu);
    wait_node.next = g_cb_waits;
    g_cb_waits = &wait_node;
    pthread_mutex_unlock(&g_cb_mu);

    on_loop_thread = g_loop_thread_valid &&
                     pthread_equal(g_loop_thread, pthread_self());

    if (on_loop_thread) {
        struct timespec start, now;
        clock_gettime(CLOCK_MONOTONIC, &start);
        for (;;) {
            be_msg_header h;
            uint8_t *payload = NULL;
            long long elapsed;
            int remaining;
            pthread_mutex_lock(&g_cb_mu);
            if (wait_node.done) {
                pthread_mutex_unlock(&g_cb_mu);
                break;
            }
            pthread_mutex_unlock(&g_cb_mu);
            clock_gettime(CLOCK_MONOTONIC, &now);
            elapsed = (long long)(now.tv_sec - start.tv_sec) * 1000ll +
                      (long long)(now.tv_nsec - start.tv_nsec) / 1000000ll;
            remaining = (int)((long long)timeout_ms - elapsed);
            if (remaining <= 0) {
                rc = BE_ERR_TIMEOUT;
                break;
            }
            memset(&h, 0, sizeof(h));
            rc = t02_next_message(remaining, &h, &payload);
            if (rc != 0) {
                if (rc == BE_ERR_TIMEOUT) rc = BE_ERR_TIMEOUT;
                break;
            }
            {
                extern int t02_handle_frame(const be_msg_header *h,
                                            const uint8_t *payload);
                int hrc = t02_handle_frame(&h, payload);
                free(payload);
                if (hrc < 0) {
                    rc = hrc;
                    break;
                }
            }
        }
    } else {
        clock_gettime(CLOCK_REALTIME, &deadline);
        deadline.tv_sec += timeout_ms / 1000u;
        deadline.tv_nsec += (long)(timeout_ms % 1000u) * 1000000L;
        if (deadline.tv_nsec >= 1000000000L) {
            deadline.tv_sec += 1;
            deadline.tv_nsec -= 1000000000L;
        }
        pthread_mutex_lock(&g_cb_mu);
        while (!wait_node.done && rc == 0) {
            int pr = pthread_cond_timedwait(&g_cb_cv, &g_cb_mu, &deadline);
            if (pr == ETIMEDOUT) rc = BE_ERR_TIMEOUT;
            else if (pr != 0) rc = BE_ERR_INTERNAL;
        }
        pthread_mutex_unlock(&g_cb_mu);
    }

    pthread_mutex_lock(&g_cb_mu);
    for (w = g_cb_waits; w; w = w->next) {
        if (w == &wait_node) {
            /* unlink from the singly linked list */
            t02_cb_wait **pp = &g_cb_waits;
            while (*pp && *pp != &wait_node) pp = &(*pp)->next;
            if (*pp) *pp = wait_node.next;
            break;
        }
    }
    pthread_mutex_unlock(&g_cb_mu);

    if (rc == 0 && out) {
        *out = wait_node.result;
    } else {
        be_value_release(&wait_node.result);
        if (out) *out = be_value_void();
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* message handling                                                    */
/* ------------------------------------------------------------------ */

static int t02_handle_handshake(const be_msg_header *h, const uint8_t *payload,
                                uint32_t len) {
    be_reader r;
    uint16_t client_version = 0, client_flags = 0;
    uint32_t n = 0;
    be_writer w;
    uint8_t *out;
    size_t cap;
    const char *libver;
    int rc;
    uint32_t pid = (uint32_t)getpid();
    uint16_t server_flags = 0;

    be_reader_init(&r, payload, len);
    if (be_reader_u16(&r, &client_version) ||
        be_reader_u16(&r, &client_flags)) {
        t02_send_error(h->request_id, h->fn_id, BE_ERR_DECODE,
                       "malformed HANDSHAKE payload");
        return BE_ERR_DECODE;
    }
    /* Skip the three length-prefixed strings; the server does not need their
     * contents (BE_CLIENT_CMDLINE already carries the cmdline). */
    {
        int i;
        for (i = 0; i < 3; i++) {
            const char *s = NULL;
            uint32_t sl = 0;
            if (be_reader_str(&r, &s, &sl)) {
                t02_send_error(h->request_id, h->fn_id, BE_ERR_DECODE,
                               "malformed HANDSHAKE payload");
                return BE_ERR_DECODE;
            }
        }
    }
    if (client_version > BE_PROTOCOL_VERSION_MAX) {
        t02_send_error(h->request_id, h->fn_id, BE_ERR_VERSION,
                       "client protocol version above BE_PROTOCOL_VERSION_MAX");
        return BE_ERR_VERSION;
    }
    if (client_version != (uint16_t)BE_PROTOCOL_VERSION) {
        server_flags |= BE_FLAG_VERSION_MISMATCH;
        fprintf(stderr,
                "[be-server] warning: handshake version %u != %u; continuing\n",
                (unsigned)client_version, (unsigned)BE_PROTOCOL_VERSION);
    }
    (void)client_flags;

    libver = be_lib_version();
    if (!libver) libver = "";
    cap = 2u + 2u + 4u + strlen(libver) + 4u + 4u;
    out = (uint8_t *)malloc(cap ? cap : 1u);
    if (!out) return BE_ERR_INTERNAL;
    be_writer_init(&w, out, cap);
    be_writer_u16(&w, (uint16_t)BE_PROTOCOL_VERSION);
    be_writer_u16(&w, server_flags);
    be_writer_u32(&w, (uint32_t)strlen(libver));
    be_writer_bytes(&w, libver, (uint32_t)strlen(libver));
    be_writer_u32(&w, pid);
    be_writer_u32(&w, (uint32_t)BE_PROTOCOL_VERSION_MAX);
    if (!be_writer_ok(&w)) {
        free(out);
        return BE_ERR_ENCODE;
    }
    n = (uint32_t)w.len;
    rc = be_server_conn_send(BE_MSG_RESPONSE, server_flags, h->request_id,
                             h->fn_id, out, n);
    free(out);
    return rc;
}

static int t02_handle_ping(const be_msg_header *h) {
    uint8_t out[4] = {0, 0, 0, 0};
    return be_server_conn_send(BE_MSG_RESPONSE, 0u, h->request_id, h->fn_id, out,
                               sizeof(out));
}

static int t02_handle_callback_release(const be_msg_header *h,
                                       const uint8_t *payload, uint32_t len,
                                       int no_reply) {
    be_reader r;
    uint64_t token = 0;
    int rc;
    uint8_t out[4];
    int32_t status;
    be_reader_init(&r, payload, len);
    if (be_reader_u64(&r, &token)) {
        t02_send_error(h->request_id, h->fn_id, BE_ERR_DECODE,
                       "malformed CALLBACK_RELEASE payload");
        return 0;
    }
    rc = be_callbacks_release(token);
    if (rc == BE_ERR_NOT_FOUND) rc = 0; /* idempotent release */
    if (no_reply) return 0;
    status = rc;
    out[0] = (uint8_t)(status & 0xff);
    out[1] = (uint8_t)((status >> 8) & 0xff);
    out[2] = (uint8_t)((status >> 16) & 0xff);
    out[3] = (uint8_t)((status >> 24) & 0xff);
    return be_server_conn_send(BE_MSG_RESPONSE, 0u, h->request_id, h->fn_id, out,
                               sizeof(out));
}

/* Encode and send RESPONSE: i32 status, ret value, every inout argument. */
static int t02_send_response(const be_msg_header *req, int32_t status,
                             const be_value *ret, be_value *args,
                             uint32_t argc, int version_mismatch,
                             int no_reply) {
    size_t cap;
    uint8_t *buf;
    be_writer w;
    uint32_t i;
    int rc;
    if (no_reply) return 0;
    cap = 4u + be_value_wire_size(ret);
    for (i = 0; i < argc; i++) {
        if (args[i].flags & BE_VAL_F_INOUT) cap += be_value_wire_size(&args[i]);
    }
    if (cap > BE_MAX_MESSAGE) return BE_ERR_MSG_TOO_LARGE;
    buf = (uint8_t *)malloc(cap ? cap : 1u);
    if (!buf) return BE_ERR_INTERNAL;
    be_writer_init(&w, buf, cap);
    {
        be_value void_value = be_value_void();
        be_writer_i32(&w, status);
        be_writer_value(&w, ret ? ret : &void_value);
    }
    for (i = 0; i < argc; i++) {
        if (args[i].flags & BE_VAL_F_INOUT) be_writer_inout(&w, &args[i]);
    }
    if (!be_writer_ok(&w)) {
        free(buf);
        return BE_ERR_ENCODE;
    }
    {
        uint32_t flags = version_mismatch ? BE_FLAG_VERSION_MISMATCH : 0u;
        if (req->flags & BE_FLAG_TRACE) flags |= BE_FLAG_TRACE;
        rc = be_server_conn_send(BE_MSG_RESPONSE, flags, req->request_id,
                                 req->fn_id, buf, (uint32_t)w.len);
    }
    free(buf);
    return rc;
}

static int t02_handle_request(const be_msg_header *h, const uint8_t *payload,
                              uint32_t len, int version_mismatch) {
    be_arena *arena;
    be_value *args = NULL;
    be_value ret;
    be_reader r;
    uint32_t argc = 0;
    int rc;
    int no_reply = (h->flags & BE_FLAG_NO_REPLY) ? 1 : 0;

    if (h->fn_id == BE_FN_ID_HANDSHAKE) {
        if (no_reply) return 0;
        return t02_handle_handshake(h, payload, len);
    }
    if (h->fn_id == BE_FN_ID_PING) {
        if (no_reply) return 0;
        return t02_handle_ping(h);
    }
    if (h->fn_id == BE_FN_ID_CALLBACK_RELEASE) {
        return t02_handle_callback_release(h, payload, len, no_reply);
    }

    be_reader_init(&r, payload, len);
    if (be_reader_u32(&r, &argc)) {
        t02_send_error(h->request_id, h->fn_id, BE_ERR_DECODE,
                       "REQUEST payload shorter than u32 argc");
        return 0;
    }
    if (argc > T02_MAX_ARGS) {
        (void)t02_send_response(h, BE_ERR_TOO_MANY_ARGS, NULL, NULL, 0u,
                                version_mismatch, no_reply);
        return 0;
    }
    arena = be_arena_create((size_t)len + 1024u);
    if (!arena) return BE_ERR_INTERNAL;
    if (argc) {
        args = (be_value *)calloc(argc, sizeof(*args));
        if (!args) {
            be_arena_destroy(arena);
            return BE_ERR_INTERNAL;
        }
        {
            uint32_t i;
            for (i = 0; i < argc; i++) {
                if (be_reader_value_ex(&r, &args[i], arena)) break;
            }
            if (i != argc) {
                uint32_t j;
                for (j = 0; j < i; j++) be_value_release(&args[j]);
                free(args);
                be_arena_destroy(arena);
                (void)t02_send_response(h, BE_ERR_DECODE, NULL, NULL, 0u,
                                        version_mismatch, no_reply);
                return 0;
            }
        }
    }
    if (be_reader_remaining(&r) != 0u) {
        uint32_t j;
        for (j = 0; j < argc; j++) be_value_release(&args[j]);
        free(args);
        be_arena_destroy(arena);
        (void)t02_send_response(h, BE_ERR_BAD_VALUE, NULL, NULL, 0u,
                                version_mismatch, no_reply);
        return 0;
    }

    /* One server-c line per request, emitted *after* dispatch: args are the
     * same array the library mutated in place, so inout write-back is
     * visible.  T03 no longer emits a competing line; it only annotates via
     * be_server_call_info_set(). */
    be_server_call_info_clear();
    ret = be_value_void();
    rc = be_lib_call(h->fn_id, args, argc, &ret);
    be_server_process_hygiene("after library call");
    if (rc == 0 && !be_server_global_init_done() &&
        !be_server_auto_init_enabled() && ret.kind == BE_VAL_U32 &&
        ret.v.u32 == 5u) {
        /* Observed on real 8.11.2: pre-init set_config/clear_login_state
         * return 5; after a successful global_init they return 0. */
        fprintf(stderr,
                "[be-server] warning: pre-init call fn_id=%u returned library "
                "status 5 (not initialised); auto-init disabled, not "
                "retrying\n",
                (unsigned)h->fn_id);
    }
    {
        const char *name = be_server_call_info_name();
        const char *symbol = be_server_call_info_symbol();
        if (!name) name = be_generated_fn_name(h->fn_id);
        BE_TRACE_CALL_EX(BE_TRACE_LAYER_SERVER_C, h->fn_id, name, symbol, args,
                         argc, &ret, rc, h->request_id,
                         be_server_call_info_status() == rc
                             ? be_server_call_info_lib_status()
                             : 0);
    }

    if (rc < 0) {
        /* Bridge-level failure: the return value is void; inout values are
         * echoed unchanged so the proxy keeps its caller state. */
        (void)t02_send_response(h, rc, NULL, args, argc, version_mismatch,
                                no_reply);
    } else {
        (void)t02_send_response(h, 0, &ret, args, argc, version_mismatch,
                                no_reply);
    }

    be_value_release(&ret);
    {
        uint32_t j;
        for (j = 0; j < argc; j++) be_value_release(&args[j]);
    }
    free(args);
    be_arena_destroy(arena);
    return 0;
}

int t02_handle_frame(const be_msg_header *h, const uint8_t *payload) {
    int version_mismatch = (h->version != (uint16_t)BE_PROTOCOL_VERSION);
    switch (h->type) {
    case BE_MSG_REQUEST:
        return t02_handle_request(h, payload, h->payload_len, version_mismatch);
    case BE_MSG_CALLBACK_RESULT:
        t02_on_callback_result(payload, h->payload_len);
        return 0;
    case BE_MSG_CALLBACK:
    case BE_MSG_RESPONSE:
        fprintf(stderr, "[be-server] unexpected %s from proxy ignored\n",
                be_msg_type_name(h->type));
        return 0;
    case BE_MSG_ERROR: {
        int32_t st = 0;
        if (h->payload_len >= 4u) {
            st = (int32_t)((uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
                           ((uint32_t)payload[2] << 16) |
                           ((uint32_t)payload[3] << 24));
        }
        fprintf(stderr, "[be-server] ERROR from proxy: %s (%.*s)\n",
                be_status_name(st),
                (int)(h->payload_len > 4u ? h->payload_len - 4u : 0u),
                h->payload_len > 4u ? (const char *)(payload + 4) : "");
        return 0;
    }
    default:
        return BE_ERR_PROTOCOL;
    }
}

/* ------------------------------------------------------------------ */
/* socket setup and accept                                             */
/* ------------------------------------------------------------------ */

static int t02_setup_listen(const be_server_config *cfg) {
    struct sockaddr_un addr;
    struct stat st;
    mode_t old_umask;
    int fd;

    snprintf(g_socket_path, sizeof(g_socket_path), "%s", cfg->socket_path);
    if (strlen(cfg->socket_path) >= sizeof(addr.sun_path)) {
        fprintf(stderr, "[be-server] socket path too long (%zu >= %zu)\n",
                strlen(cfg->socket_path), sizeof(addr.sun_path));
        return BE_ERR_PROTOCOL;
    }

    if (cfg->listen_fd >= 0) {
        int fflags = fcntl(cfg->listen_fd, F_GETFD);
        if (fflags >= 0)
            (void)fcntl(cfg->listen_fd, F_SETFD, fflags | FD_CLOEXEC);
        g_listen_fd = cfg->listen_fd;
        g_listen_fd_owned = 0;
        return 0;
    }

    if (lstat(cfg->socket_path, &st) == 0) {
        if (!S_ISSOCK(st.st_mode)) {
            fprintf(stderr,
                    "[be-server] refusing to unlink non-socket path '%s'\n",
                    cfg->socket_path);
            return BE_ERR_IO;
        }
        if (unlink(cfg->socket_path) != 0) {
            fprintf(stderr, "[be-server] unlink('%s'): %s\n", cfg->socket_path,
                    strerror(errno));
            return BE_ERR_IO;
        }
    }

    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        fprintf(stderr, "[be-server] socket(): %s\n", strerror(errno));
        return BE_ERR_IO;
    }
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    memcpy(addr.sun_path, cfg->socket_path, strlen(cfg->socket_path));
    old_umask = umask(0077);
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        umask(old_umask);
        fprintf(stderr, "[be-server] bind('%s'): %s\n", cfg->socket_path,
                strerror(errno));
        close(fd);
        return BE_ERR_IO;
    }
    umask(old_umask);
    if (chmod(cfg->socket_path, BE_SOCKET_MODE) != 0) {
        fprintf(stderr, "[be-server] chmod %03o '%s': %s\n",
                (unsigned)BE_SOCKET_MODE, cfg->socket_path, strerror(errno));
        close(fd);
        return BE_ERR_IO;
    }
    if (listen(fd, BE_LISTEN_BACKLOG) != 0) {
        fprintf(stderr, "[be-server] listen(): %s\n", strerror(errno));
        close(fd);
        return BE_ERR_IO;
    }
    g_listen_fd = fd;
    g_listen_fd_owned = 1;
    return 0;
}

static int t02_peer_ok(int fd) {
    struct ucred cred;
    socklen_t clen = sizeof(cred);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cred, &clen) != 0) {
        fprintf(stderr, "[be-server] SO_PEERCRED failed: %s\n", strerror(errno));
        return 0;
    }
    if (cred.uid != getuid()) {
        fprintf(stderr,
                "[be-server] rejecting peer uid=%u (server uid=%u)\n",
                (unsigned)cred.uid, (unsigned)getuid());
        return 0;
    }
    return 1;
}

static int t02_accept_client(void) {
    int w;
    int fd;
    for (;;) {
        w = t02_wait_readable(g_listen_fd, -1);
        if (w < 0) return w;
        if (w == 0) continue;
        fd = accept4(g_listen_fd, NULL, NULL, SOCK_CLOEXEC);
        if (fd < 0) {
            if (errno == EINTR) {
                if (g_stop) return BE_ERR_CANCELLED;
                continue;
            }
            fprintf(stderr, "[be-server] accept(): %s\n", strerror(errno));
            return BE_ERR_IO;
        }
        if (!t02_peer_ok(fd)) {
            /* Best effort: report the rejection, then drop the connection. */
            be_msg_header h;
            uint8_t buf[4];
            int32_t st = BE_ERR_PEER_CRED;
            buf[0] = (uint8_t)(st & 0xff);
            buf[1] = (uint8_t)((st >> 8) & 0xff);
            buf[2] = (uint8_t)((st >> 16) & 0xff);
            buf[3] = (uint8_t)((st >> 24) & 0xff);
            be_header_init(&h, BE_MSG_ERROR, 0u, 0u, 0u, sizeof(buf));
            (void)t02_write_full(fd, &h, sizeof(h));
            (void)t02_write_full(fd, buf, sizeof(buf));
            close(fd);
            continue;
        }
        {
            int fflags = fcntl(fd, F_GETFD);
            if (fflags >= 0) (void)fcntl(fd, F_SETFD, fflags | FD_CLOEXEC);
        }
        g_conn_fd = fd;
        g_conn_active = 1;
        g_loop_thread = pthread_self();
        g_loop_thread_valid = 1;
        fprintf(stderr, "[be-server] client connected\n");
        return 0;
    }
}

static void t02_serve_connection(void) {
    for (;;) {
        be_msg_header h;
        uint8_t *payload = NULL;
        int rc;
        if (g_stop) break;
        memset(&h, 0, sizeof(h));
        rc = t02_next_message(-1, &h, &payload);
        if (rc == BE_ERR_TIMEOUT) continue;
        if (rc != 0) {
            if (rc == BE_ERR_DISCONNECTED) {
                t02_set_reason(T02_REASON_EOF);
            } else if (rc != BE_ERR_CANCELLED) {
                t02_set_reason(T02_REASON_CLIENT_ERROR);
            }
            if (rc != BE_ERR_DISCONNECTED && rc != BE_ERR_CANCELLED) {
                fprintf(stderr, "[be-server] connection ended: %s\n",
                        be_status_name(rc));
            }
            break;
        }
        rc = t02_handle_frame(&h, payload);
        free(payload);
        if (rc < 0) {
            t02_send_error(h.request_id, h.fn_id, rc,
                           "fatal frame error; closing connection");
            break;
        }
        if (!g_conn_active) break;
    }
    if (g_stop && !g_stop_signal && g_shutdown_reason == T02_REASON_NONE)
        t02_set_reason(T02_REASON_STOP);
}

/* ------------------------------------------------------------------ */
/* config                                                              */
/* ------------------------------------------------------------------ */

void be_server_print_usage(FILE *fp) {
    fprintf(fp,
            "usage: be-server --socket PATH [options]\n"
            "       be-server SOCKET [LIB] [CLIENT_CMDLINE]\n"
            "\n"
            "The x86_64 half of the libbrowserengine RPC bridge.  It loads the\n"
            "real x86_64 library, calls global_init once, listens on a Unix\n"
            "socket (0600) and serves one client sequentially.\n"
            "\n"
            "options:\n"
            "  --socket PATH        Unix socket path (or SOCKET positional /\n"
            "                       BE_SOCKET_PATH; one is required)\n"
            "  --lib PATH           x86_64 libbrowserengine (default BE_LIB_PATH,\n"
            "                       then <app-dir>/libbrowserengine-x86_64.so)\n"
            "  --app-dir DIR        application root (default BE_APP_DIR or the\n"
            "                       directory containing be-server)\n"
            "  --cmdline STR        client cmdline as exe|arg... (default\n"
            "                       BE_CLIENT_CMDLINE, then /proc/self/cmdline)\n"
            "  --ready-fd N         write one byte to fd N once listening, then\n"
            "                       close it (env: BE_READY_FD)\n"
            "  --listen-fd N        use a pre-bound listening socket\n"
            "  --no-auto-init       do not call global_init at startup\n"
            "  --stay-on-eof        keep accepting after the client disconnects\n"
            "  --no-pdeathsig       do not arm PR_SET_PDEATHSIG\n"
            "  --verbose            extra logging\n"
            "  -h, --help           this help\n"
            "\n"
            "env: BE_SOCKET_PATH/BE_SOCKET, BE_LIB_PATH, BE_APP_DIR,\n"
            "     BE_X86_LIB_DIR, BE_CLIENT_CMDLINE, BE_READY_FD,\n"
            "     BE_TRACE, BE_TRACE_FILE, BE_SERVER_FLAGS, BE_DEBUG\n"
            "     (BE_LOG/BE_LOG_FILE are handled by the spawning proxy)\n");
}

static int t02_parse_int(const char *s, int *out) {
    char *end = NULL;
    long v;
    if (!s || !*s) return -1;
    errno = 0;
    v = strtol(s, &end, 10);
    if (errno || !end || *end || v < 0 || v > 0x7fffffffL) return -1;
    *out = (int)v;
    return 0;
}

static const char *t02_opt_value(const char *arg, const char *opt) {
    size_t n = strlen(opt);
    if (!strncmp(arg, opt, n) && arg[n] == '=') return arg + n + 1u;
    return NULL;
}

/* BE_SERVER_FLAGS: comma/space separated flag names.  Unknown names are
 * ignored on purpose (T05 passes this variable through verbatim). */
static void t02_apply_server_flags_env(be_server_config *cfg) {
    const char *env = getenv("BE_SERVER_FLAGS");
    const char *p;
    if (!env) return;
    p = env;
    while (*p) {
        const char *sep;
        size_t n;
        while (*p == ',' || *p == ' ' || *p == '\t') p++;
        if (!*p) break;
        sep = p;
        while (*sep && *sep != ',' && *sep != ' ' && *sep != '\t') sep++;
        n = (size_t)(sep - p);
        if ((n == 7u && !strncmp(p, "verbose", n)) ||
            (n == 9u && !strncmp(p, "--verbose", n))) {
            cfg->flags |= BE_SERVER_F_VERBOSE;
        } else if ((n == 12u && !strncmp(p, "no-auto-init", n)) ||
                   (n == 14u && !strncmp(p, "--no-auto-init", n))) {
            cfg->flags |= BE_SERVER_F_NO_AUTO_INIT;
        } else if ((n == 12u && !strncmp(p, "stay-on-eof", n)) ||
                   (n == 14u && !strncmp(p, "--stay-on-eof", n))) {
            cfg->flags |= BE_SERVER_F_STAY_ON_EOF;
        } else if ((n == 12u && !strncmp(p, "no-pdeathsig", n)) ||
                   (n == 14u && !strncmp(p, "--no-pdeathsig", n))) {
            cfg->flags |= BE_SERVER_F_NO_PDEATHSIG;
        }
        p = sep;
    }
}

static void t02_apply_debug_env(be_server_config *cfg) {
    const char *d = getenv("BE_DEBUG");
    if (d && *d && strcmp(d, "0") != 0) cfg->flags |= BE_SERVER_F_VERBOSE;
}

/*
 * Accepted forms (flags win over positional, positional wins over env):
 *
 *   be-server --socket PATH [--lib L] [--app-dir D] [--cmdline C]
 *             [--ready-fd N] [--listen-fd N] [server flags]
 *   be-server SOCKET [LIB] [CMDLINE]           (T05 / PoC style)
 *   be-server                                   (env only)
 *
 * env: BE_SOCKET_PATH (or BE_SOCKET), BE_LIB_PATH, BE_APP_DIR,
 *      BE_X86_LIB_DIR, BE_CLIENT_CMDLINE, BE_READY_FD, BE_SERVER_FLAGS,
 *      BE_DEBUG, BE_TRACE, BE_TRACE_FILE.
 * BE_LOG / BE_LOG_FILE are honoured by T05 (it redirects fd 1/2 before
 * exec), so the server has nothing to reopen; they are ignored safely.
 */
int be_server_config_from_args(int argc, char **argv, be_server_config *cfg) {
    int i;
    int positional = 0;
    const char *opt_socket = NULL, *pos_socket = NULL;
    const char *opt_lib = NULL, *pos_lib = NULL;
    const char *opt_app_dir = NULL;
    const char *opt_cmdline = NULL, *pos_cmdline = NULL;
    const char *socket;
    const char *lib;
    const char *app_dir;
    const char *cmdline;
    int opt_ready_fd = -1;
    const char *env_ready_fd;

    if (!cfg) return BE_ERR_INTERNAL;
    memset(cfg, 0, sizeof(*cfg));
    cfg->ready_fd = -1;
    cfg->listen_fd = -1;

    for (i = 1; i < argc; i++) {
        const char *a = argv[i];
        const char *v;
        if (!strcmp(a, "--no-auto-init")) {
            cfg->flags |= BE_SERVER_F_NO_AUTO_INIT;
        } else if (!strcmp(a, "--verbose")) {
            cfg->flags |= BE_SERVER_F_VERBOSE;
        } else if (!strcmp(a, "--stay-on-eof")) {
            cfg->flags |= BE_SERVER_F_STAY_ON_EOF;
        } else if (!strcmp(a, "--no-pdeathsig")) {
            cfg->flags |= BE_SERVER_F_NO_PDEATHSIG;
        } else if (!strcmp(a, "--socket") && i + 1 < argc) {
            opt_socket = argv[++i];
        } else if ((v = t02_opt_value(a, "--socket")) != NULL) {
            opt_socket = v;
        } else if (!strcmp(a, "--lib") && i + 1 < argc) {
            opt_lib = argv[++i];
        } else if ((v = t02_opt_value(a, "--lib")) != NULL) {
            opt_lib = v;
        } else if (!strcmp(a, "--app-dir") && i + 1 < argc) {
            opt_app_dir = argv[++i];
        } else if ((v = t02_opt_value(a, "--app-dir")) != NULL) {
            opt_app_dir = v;
        } else if (!strcmp(a, "--cmdline") && i + 1 < argc) {
            opt_cmdline = argv[++i];
        } else if ((v = t02_opt_value(a, "--cmdline")) != NULL) {
            opt_cmdline = v;
        } else if (!strcmp(a, "--ready-fd") && i + 1 < argc) {
            if (t02_parse_int(argv[++i], &opt_ready_fd) != 0) {
                fprintf(stderr, "[be-server] bad --ready-fd\n");
                return BE_ERR_PROTOCOL;
            }
        } else if ((v = t02_opt_value(a, "--ready-fd")) != NULL) {
            if (t02_parse_int(v, &opt_ready_fd) != 0) {
                fprintf(stderr, "[be-server] bad --ready-fd\n");
                return BE_ERR_PROTOCOL;
            }
        } else if (!strcmp(a, "--listen-fd") && i + 1 < argc) {
            if (t02_parse_int(argv[++i], &cfg->listen_fd) != 0) {
                fprintf(stderr, "[be-server] bad --listen-fd\n");
                return BE_ERR_PROTOCOL;
            }
        } else if ((v = t02_opt_value(a, "--listen-fd")) != NULL) {
            if (t02_parse_int(v, &cfg->listen_fd) != 0) {
                fprintf(stderr, "[be-server] bad --listen-fd\n");
                return BE_ERR_PROTOCOL;
            }
        } else if (a[0] == '-') {
            fprintf(stderr, "[be-server] unknown option '%s'\n", a);
            be_server_print_usage(stderr);
            return BE_ERR_PROTOCOL;
        } else {
            /* PoC/T05-compatible positionals: SOCKET [LIB] [CMDLINE]. */
            if (positional == 0) pos_socket = a;
            else if (positional == 1) pos_lib = a;
            else if (positional == 2) pos_cmdline = a;
            else {
                fprintf(stderr, "[be-server] too many positional arguments\n");
                return BE_ERR_PROTOCOL;
            }
            positional++;
        }
    }

    t02_apply_server_flags_env(cfg);
    t02_apply_debug_env(cfg);

    socket = opt_socket ? opt_socket : pos_socket;
    if (!socket) socket = getenv("BE_SOCKET_PATH");
    if (!socket) socket = getenv("BE_SOCKET");
    if (!socket || !*socket) {
        fprintf(stderr,
                "[be-server] no socket path: pass SOCKET/--socket or set "
                "BE_SOCKET_PATH\n");
        be_server_print_usage(stderr);
        return BE_ERR_PROTOCOL;
    }

    lib = opt_lib ? opt_lib : pos_lib;
    if (!lib || !*lib) lib = getenv("BE_LIB_PATH");
    app_dir = opt_app_dir ? opt_app_dir : getenv("BE_APP_DIR");
    cmdline = opt_cmdline ? opt_cmdline : pos_cmdline;
    if (!cmdline || !*cmdline) cmdline = getenv("BE_CLIENT_CMDLINE");

    cfg->ready_fd = opt_ready_fd;
    if (cfg->ready_fd < 0) {
        env_ready_fd = getenv("BE_READY_FD");
        if (env_ready_fd && *env_ready_fd) {
            if (t02_parse_int(env_ready_fd, &cfg->ready_fd) != 0) {
                fprintf(stderr, "[be-server] bad BE_READY_FD='%s'\n",
                        env_ready_fd);
                return BE_ERR_PROTOCOL;
            }
        }
    }

    cfg->socket_path = socket;
    cfg->lib_path = (lib && *lib) ? lib : NULL;
    cfg->client_cmdline = (cmdline && *cmdline) ? cmdline : NULL;
    cfg->app_dir = (app_dir && *app_dir) ? app_dir : NULL;

    if (cfg->app_dir) be_t02_set_app_dir(cfg->app_dir);
    if (cfg->client_cmdline) be_t02_set_client_cmdline(cfg->client_cmdline);

    if (cfg->flags & BE_SERVER_F_VERBOSE) {
        fprintf(stderr,
                "[be-server] config: socket=%s lib=%s app_dir=%s ready_fd=%d "
                "listen_fd=%d flags=0x%x\n",
                cfg->socket_path, cfg->lib_path ? cfg->lib_path : "(auto)",
                cfg->app_dir ? cfg->app_dir : "(auto)", cfg->ready_fd,
                cfg->listen_fd, (unsigned)cfg->flags);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* run                                                                 */
/* ------------------------------------------------------------------ */

static void t02_install_signals(void) {
    static const int fatal[] = {SIGSEGV, SIGBUS, SIGABRT, SIGILL, SIGFPE};
    static const int graceful[] = {SIGTERM, SIGINT, SIGHUP, SIGQUIT, SIGUSR1,
                                   SIGUSR2};
    struct sigaction sa;
    struct sigaction ign;
    size_t i;

    memset(&sa, 0, sizeof(sa));
    sa.sa_sigaction = t02_signal_handler;
    sigemptyset(&sa.sa_mask);
    /* No SA_RESTART: the graceful signals must wake poll()/read(). */
    sa.sa_flags = SA_SIGINFO;
    for (i = 0; i < sizeof(fatal) / sizeof(fatal[0]); i++)
        sigaction(fatal[i], &sa, NULL);
    for (i = 0; i < sizeof(graceful) / sizeof(graceful[0]); i++)
        sigaction(graceful[i], &sa, NULL);

    /* A broken connection must never kill the server: writes also use
     * send(MSG_NOSIGNAL) below. */
    memset(&ign, 0, sizeof(ign));
    ign.sa_handler = SIG_IGN;
    sigemptyset(&ign.sa_mask);
    sigaction(SIGPIPE, &ign, NULL);
}

static int t02_arm_pdeathsig(const be_server_config *cfg) {
    if (cfg->flags & BE_SERVER_F_NO_PDEATHSIG) return 0;
    if (prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0) != 0) {
        fprintf(stderr, "[be-server] PR_SET_PDEATHSIG failed: %s\n",
                strerror(errno));
        return 0; /* non-fatal */
    }
    if (getppid() == 1) {
        fprintf(stderr, "[be-server] parent already exited; stopping\n");
        return BE_ERR_DISCONNECTED;
    }
    return 0;
}

int be_server_run(const be_server_config *cfg) {
    int rc;

    if (!cfg || !cfg->socket_path) return BE_ERR_PROTOCOL;
    g_stop = 0;
    g_original_parent = getppid();
    g_pdeathsig_enabled = !(cfg->flags & BE_SERVER_F_NO_PDEATHSIG);

    be_trace_init();
    t02_install_sigchld("startup");

    if (cfg->app_dir) be_t02_set_app_dir(cfg->app_dir);
    if (cfg->client_cmdline) be_t02_set_client_cmdline(cfg->client_cmdline);
    /* Auto-init is OFF by default: the server never calls global_init on its
     * own, so the app's real global_init (whenever it arrives) owns the
     * callbacks.  Opt in with --auto-init / BE_SERVER_FLAGS=auto-init /
     * BE_SERVER_AUTO_INIT=1; --no-auto-init always wins. */
    {
        int auto_init = 0;
        if (cfg->flags & BE_SERVER_F_NO_AUTO_INIT) {
            auto_init = 0;
        } else if (cfg->flags & T02_SERVER_F_AUTO_INIT) {
            auto_init = 1;
        } else {
            const char *e = getenv("BE_SERVER_AUTO_INIT");
            if (e && *e && strcmp(e, "0") != 0) auto_init = 1;
        }
        be_t02_set_auto_init(auto_init);
        g_auto_init_mode = auto_init;
    }

    rc = be_server_lib_open(cfg->lib_path);
    if (rc != 0) {
        fprintf(stderr, "[be-server] library load failed: %s\n",
                be_server_lib_error() ? be_server_lib_error() : be_status_name(rc));
        return rc;
    }
    fprintf(stderr, "[be-server] loaded %s (version %s)\n",
            cfg->lib_path ? cfg->lib_path : "(discovered)",
            be_lib_version() ? be_lib_version() : "?");

    /* Lazy initialisation: do NOT call global_init here.  The first request
     * decides: a client global_init installs the client's real callbacks;
     * any other known call triggers the server-trampoline init first.  This
     * keeps startup fast and lets the main process's first call own the
     * library callbacks (eliminates D01 for the main process). */
    fprintf(stderr,
            "[be-server] auto-init: %s (server never calls global_init on its "
            "own when disabled)\n",
            g_auto_init_mode ? "enabled (opt-in)" : "disabled (default)");

    if (pipe2(g_wake_pipe, O_CLOEXEC) != 0) {
        fprintf(stderr, "[be-server] pipe2(): %s\n", strerror(errno));
        be_trace_shutdown();
        return BE_ERR_IO;
    }
    fcntl(g_wake_pipe[0], F_SETFL, O_NONBLOCK);
    fcntl(g_wake_pipe[1], F_SETFL, O_NONBLOCK);
    t02_install_signals();

    rc = t02_arm_pdeathsig(cfg);
    if (rc != 0) {
        be_trace_shutdown();
        return rc;
    }

    rc = t02_setup_listen(cfg);
    if (rc != 0) {
        be_trace_shutdown();
        return rc;
    }
    fprintf(stderr, "[be-server] listening on %s (pid %u)\n", g_socket_path,
            (unsigned)getpid());

    if (cfg->ready_fd >= 0) {
        char b = 1;
        if (t02_write_full(cfg->ready_fd, &b, 1u) != 0) {
            fprintf(stderr, "[be-server] ready byte write failed: %s\n",
                    strerror(errno));
        }
        /* Deterministic readiness: T05 waits for the byte and then for EOF.
         * Never close 0/1/2 even if a (mis)configuration points there. */
        if (cfg->ready_fd > 2) close(cfg->ready_fd);
    }

    if (pthread_create(&g_watchdog_thread, NULL, t02_watchdog_main, NULL) == 0) {
        g_watchdog_started = 1;
    } else {
        fprintf(stderr,
                "[be-server] warning: parent watchdog thread not started: %s\n",
                strerror(errno));
    }

    /* T02-only signal/exit test hooks, after startup is ready. */
    {
        const char *iv = getenv("BE_SERVER_TEST_INTERCEPT");
        if (iv && *iv) {
            fprintf(stderr, "[be-server][test] invoking %s after ready\n", iv);
            if (!strcmp(iv, "exit")) exit(0);
            if (!strcmp(iv, "_exit")) _exit(0);
            if (!strcmp(iv, "_Exit")) _Exit(0);
            if (!strcmp(iv, "abort")) abort();
        }
    }
    {
        const char *tv = getenv("BE_SERVER_TEST_RAISE");
        if (tv && *tv) {
            int sig = atoi(tv);
            if (sig > 0 && sig < 65) {
                fprintf(stderr,
                        "[be-server][test] raising signal %d after ready\n", sig);
                /* LATX's raise()/kill() from the main thread fault here;
                 * a forked child delivering the signal is reliable (same
                 * path as an external kill). */
                {
                    pid_t child = fork();
                    if (child == 0) {
                        usleep(150000);
                        syscall(SYS_kill, getppid(), sig);
                        syscall(SYS_exit_group, 0);
                    }
                }
            }
        }
    }

    for (;;) {
        if (g_stop) break;
        rc = t02_accept_client();
        if (rc == BE_ERR_CANCELLED) break;
        if (rc != 0) {
            if (g_stop) break;
            fprintf(stderr, "[be-server] accept failed: %s; stopping\n",
                    be_status_name(rc));
            break;
        }
        t02_maybe_spawn_test_helper();
        t02_serve_connection();
        g_conn_active = 0;
        if (g_conn_fd >= 0) {
            close(g_conn_fd);
            g_conn_fd = -1;
        }
        g_loop_thread_valid = 0;
        fprintf(stderr, "[be-server] client disconnected\n");
        if (g_stop) break;
        if (!(cfg->flags & BE_SERVER_F_STAY_ON_EOF)) break;
    }

    {
        const char *dbg = getenv("BE_DEBUG");
        if (dbg && *dbg && strcmp(dbg, "0") != 0 &&
            be_server_thread_exit_count() > 0) {
            fprintf(stderr,
                    "[be-server] debug: intercepted thread exits=%d (%s)\n",
                    be_server_thread_exit_count(),
                    be_server_exit_policy_label());
        }
    }
    fprintf(stderr, "[be-server] shutdown reason=%s\n", t02_reason_text());
    g_stop = 1; /* let the parent watchdog leave its sleep loop */

    if (g_conn_fd >= 0) {
        g_conn_active = 0;
        close(g_conn_fd);
        g_conn_fd = -1;
    }
    if (g_listen_fd >= 0) {
        close(g_listen_fd);
        g_listen_fd = -1;
    }
    if (g_listen_fd_owned && g_socket_path[0]) {
        unlink(g_socket_path);
    }
    if (g_wake_pipe[0] >= 0) close(g_wake_pipe[0]);
    if (g_wake_pipe[1] >= 0) close(g_wake_pipe[1]);
    g_wake_pipe[0] = g_wake_pipe[1] = -1;
    be_trace_shutdown();
    if (g_watchdog_started) {
        pthread_join(g_watchdog_thread, NULL);
        g_watchdog_started = 0;
    }
    if (g_stop_signal) {
        int sig = (int)g_stop_signal;
        struct sigaction dfl;
        fprintf(stderr,
                "[be-server] re-raising signal %d (%s) after clean shutdown\n",
                sig, t02_signal_name(sig));
        memset(&dfl, 0, sizeof(dfl));
        sigemptyset(&dfl.sa_mask);
        dfl.sa_handler = SIG_DFL;
        sigaction(sig, &dfl, NULL);
        /* raise() can fault under LATX after worker threads have exited;
         * tgkill is the reliable "die with this signal" primitive. */
        syscall(SYS_tgkill, getpid(), (pid_t)syscall(SYS_gettid), sig);
        be_server_fast_exit(128 + sig);
    }
    return 0;
}
