/*
 * proxy/lifecycle.c -- T05: process lifecycle for the x86_64 be-server.
 *
 * Responsibilities
 * ----------------
 *  - one server per socket path, spawned on demand by the loong64 proxy;
 *  - single-flight: N threads/第一次调用 callers may race, exactly one
 *    fork/exec happens and everybody else waits for the result;
 *  - restart: if the server dies, the next ensure() reaps it, removes the
 *    now-stale socket and spawns a new one (one automatic retry when the
 *    first spawn dies before it ever listens);
 *  - teardown: shutdown() sends SIGTERM, then SIGKILL, reaps, unlinks; an
 *    atexit handler covers the "client exits normally" case and
 *    PR_SET_PDEATHSIG covers the "client is killed" case (armed by
 *    proxy/spawn.c);
 *  - no fd leaks: ensure() never keeps a connection open, and every
 *    temporary fd is closed on all paths.
 *
 * Threading
 * ---------
 *  g_lock protects the path -> entry table and path generation.
 *  Each entry has its own mutex/condvar and a small state machine:
 *
 *      NEW --(spawner)--> SPAWNING --(ok)--> READY
 *                                   \--(err)-> FAILED --(next ensure)--> ...
 *
 *  Lock order is always g_lock -> entry mutex.  No lock is held while
 *  killing a process.  ensure() and shutdown() are each idempotent, but
 *  racing one against the other for the same path is not a supported
 *  pattern (T01 never does it).
 */

#define _GNU_SOURCE

#include "proxy/lifecycle.h"
#include "proxy/runtime.h"
#include "proxy/spawn_internal.h"

#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

enum be_lc_state {
    BE_LC_NEW = 0,
    BE_LC_SPAWNING = 1,
    BE_LC_READY = 2,
    BE_LC_FAILED = 3
};

typedef struct be_lc_entry {
    struct be_lc_entry *next;
    char path[BE_PATH_CAP];
    pid_t pid;          /* >0: spawned by us; 0: attached (unknown pid) */
    int owned;          /* 1: we spawned it and must kill it            */
    int state;
    int rc;             /* result of the last spawn attempt             */
    pid_t owner_pid;    /* process that created this entry (fork guard) */
    unsigned spawns;
    pthread_mutex_t mu;
    pthread_cond_t cv;
} be_lc_entry;

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static be_lc_entry *g_entries;
static unsigned long g_spawn_total;
static pthread_once_t g_once = PTHREAD_ONCE_INIT;
static __thread char g_last_error[BE_ERR_DETAIL_CAP];

/* Fork/zygote guard.
 *
 * Chromium creates zygote/renderer processes with fork() *without* exec().
 * Such a child inherits this module's memory: the entry table, the
 * atexit() handler and (through T01) the connected client fd.  Nothing in
 * that child may touch the parent's be-server, its socket, or the RPC
 * stream, so:
 *
 *   - g_owner_pid      pid of the process that created the state;
 *   - g_is_fork_child  set by the pthread_atfork() child handler.
 *
 * Every mutating entry point checks be_lifecycle_foreign_process() before
 * taking any lock (a forked child may have inherited a locked mutex) and
 * fails fast / no-ops.  The atexit handler is therefore harmless in a
 * zygote child, which is what killed the real app's server.
 */
static pid_t g_owner_pid;
static int g_is_fork_child;

int be_lifecycle_is_fork_child(void) { return g_is_fork_child; }

pid_t be_lifecycle_owner_pid(void) {
    return __atomic_load_n(&g_owner_pid, __ATOMIC_RELAXED);
}

static int lc_foreign_process(void) {
    pid_t owner;
    if (g_is_fork_child) return 1;
    owner = __atomic_load_n(&g_owner_pid, __ATOMIC_RELAXED);
    return owner != 0 && getpid() != owner;
}

static void set_last_error(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g_last_error, sizeof g_last_error, fmt, ap);
    va_end(ap);
}

const char *be_lifecycle_last_error(void) { return g_last_error; }

unsigned long be_lifecycle_spawn_count(void) {
    /* Monotonic counter, updated under different entry mutexes; atomic so
     * the diagnostic read never depends on g_lock. */
    return __atomic_load_n(&g_spawn_total, __ATOMIC_RELAXED);
}

static int64_t lc_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void lc_sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static void deadline_ts(int64_t deadline_ms, struct timespec *ts) {
    ts->tv_sec = (time_t)(deadline_ms / 1000);
    ts->tv_nsec = (long)((deadline_ms % 1000) * 1000000);
}

static uint32_t spawn_timeout_ms(void) {
    const char *env = getenv("BE_SPAWN_TIMEOUT_MS");
    long v;
    if (env && *env) {
        char *end = NULL;
        v = strtol(env, &end, 10);
        if (end && *end == '\0' && v >= (long)BE_SPAWN_TIMEOUT_MIN_MS) {
            if (v > (long)BE_SPAWN_TIMEOUT_MAX_MS)
                v = (long)BE_SPAWN_TIMEOUT_MAX_MS;
            return (uint32_t)v;
        }
    }
    return BE_SPAWN_TIMEOUT_DEFAULT_MS;
}

/* ------------------------------------------------------------------ */
/* entry table                                                         */
/* ------------------------------------------------------------------ */

static be_lc_entry *entry_create_locked(const char *path) {
    be_lc_entry *e = (be_lc_entry *)calloc(1, sizeof *e);
    pthread_condattr_t cattr;

    if (!e) return NULL;
    if (strlen(path) >= sizeof e->path) {
        free(e);
        return NULL;
    }
    strcpy(e->path, path);
    e->state = BE_LC_NEW;
    e->owner_pid = getpid();
    if (__atomic_load_n(&g_owner_pid, __ATOMIC_RELAXED) == 0)
        __atomic_store_n(&g_owner_pid, getpid(), __ATOMIC_RELAXED);
    pthread_mutex_init(&e->mu, NULL);
    pthread_condattr_init(&cattr);
    pthread_condattr_setclock(&cattr, CLOCK_MONOTONIC);
    pthread_cond_init(&e->cv, &cattr);
    pthread_condattr_destroy(&cattr);
    e->next = g_entries;
    g_entries = e;
    return e;
}

/* g_lock must be held. */
static be_lc_entry *entry_get_locked(const char *path) {
    be_lc_entry *e;
    for (e = g_entries; e; e = e->next) {
        if (strcmp(e->path, path) != 0) continue;
        if (e->owner_pid != getpid()) {
            /* Inherited across fork(): the memory is a copy, the server is
             * not our child and must never be killed by this process.  Drop
             * the bookkeeping; the normal probe will attach instead. */
            pthread_mutex_lock(&e->mu);
            e->pid = 0;
            e->owned = 0;
            e->state = BE_LC_NEW;
            e->rc = 0;
            e->owner_pid = getpid();
            pthread_mutex_unlock(&e->mu);
        }
        return e;
    }
    return entry_create_locked(path);
}

static be_lc_entry *entry_find(const char *path) {
    be_lc_entry *e;
    pthread_mutex_lock(&g_lock);
    e = entry_get_locked(path);
    pthread_mutex_unlock(&g_lock);
    return e;
}

/* ------------------------------------------------------------------ */
/* start / stop                                                        */
/* ------------------------------------------------------------------ */

/* Body of one spawn attempt.  Returns 0 on success and fills e->pid/owned. */
static int spawn_once(be_lc_entry *e, const char *path, uint32_t timeout_ms,
                      char *err, size_t errcap) {
    be_paths paths;
    pid_t pid;
    int ready_fd = -1;
    int rc;

    rc = be_paths_discover(&paths, err, errcap, 1);
    if (rc != 0) return rc;
    rc = be_socket_prepare_path(path, err, errcap);
    if (rc != 0) return rc;

    pid = be_spawn_server(&paths, path, &ready_fd, err, errcap);
    if (pid <= 0) return BE_ERR_NO_SERVER;

    rc = be_socket_wait_ready(path, pid, ready_fd, timeout_ms, err, errcap);
    if (ready_fd >= 0) close(ready_fd);

    if (rc == 0) {
        rc = be_socket_harden(path, err, errcap);
        if (rc == 0) {
            e->pid = pid;
            e->owned = 1;
            e->spawns++;
            __atomic_add_fetch(&g_spawn_total, 1, __ATOMIC_RELAXED);
            be_spawn_log("spawned be-server pid %ld for %s", (long)pid, path);
            return 0;
        }
        /* Insecure socket: never hand it to the caller. */
        be_spawn_log("socket %s failed hardening: %s", path, err);
    }

    /* Failure: make sure the half-started child is gone, then leave the
     * path clean for the retry. */
    (void)be_proc_terminate(pid, 500);
    {
        int st = BE_SOCK_ABSENT;
        char perr[BE_ERR_DETAIL_CAP];
        if (be_socket_probe(path, &st, perr, sizeof perr) == 0) {
            if (st == BE_SOCK_STALE) unlink(path);
        }
    }
    return (rc != 0) ? rc : BE_ERR_NO_SERVER;
}

/* Probe the path and deal with stale/hostile inodes.  Returns 0 with
 * *attached=1 when a live server is already there. */
static int prepare_slot(be_lc_entry *e, const char *path, int *attached,
                        char *err, size_t errcap) {
    int st = BE_SOCK_ABSENT;
    int rc;

    *attached = 0;
    rc = be_socket_probe(path, &st, err, errcap);
    if (rc != 0) return rc;

    switch (st) {
    case BE_SOCK_LIVE:
        rc = be_socket_check_owner(path, err, errcap);
        if (rc != 0) return rc;
        *attached = 1;
        e->pid = 0;
        e->owned = 0;
        be_spawn_log("attaching to existing be-server on %s", path);
        return 0;
    case BE_SOCK_STALE:
        be_spawn_log("removing stale socket %s", path);
        if (unlink(path) != 0 && errno != ENOENT) {
            snprintf(err, errcap, "unlink stale socket %s: %s", path,
                     strerror(errno));
            return BE_ERR_IO;
        }
        return 0;
    case BE_SOCK_ABSENT:
        return 0;
    case BE_SOCK_HOSTILE:
        snprintf(err, errcap,
                 "%s is a symlink; refusing to use it (possible attack)",
                 path);
        return BE_ERR_PEER_CRED;
    case BE_SOCK_NOT_SOCK:
    default:
        snprintf(err, errcap, "%s exists and is not a socket; refusing", path);
        return BE_ERR_PEER_CRED;
    }
}

/* Runs with e->mu held; waiters sleep on e->cv (which releases the mutex).
 * Returns 0 or a negative BE_ERR_*. */
static int do_start(be_lc_entry *e, const char *path, uint32_t timeout_ms) {
    char err[BE_ERR_DETAIL_CAP];
    int64_t start = lc_now_ms();
    int64_t deadline = start + (int64_t)timeout_ms;
    int attached = 0;
    int attempt, rc;

    if (lc_foreign_process()) {
        set_last_error("refusing to start be-server in a fork() child");
        return BE_ERR_UNSUPPORTED;
    }
    err[0] = '\0';

    if (e->pid > 0 && !be_proc_alive(e->pid)) {
        be_spawn_log("be-server pid %ld died; restarting", (long)e->pid);
        (void)be_proc_terminate(e->pid, 200);
        e->pid = 0;
        e->owned = 0;
    }

    rc = prepare_slot(e, path, &attached, err, sizeof err);
    if (rc != 0) goto fail;
    if (attached) return 0;

    for (attempt = 0; attempt < 2; attempt++) {
        int64_t now = lc_now_ms();
        uint32_t remaining;
        if (now >= deadline && attempt > 0) {
            snprintf(err, sizeof err, "timed out starting be-server on %s",
                     path);
            rc = BE_ERR_TIMEOUT;
            break;
        }
        remaining = (uint32_t)(deadline > now ? (deadline - now)
                                              : BE_SPAWN_TIMEOUT_MIN_MS);
        if (remaining < BE_SPAWN_TIMEOUT_MIN_MS)
            remaining = BE_SPAWN_TIMEOUT_MIN_MS;

        rc = spawn_once(e, path, remaining, err, sizeof err);
        if (rc == 0) return 0;

        be_spawn_log("spawn attempt %d for %s failed: %s", attempt + 1, path,
                     err);
        if (attempt == 0) {
            int st = BE_SOCK_ABSENT;
            char perr[BE_ERR_DETAIL_CAP];
            if (be_socket_probe(path, &st, perr, sizeof perr) == 0 &&
                st == BE_SOCK_STALE) {
                unlink(path);
            }
            lc_sleep_ms(50);
        }
    }

fail:
    set_last_error("%s", err[0] ? err : "be-server could not be started");
    be_spawn_log("ensure(%s) failed: %s", path, g_last_error);
    return (rc != 0) ? rc : BE_ERR_NO_SERVER;
}

/* Kill a server we own; keep entries allocated (bounded by the number of
 * distinct socket paths a process uses) so no other thread can ever touch
 * freed memory. */
static void shutdown_entry(be_lc_entry *e, uint32_t grace_ms) {
    pid_t pid;
    int owned, state;
    int64_t deadline;

    /* A fork() child (Chromium zygote/renderer) must never signal or unlink
     * anything: the server belongs to the parent.  Check before taking the
     * mutex, which may have been copied in a locked state. */
    if (lc_foreign_process()) return; /* fork() child: never signal */

    pthread_mutex_lock(&e->mu);
    /* Let an in-flight spawn finish before deciding what to kill. */
    deadline = lc_now_ms() + 10000;
    while (e->state == BE_LC_SPAWNING && lc_now_ms() < deadline) {
        struct timespec ts;
        deadline_ts(lc_now_ms() + 200, &ts);
        pthread_cond_timedwait(&e->cv, &e->mu, &ts);
    }
    pid = e->pid;
    owned = e->owned && (e->owner_pid == getpid());
    state = e->state;
    e->pid = 0;
    e->owned = 0;
    e->state = BE_LC_NEW;
    e->rc = 0;
    pthread_cond_broadcast(&e->cv);
    pthread_mutex_unlock(&e->mu);

    if (e->owner_pid != getpid()) {
        /* Forked copy: never signal the original process's server. */
        be_spawn_log("ignoring inherited lifecycle entry for %s", e->path);
        return;
    }

    if (pid > 0 && owned) {
        (void)be_proc_terminate(pid, grace_ms);
        be_spawn_log("stopped be-server pid %ld for %s", (long)pid, e->path);
    } else if (state == BE_LC_READY) {
        /* Attached server: the owner (another process/thread) decides when
         * it dies.  We only forget about it. */
        be_spawn_log("detached from shared be-server on %s", e->path);
        return;
    }

    /* Remove the socket we created; never unlink a live listener. */
    {
        int st = BE_SOCK_ABSENT;
        char err[BE_ERR_DETAIL_CAP];
        if (be_socket_probe(e->path, &st, err, sizeof err) == 0) {
            if (st == BE_SOCK_STALE) unlink(e->path);
        }
    }
}

/* ------------------------------------------------------------------ */
/* public: frozen hooks                                                */
/* ------------------------------------------------------------------ */

static void lc_atexit(void) { be_lifecycle_shutdown_all(); }
static pthread_once_t g_sweep_once = PTHREAD_ONCE_INIT;
static void lc_sweep_once(void) { (void)be_socket_sweep_stale(); }

/* Runs in the child right after fork().  Only a plain store: the child may
 * have inherited a locked mutex or a half-written heap, so no allocation,
 * no locks, no logging. */
static void lc_atfork_child(void) {
    /* Keep the inherited g_owner_pid: both the flag and the pid comparison
     * must agree that this process is not the owner. */
    g_is_fork_child = 1;
}

static void lc_register_once(void) {
    (void)pthread_atfork(NULL, NULL, lc_atfork_child);
    (void)atexit(lc_atexit);
}

static int lc_ensure(const char *path, uint32_t timeout_ms) {
    be_lc_entry *e;
    int64_t deadline;
    int rc;

    if (lc_foreign_process()) {
        set_last_error(
            "lifecycle is owned by pid %ld; this is fork() child pid %ld and "
            "must not spawn, attach to or shut down the parent's be-server",
            (long)be_lifecycle_owner_pid(), (long)getpid());
        return BE_ERR_UNSUPPORTED;
    }
    if (strlen(path) + 1 > BE_SUN_PATH_MAX) {
        set_last_error("socket path is %zu bytes; sun_path limit is %d",
                       strlen(path), BE_SUN_PATH_MAX - 1);
        return BE_ERR_INTERNAL;
    }
    e = entry_find(path);
    if (!e) {
        set_last_error("out of memory tracking lifecycle state for %s", path);
        return BE_ERR_INTERNAL;
    }
    if (timeout_ms == 0) timeout_ms = spawn_timeout_ms();
    deadline = lc_now_ms() + (int64_t)timeout_ms;

    pthread_mutex_lock(&e->mu);
    for (;;) {
        if (e->state == BE_LC_READY) {
            if (e->pid > 0) {
                if (be_proc_alive(e->pid)) {
                    pthread_mutex_unlock(&e->mu);
                    return 0;
                }
                be_spawn_log("be-server pid %ld is gone", (long)e->pid);
            } else {
                int st = BE_SOCK_ABSENT;
                char perr[BE_ERR_DETAIL_CAP];
                if (be_socket_probe(path, &st, perr, sizeof perr) == 0 &&
                    st == BE_SOCK_LIVE) {
                    pthread_mutex_unlock(&e->mu);
                    return 0;
                }
            }
            e->pid = 0;
            e->owned = 0;
            e->state = BE_LC_NEW;
        }
        if (e->state == BE_LC_FAILED) {
            /* A previous attempt failed; the next caller may retry. */
            e->state = BE_LC_NEW;
        }
        if (e->state == BE_LC_SPAWNING) {
            struct timespec ts;
            if (lc_now_ms() >= deadline) {
                set_last_error(
                    "timed out waiting for another thread to start "
                    "be-server on %s", path);
                pthread_mutex_unlock(&e->mu);
                return BE_ERR_TIMEOUT;
            }
            deadline_ts(deadline, &ts);
            (void)pthread_cond_timedwait(&e->cv, &e->mu, &ts);
            continue;
        }

        /* We are the spawner. */
        e->state = BE_LC_SPAWNING;
        rc = do_start(e, path, timeout_ms);
        e->rc = rc;
        e->state = (rc == 0) ? BE_LC_READY : BE_LC_FAILED;
        pthread_cond_broadcast(&e->cv);
        pthread_mutex_unlock(&e->mu);
        return rc;
    }
}

int be_lifecycle_ensure_path(const char *socket_path, uint32_t timeout_ms,
                             char *err, size_t errcap) {
    int rc;
    if (!socket_path || !*socket_path) {
        set_last_error("be_lifecycle_ensure_path: NULL socket path");
        if (err) snprintf(err, errcap, "%s", g_last_error);
        return BE_ERR_INTERNAL;
    }
    if (lc_foreign_process()) {
        set_last_error(
            "be_lifecycle_ensure_path: refusing to run in a fork() child "
            "(owner pid %ld, child pid %ld)",
            (long)be_lifecycle_owner_pid(), (long)getpid());
        if (err) snprintf(err, errcap, "%s", g_last_error);
        return BE_ERR_UNSUPPORTED;
    }
    (void)pthread_once(&g_once, lc_register_once);
    (void)pthread_once(&g_sweep_once, lc_sweep_once);
    rc = lc_ensure(socket_path, timeout_ms);
    if (rc != 0 && err) snprintf(err, errcap, "%s", g_last_error);
    return rc;
}

int be_client_lifecycle_ensure(be_client *c) {
    char path[BE_PATH_CAP];
    const char *client_path;
    char err[BE_ERR_DETAIL_CAP];
    int had_path = 0;
    int rc;

    if (!c) {
        set_last_error("be_client_lifecycle_ensure: NULL client");
        return BE_ERR_INTERNAL;
    }
    if (lc_foreign_process()) {
        set_last_error(
            "be_client_lifecycle_ensure: refusing to run in a fork() child "
            "(owner pid %ld, child pid %ld); the parent owns the server",
            (long)be_lifecycle_owner_pid(), (long)getpid());
        return BE_ERR_UNSUPPORTED;
    }
    (void)pthread_once(&g_once, lc_register_once);
    (void)pthread_once(&g_sweep_once, lc_sweep_once);

    /* Path resolution is serialised so that N threads sharing the default
     * client cannot generate N different paths. */
    pthread_mutex_lock(&g_lock);
    client_path = be_client_socket_path(c);
    if (client_path && *client_path) {
        had_path = 1;
        if (strlen(client_path) >= sizeof path) {
            pthread_mutex_unlock(&g_lock);
            set_last_error("client socket path is too long (%zu bytes)",
                           strlen(client_path));
            return BE_ERR_INTERNAL;
        }
        strcpy(path, client_path);
    } else {
        be_paths paths;
        rc = be_paths_discover(&paths, err, sizeof err, 1);
        if (rc != 0) {
            pthread_mutex_unlock(&g_lock);
            set_last_error("%s", err);
            return rc;
        }
        rc = be_socket_path_make(&paths, path, sizeof path, err, sizeof err);
        if (rc != 0) {
            pthread_mutex_unlock(&g_lock);
            set_last_error("%s", err);
            return rc;
        }
        be_client_set_socket_path(c, path);
        be_spawn_log("generated socket path %s", path);
    }
    pthread_mutex_unlock(&g_lock);

    rc = lc_ensure(path, 0);
    if (rc != 0) {
        /* Latch the resolved path so a retry reuses it instead of leaking
         * a new random name. */
        if (!had_path) be_client_set_socket_path(c, path);
    }
    return rc;
}

void be_client_lifecycle_shutdown(be_client *c) {
    char path[BE_PATH_CAP];
    const char *p;

    if (!c) return;
    if (lc_foreign_process()) {
        /* Chromium zygote/renderer child: the parent still owns the
         * server, so atexit()/destroy in a child must be a no-op. */
        set_last_error("ignore shutdown in fork() child (owner pid %ld)",
                       (long)be_lifecycle_owner_pid());
        return;
    }
    pthread_mutex_lock(&g_lock);
    p = be_client_socket_path(c);
    if (!p || !*p || strlen(p) >= sizeof path) {
        pthread_mutex_unlock(&g_lock);
        return;
    }
    strcpy(path, p);
    pthread_mutex_unlock(&g_lock);
    (void)be_lifecycle_shutdown_path(path);
}

/* ------------------------------------------------------------------ */
/* public: diagnostics                                                 */
/* ------------------------------------------------------------------ */

int be_lifecycle_shutdown_path(const char *socket_path) {
    be_lc_entry *e;
    if (!socket_path || !*socket_path) return BE_ERR_INTERNAL;
    if (lc_foreign_process()) {
        set_last_error(
            "be_lifecycle_shutdown_path: refusing to kill be-server from a "
            "fork() child (owner pid %ld, child pid %ld)",
            (long)be_lifecycle_owner_pid(), (long)getpid());
        return BE_ERR_UNSUPPORTED;
    }
    (void)pthread_once(&g_once, lc_register_once);
    pthread_mutex_lock(&g_lock);
    e = entry_get_locked(socket_path);
    pthread_mutex_unlock(&g_lock);
    if (!e) return BE_ERR_INTERNAL;
    shutdown_entry(e, BE_SHUTDOWN_GRACE_MS);
    return 0;
}

pid_t be_lifecycle_server_pid(const char *socket_path) {
    be_lc_entry *e;
    pid_t pid;
    if (!socket_path || !*socket_path) return -1;
    pthread_mutex_lock(&g_lock);
    e = entry_get_locked(socket_path);
    pthread_mutex_unlock(&g_lock);
    if (!e) return -1;
    pthread_mutex_lock(&e->mu);
    pid = e->pid;
    pthread_mutex_unlock(&e->mu);
    return pid;
}

int be_lifecycle_attached(const char *socket_path) {
    be_lc_entry *e;
    int v;
    if (!socket_path || !*socket_path) return 0;
    pthread_mutex_lock(&g_lock);
    e = entry_get_locked(socket_path);
    pthread_mutex_unlock(&g_lock);
    if (!e) return 0;
    pthread_mutex_lock(&e->mu);
    v = (e->state == BE_LC_READY && e->pid == 0);
    pthread_mutex_unlock(&e->mu);
    return v;
}

void be_lifecycle_shutdown_all(void) {
    be_lc_entry *e;

    /* atexit() handler.  In a fork() child this is the call that used to
     * kill the parent's be-server; it must do nothing there. */
    if (lc_foreign_process()) return; /* fork() child: never signal */
    pthread_mutex_lock(&g_lock);
    e = g_entries;
    pthread_mutex_unlock(&g_lock);

    for (; e; e = e->next) {
        shutdown_entry(e, 500);
    }
}

int be_lifecycle_verify_peer(int fd) {
    char err[BE_ERR_DETAIL_CAP];
    int rc = be_peer_verify(fd, 0, (uid_t)-1, err, sizeof err);
    if (rc != 0) set_last_error("%s", err);
    return rc;
}
