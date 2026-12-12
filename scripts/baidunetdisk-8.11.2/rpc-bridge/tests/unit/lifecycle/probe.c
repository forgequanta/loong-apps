/*
 * tests/unit/lifecycle/probe.c -- T05 lifecycle test driver.
 *
 * The proxy's real client object belongs to T01 (proxy/runtime.c), which may
 * not exist yet when T05 is developed.  This probe therefore provides a
 * minimal stand-in for the two frozen accessors lifecycle.c needs
 * (be_client_socket_path / be_client_set_socket_path) and drives the real
 * production code (proxy/spawn.c + proxy/lifecycle.c) through the public
 * be_client_lifecycle_ensure()/be_client_lifecycle_shutdown() hooks.
 *
 * Usage:
 *   be_lifecycle_probe daemon
 *       line protocol on stdin/stdout; one response line per command.
 *   be_lifecycle_probe paths | sockpath | ...
 *       one-shot mode for manual debugging.
 *
 * Daemon commands (see tests/unit/lifecycle/lifecycle_common.py):
 *   paths
 *   sockpath
 *   ensure [PATH] [TIMEOUT_MS]
 *   ensure-threads N [PATH] [TIMEOUT_MS]
 *   shutdown [PATH]
 *   status [PATH]
 *   spawns
 *   ping PATH
 *   peer PATH
 *   peer-wrong-pid PATH
 *   peer-wrong-uid PATH
 *   peer-expect PATH PID
 *   sockstat PATH
 *   fds
 *   zombies
 *   cycle N [PATH]
 *   exit
 *
 * Exit code is always 0 unless the probe itself could not start (tests
 * inspect the printed ERR lines).  The probe kills only servers it spawned
 * (through be_lifecycle_shutdown_all), never by pattern.
 */

#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "common/protocol.h"
#include "proxy/lifecycle.h"
#include "proxy/runtime.h"
#include "proxy/spawn_internal.h"

/* ------------------------------------------------------------------ */
/* minimal be_client stand-in (T01 owns the real one)                  */
/* ------------------------------------------------------------------ */

struct be_client {
    char path[BE_PATH_CAP];
};

static pthread_mutex_t g_client_mu = PTHREAD_MUTEX_INITIALIZER;
static __thread char g_path_tls[BE_PATH_CAP];

const char *be_client_socket_path(const be_client *c) {
    const char *ret = NULL;
    pthread_mutex_lock(&g_client_mu);
    if (c && c->path[0]) {
        snprintf(g_path_tls, sizeof g_path_tls, "%s", c->path);
        ret = g_path_tls;
    }
    pthread_mutex_unlock(&g_client_mu);
    return ret;
}

void be_client_set_socket_path(be_client *c, const char *path) {
    if (!c) return;
    pthread_mutex_lock(&g_client_mu);
    if (path)
        snprintf(c->path, sizeof c->path, "%s", path);
    else
        c->path[0] = '\0';
    pthread_mutex_unlock(&g_client_mu);
}

static be_client g_client;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static void out(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vprintf(fmt, ap);
    va_end(ap);
    putchar('\n');
    fflush(stdout);
}

static int setup_path(const char *path) {
    if (!path) return 0;
    if (strlen(path) >= sizeof g_client.path) {
        out("ERR %d socket path too long", BE_ERR_INTERNAL);
        return -1;
    }
    be_client_set_socket_path(&g_client, path);
    return 0;
}

static const char *client_path_or_null(void) {
    return g_client.path[0] ? g_client.path : NULL;
}

static int write_full(int fd, const void *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, (const char *)buf + off, len - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int read_full(int fd, void *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, (char *)buf + off, len - off);
        if (n <= 0) {
            if (n < 0 && errno == EINTR) continue;
            return -1;
        }
        off += (size_t)n;
    }
    return 0;
}

static int count_fds(void) {
    DIR *d = opendir("/proc/self/fd");
    struct dirent *de;
    int n = 0;
    if (!d) return -1;
    while ((de = readdir(d)) != NULL) {
        if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0)
            continue;
        n++;
    }
    closedir(d);
    return n - 1; /* the DIR fd itself */
}

static int count_zombies(void) {
    DIR *d = opendir("/proc");
    struct dirent *de;
    long self = (long)getpid();
    int n = 0;
    if (!d) return -1;
    while ((de = readdir(d)) != NULL) {
        char path[64], line[1024];
        FILE *f;
        char *rp;
        char state;
        long ppid;
        if (de->d_name[0] < '0' || de->d_name[0] > '9') continue;
        snprintf(path, sizeof path, "/proc/%s/stat", de->d_name);
        f = fopen(path, "re");
        if (!f) continue;
        if (!fgets(line, sizeof line, f)) {
            fclose(f);
            continue;
        }
        fclose(f);
        rp = strrchr(line, ')');
        if (!rp) continue;
        if (sscanf(rp + 1, " %c %ld", &state, &ppid) != 2) continue;
        if (ppid == self && state == 'Z') n++;
    }
    closedir(d);
    return n;
}

static long long now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (long long)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

/* ------------------------------------------------------------------ */
/* commands                                                            */
/* ------------------------------------------------------------------ */

static int cmd_paths(void) {
    be_paths p;
    char err[BE_ERR_DETAIL_CAP];
    int rc = be_paths_discover(&p, err, sizeof err, 0);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    out("OK app=%s server=%s lib=%s x86=%s from_env=%d from_dladdr=%d",
        p.app_dir, p.server, p.lib, p.x86_lib_dir, p.app_dir_from_env,
        p.app_dir_from_dladdr);
    return 0;
}

static int cmd_sockpath(void) {
    be_paths p;
    char err[BE_ERR_DETAIL_CAP];
    char sock[BE_SUN_PATH_MAX];
    int rc = be_paths_discover(&p, err, sizeof err, 0);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    rc = be_socket_path_make(&p, sock, sizeof sock, err, sizeof err);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    out("OK path=%s len=%zu", sock, strlen(sock));
    return 0;
}

static int cmd_ensure(const char *path, const char *timeout_s) {
    char err[BE_ERR_DETAIL_CAP];
    unsigned long spawns;
    uint32_t t = 0;
    int rc;

    if (setup_path(path) != 0) return -1;
    if (timeout_s && *timeout_s) t = (uint32_t)strtoul(timeout_s, NULL, 10);
    err[0] = '\0';
    if (t) {
        rc = be_lifecycle_ensure_path(g_client.path, t, err, sizeof err);
    } else {
        rc = be_client_lifecycle_ensure(&g_client);
        if (rc != 0) {
            snprintf(err, sizeof err, "%s", be_lifecycle_last_error());
        }
    }
    spawns = be_lifecycle_spawn_count();
    if (rc != 0) {
        out("ERR %d %s path=%s spawns=%lu", rc,
            err[0] ? err : be_lifecycle_last_error(), g_client.path, spawns);
        return -1;
    }
    out("OK pid=%ld path=%s spawns=%lu attached=%d",
        (long)be_lifecycle_server_pid(g_client.path), g_client.path, spawns,
        be_lifecycle_attached(g_client.path));
    return 0;
}

typedef struct th_ctx {
    const char *path;
    int rc;
} th_ctx;

static void *th_ensure(void *arg) {
    th_ctx *c = (th_ctx *)arg;
    if (c->path) setup_path(c->path);
    c->rc = be_client_lifecycle_ensure(&g_client);
    return NULL;
}

static int cmd_ensure_threads(const char *n_s, const char *path,
                              const char *timeout_s) {
    int n = n_s ? atoi(n_s) : 0;
    pthread_t *th;
    th_ctx *ctx;
    unsigned long spawns;
    int i, ok = 0, errors = 0;
    char pids[1024] = "";

    if (n <= 0 || n > 64) {
        out("ERR %d bad thread count", BE_ERR_INTERNAL);
        return -1;
    }
    if (setup_path(path) != 0) return -1;
    (void)timeout_s;

    th = (pthread_t *)calloc((size_t)n, sizeof *th);
    ctx = (th_ctx *)calloc((size_t)n, sizeof *ctx);
    if (!th || !ctx) {
        free(th);
        free(ctx);
        out("ERR %d out of memory", BE_ERR_INTERNAL);
        return -1;
    }
    for (i = 0; i < n; i++) {
        ctx[i].path = NULL; /* share whatever the client has */
        pthread_create(&th[i], NULL, th_ensure, &ctx[i]);
    }
    for (i = 0; i < n; i++) {
        pthread_join(th[i], NULL);
        if (ctx[i].rc == 0) {
            char one[64];
            ok++;
            snprintf(one, sizeof one, "%ld,", (long)be_lifecycle_server_pid(
                                                    g_client.path));
            strncat(pids, one, sizeof pids - strlen(pids) - 1);
        } else {
            errors++;
        }
    }
    spawns = be_lifecycle_spawn_count();
    {
        size_t plen = strlen(pids);
        if (plen && pids[plen - 1] == ',') pids[plen - 1] = '\0';
    }
    out("OK n=%d ok=%d errors=%d spawns=%lu path=%s pids=%s", n, ok, errors,
        spawns, g_client.path, pids);
    free(th);
    free(ctx);
    return (errors == 0) ? 0 : -1;
}

static int cmd_shutdown(const char *path) {
    if (path) {
        int rc = be_lifecycle_shutdown_path(path);
        if (rc != 0) {
            out("ERR %d shutdown %s", rc, path);
            return -1;
        }
        out("OK shutdown path=%s", path);
        return 0;
    }
    if (!client_path_or_null()) {
        out("ERR %d no client path", BE_ERR_INTERNAL);
        return -1;
    }
    be_client_lifecycle_shutdown(&g_client);
    out("OK shutdown path=%s", g_client.path);
    return 0;
}

static int cmd_status(const char *path) {
    const char *p = path ? path : client_path_or_null();
    struct stat st;
    int have;
    pid_t pid;
    if (!p) {
        out("ERR %d no path", BE_ERR_INTERNAL);
        return -1;
    }
    pid = be_lifecycle_server_pid(p);
    have = lstat(p, &st) == 0;
    out("OK pid=%ld attached=%d path=%s exists=%d socket=%d mode=%04o "
        "spawns=%lu",
        (long)pid, be_lifecycle_attached(p), p, have,
        have ? (S_ISSOCK(st.st_mode) ? 1 : 0) : 0,
        have ? (unsigned)(st.st_mode & 07777) : 0,
        be_lifecycle_spawn_count());
    return 0;
}

static int cmd_ping(const char *path) {
    char err[BE_ERR_DETAIL_CAP];
    be_msg_header h, r;
    int fd = -1, vm = 0, rc;
    long long t0, t1;

    if (!path) {
        out("ERR %d ping needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    t0 = now_ms();
    rc = be_connect_path(path, 0, 5000, &fd, err, sizeof err);
    if (rc != 0) {
        out("ERR %d %s ms=%lld", rc, err, now_ms() - t0);
        return -1;
    }
    be_header_init(&h, BE_MSG_REQUEST, 0, 1, BE_FN_ID_PING, 0);
    if (write_full(fd, &h, sizeof h) != 0 ||
        read_full(fd, &r, sizeof r) != 0) {
        close(fd);
        out("ERR %d ping I/O failed", BE_ERR_IO);
        return -1;
    }
    t1 = now_ms();
    rc = be_header_validate(&r, &vm);
    if (rc != 0) {
        close(fd);
        out("ERR %d bad response header", rc);
        return -1;
    }
    if (r.type != BE_MSG_RESPONSE || r.request_id != 1) {
        close(fd);
        out("ERR %d unexpected response type=%u id=%llu", BE_ERR_PROTOCOL,
            (unsigned)r.type, (unsigned long long)r.request_id);
        return -1;
    }
    if (r.payload_len > 0 && r.payload_len <= 64) {
        unsigned char payload[64];
        if (read_full(fd, payload, r.payload_len) != 0) {
            close(fd);
            out("ERR %d ping payload read failed", BE_ERR_IO);
            return -1;
        }
    }
    close(fd);
    out("OK ping ms=%lld", t1 - t0);
    return 0;
}

static int connect_raw(const char *path, int *fd, char *err, size_t ecap) {
    return be_connect_path(path, 0, 5000, fd, err, ecap);
}

static int cmd_peer(const char *path) {
    char err[BE_ERR_DETAIL_CAP];
    pid_t pid = 0;
    uid_t uid = 0;
    int fd = -1, rc;
    if (!path) {
        out("ERR %d peer needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    rc = connect_raw(path, &fd, err, sizeof err);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    rc = be_peer_cred(fd, &pid, &uid, err, sizeof err);
    if (rc == 0) {
        rc = be_lifecycle_verify_peer(fd);
        if (rc != 0) snprintf(err, sizeof err, "%s", be_lifecycle_last_error());
    }
    close(fd);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    out("OK pid=%ld uid=%u self=%u", (long)pid, (unsigned)uid,
        (unsigned)geteuid());
    return 0;
}

static int cmd_peer_expect(const char *path, const char *pid_s) {
    char err[BE_ERR_DETAIL_CAP];
    int fd = -1, rc;
    pid_t pid = (pid_t)strtol(pid_s ? pid_s : "0", NULL, 10);
    if (!path) {
        out("ERR %d peer-expect needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    rc = be_connect_path(path, pid, 5000, &fd, err, sizeof err);
    if (fd >= 0) close(fd);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    out("OK peer pid=%ld", (long)pid);
    return 0;
}

static int cmd_peer_wrong_pid(const char *path) {
    char err[BE_ERR_DETAIL_CAP];
    pid_t pid = 0;
    uid_t uid = 0;
    int fd = -1, rc;
    if (!path) {
        out("ERR %d peer-wrong-pid needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    rc = connect_raw(path, &fd, err, sizeof err);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    if (be_peer_cred(fd, &pid, &uid, err, sizeof err) != 0) {
        close(fd);
        out("ERR %d %s", BE_ERR_PEER_CRED, err);
        return -1;
    }
    rc = be_peer_verify(fd, pid + 1, (uid_t)-1, err, sizeof err);
    close(fd);
    if (rc == 0) {
        out("ERR %d wrong pid was accepted", BE_ERR_PEER_CRED);
        return -1;
    }
    out("OK rejected rc=%d msg=%s", rc, err);
    return 0;
}

static int cmd_peer_wrong_uid(const char *path) {
    char err[BE_ERR_DETAIL_CAP];
    pid_t pid = 0;
    uid_t uid = 0;
    int fd = -1, rc;
    if (!path) {
        out("ERR %d peer-wrong-uid needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    rc = connect_raw(path, &fd, err, sizeof err);
    if (rc != 0) {
        out("ERR %d %s", rc, err);
        return -1;
    }
    if (be_peer_cred(fd, &pid, &uid, err, sizeof err) != 0) {
        close(fd);
        out("ERR %d %s", BE_ERR_PEER_CRED, err);
        return -1;
    }
    rc = be_peer_verify(fd, 0, uid + 1, err, sizeof err);
    close(fd);
    if (rc == 0) {
        out("ERR %d wrong uid was accepted", BE_ERR_PEER_CRED);
        return -1;
    }
    out("OK rejected rc=%d msg=%s", rc, err);
    return 0;
}

static int cmd_sockstat(const char *path) {
    struct stat st;
    if (!path) {
        out("ERR %d sockstat needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    if (lstat(path, &st) != 0) {
        out("OK exists=0 errno=%d", errno);
        return 0;
    }
    out("OK exists=1 socket=%d link=%d dir=%d mode=%04o uid=%u",
        S_ISSOCK(st.st_mode) ? 1 : 0, S_ISLNK(st.st_mode) ? 1 : 0,
        S_ISDIR(st.st_mode) ? 1 : 0, (unsigned)(st.st_mode & 07777),
        (unsigned)st.st_uid);
    return 0;
}

static int cmd_info(void) {
    out("OK pid=%ld owner=%ld fork_child=%d", (long)getpid(),
        (long)be_lifecycle_owner_pid(), be_lifecycle_is_fork_child());
    return 0;
}

typedef struct be_child_report {
    int rc_ensure;
    int rc_path;
    int rc_shutdown;
    int marker;
} be_child_report;

/* Parent already ensured a server.  Fork like Chromium's zygote (no exec),
 * let the child either _exit(), exit() (atexit runs!) or call T05, then
 * report what the child saw. */
static int cmd_fork_exit(const char *mode, const char *path) {
    int fds[2];
    pid_t child;
    int st = 0;
    be_child_report rep;
    ssize_t n;

    if (!mode) mode = "_exit";
    if (setup_path(path) != 0) return -1;
    if (!client_path_or_null()) {
        out("ERR %d fork-exit needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    memset(&rep, 0, sizeof rep);
    if (pipe(fds) != 0) {
        out("ERR %d pipe failed", BE_ERR_INTERNAL);
        return -1;
    }
    child = fork();
    if (child < 0) {
        close(fds[0]);
        close(fds[1]);
        out("ERR %d fork failed", BE_ERR_INTERNAL);
        return -1;
    }
    if (child == 0) {
        close(fds[0]);
        if (strcmp(mode, "ensure") == 0) {
            rep.rc_ensure = be_client_lifecycle_ensure(&g_client);
            rep.rc_path = be_lifecycle_ensure_path(g_client.path, 1000, NULL,
                                                   0);
            rep.rc_shutdown = be_lifecycle_shutdown_path(g_client.path);
            rep.marker = 1;
            (void)!write(fds[1], &rep, sizeof rep);
            _exit(0);
        }
        if (strcmp(mode, "shutdown") == 0) {
            be_client_lifecycle_shutdown(&g_client);
            rep.rc_shutdown = be_lifecycle_shutdown_path(g_client.path);
            rep.marker = 2;
            (void)!write(fds[1], &rep, sizeof rep);
            _exit(0);
        }
        rep.marker = (strcmp(mode, "exit") == 0) ? 3 : 4;
        (void)!write(fds[1], &rep, sizeof rep);
        close(fds[1]);
        if (rep.marker == 3) exit(0); /* atexit -> shutdown_all in child */
        _exit(0);
    }
    close(fds[1]);
    do {
        n = read(fds[0], &rep, sizeof rep);
    } while (n < 0 && errno == EINTR);
    close(fds[0]);
    if (n != (ssize_t)sizeof rep) memset(&rep, 0, sizeof rep);
    while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
    }
    out("OK child=%ld mode=%s marker=%d rc_ensure=%d rc_path=%d "
        "rc_shutdown=%d status=%d",
        (long)child, mode, rep.marker, rep.rc_ensure, rep.rc_path,
        rep.rc_shutdown, st);
    return 0;
}

/* N x (fork; child exit() -> atexit).  The parent's server must survive and
 * never be replaced; the socket must not churn. */
static int cmd_fork_loop(const char *n_s, const char *path) {
    int n = n_s ? atoi(n_s) : 0;
    int i, errors = 0;
    pid_t server;
    struct stat sb;

    if (setup_path(path) != 0) return -1;
    if (!client_path_or_null()) {
        out("ERR %d fork-loop needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    if (n <= 0 || n > 200) {
        out("ERR %d bad cycle count", BE_ERR_INTERNAL);
        return -1;
    }
    server = be_lifecycle_server_pid(g_client.path);
    if (server <= 0) {
        out("ERR %d no server; ensure first", BE_ERR_NO_SERVER);
        return -1;
    }
    for (i = 0; i < n; i++) {
        pid_t child = fork();
        int st = 0;
        if (child < 0) {
            errors++;
            break;
        }
        if (child == 0) exit(0); /* atexit runs in the fork child */
        while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
        }
        if (!be_proc_alive(server)) errors++;
        if (be_lifecycle_server_pid(g_client.path) != server) errors++;
        if (lstat(g_client.path, &sb) != 0 || !S_ISSOCK(sb.st_mode)) errors++;
    }
    out("OK cycles=%d errors=%d pid=%ld spawns=%lu", n, errors, (long)server,
        be_lifecycle_spawn_count());
    return errors ? -1 : 0;
}

static int cmd_fork_shutdown(const char *path) {
    pid_t child;
    int st = 0;

    if (setup_path(path) != 0) return -1;
    if (!client_path_or_null()) {
        out("ERR %d fork-shutdown needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    child = fork();
    if (child < 0) {
        out("ERR %d fork failed", BE_ERR_INTERNAL);
        return -1;
    }
    if (child == 0) {
        /* A forked copy must not kill the original process's server. */
        be_lifecycle_shutdown_all();
        _exit(0);
    }
    while (waitpid(child, &st, 0) < 0 && errno == EINTR) {
    }
    out("OK child=%ld status=%d", (long)child, st);
    return 0;
}

static int cmd_cycle(const char *n_s, const char *path) {
    int n = n_s ? atoi(n_s) : 0;
    int i, errors = 0;
    char err[BE_ERR_DETAIL_CAP];
    if (n <= 0 || n > 1000) {
        out("ERR %d bad cycle count", BE_ERR_INTERNAL);
        return -1;
    }
    if (setup_path(path) != 0) return -1;
    if (!client_path_or_null()) {
        out("ERR %d cycle needs a path", BE_ERR_INTERNAL);
        return -1;
    }
    for (i = 0; i < n; i++) {
        int rc = be_client_lifecycle_ensure(&g_client);
        if (rc != 0) {
            errors++;
            snprintf(err, sizeof err, "%s", be_lifecycle_last_error());
            break;
        }
        be_client_lifecycle_shutdown(&g_client);
        if (be_lifecycle_server_pid(g_client.path) > 0) {
            /* shutdown must clear the owner */
            errors++;
            break;
        }
    }
    out("OK cycles=%d errors=%d spawns=%lu path=%s", n, errors,
        be_lifecycle_spawn_count(), g_client.path);
    return errors ? -1 : 0;
}

/* ------------------------------------------------------------------ */
/* daemon loop                                                         */
/* ------------------------------------------------------------------ */

static int run_command(char *line) {
    char *tok[6];
    int n = 0;
    char *save = NULL;
    char *t;

    for (t = strtok_r(line, " \t", &save); t && n < 6;
         t = strtok_r(NULL, " \t", &save)) {
        tok[n++] = t;
    }
    if (n == 0) return 0;

    if (strcmp(tok[0], "sweep") == 0) {
        int removed = be_socket_sweep_stale();
        out("OK removed=%d", removed);
        return 0;
    }
    if (strcmp(tok[0], "paths") == 0) return cmd_paths();
    if (strcmp(tok[0], "sockpath") == 0) return cmd_sockpath();
    if (strcmp(tok[0], "spawns") == 0) {
        out("OK spawns=%lu", be_lifecycle_spawn_count());
        return 0;
    }
    if (strcmp(tok[0], "ensure") == 0)
        return cmd_ensure(n > 1 ? tok[1] : NULL, n > 2 ? tok[2] : NULL);
    if (strcmp(tok[0], "ensure-threads") == 0)
        return cmd_ensure_threads(n > 1 ? tok[1] : NULL,
                                  n > 2 ? tok[2] : NULL,
                                  n > 3 ? tok[3] : NULL);
    if (strcmp(tok[0], "shutdown") == 0)
        return cmd_shutdown(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "status") == 0)
        return cmd_status(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "ping") == 0)
        return cmd_ping(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "peer") == 0)
        return cmd_peer(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "peer-expect") == 0)
        return cmd_peer_expect(n > 1 ? tok[1] : NULL,
                               n > 2 ? tok[2] : NULL);
    if (strcmp(tok[0], "peer-wrong-pid") == 0)
        return cmd_peer_wrong_pid(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "peer-wrong-uid") == 0)
        return cmd_peer_wrong_uid(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "sockstat") == 0)
        return cmd_sockstat(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "fds") == 0) {
        out("OK fds=%d", count_fds());
        return 0;
    }
    if (strcmp(tok[0], "zombies") == 0) {
        out("OK zombies=%d", count_zombies());
        return 0;
    }
    if (strcmp(tok[0], "info") == 0) return cmd_info();
    if (strcmp(tok[0], "fork-exit") == 0)
        return cmd_fork_exit(n > 1 ? tok[1] : NULL, n > 2 ? tok[2] : NULL);
    if (strcmp(tok[0], "fork-loop") == 0)
        return cmd_fork_loop(n > 1 ? tok[1] : NULL, n > 2 ? tok[2] : NULL);
    if (strcmp(tok[0], "fork-shutdown") == 0)
        return cmd_fork_shutdown(n > 1 ? tok[1] : NULL);
    if (strcmp(tok[0], "cycle") == 0)
        return cmd_cycle(n > 1 ? tok[1] : NULL, n > 2 ? tok[2] : NULL);
    if (strcmp(tok[0], "exit") == 0) {
        be_lifecycle_shutdown_all();
        out("OK exit");
        return 1;
    }
    out("ERR %d unknown command: %s", BE_ERR_INTERNAL, tok[0]);
    return 0;
}

int main(int argc, char **argv) {
    char line[8192];

    signal(SIGPIPE, SIG_IGN);

    if (argc > 1 && strcmp(argv[1], "daemon") == 0) {
        setvbuf(stdin, NULL, _IOLBF, 0);
        while (fgets(line, sizeof line, stdin)) {
            size_t n = strlen(line);
            while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r'))
                line[--n] = '\0';
            if (run_command(line) == 1) break;
        }
        be_lifecycle_shutdown_all();
        return 0;
    }

    /* one-shot mode: join argv[1..] with spaces and run once */
    {
        char cmd[4096];
        size_t off = 0;
        int i;
        cmd[0] = '\0';
        for (i = 1; i < argc && off + 1 < sizeof cmd; i++) {
            int w = snprintf(cmd + off, sizeof cmd - off, "%s%s",
                             i == 1 ? "" : " ", argv[i]);
            if (w < 0) break;
            off += (size_t)w;
        }
        if (!cmd[0]) {
            fprintf(stderr,
                    "usage: %s daemon | paths | sockpath | ...\n", argv[0]);
            return 2;
        }
        (void)run_command(cmd);
        be_lifecycle_shutdown_all();
    }
    return 0;
}
