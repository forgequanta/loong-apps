/*
 * server/main.c -- T02: be-server entry point + process-exit interposition.
 *
 * Owner: T02.  Configuration comes from be_server_config_from_args() (argv
 * then env); the runtime lives in server/rpc_server.c and server/library.c.
 *
 * Why _exit() instead of return
 * -----------------------------
 * The real closed-source library registers atexit/static destructors that
 * fault under LATX when the process unwinds normally (observed SIGBUS right
 * after main returned in the T02 probe).  be_server_run() performs the clean
 * shutdown that matters (close fds, unlink the socket, flush trace), then
 * main.c terminates with be_server_fast_exit() so no library destructor runs.
 *
 * Exit interposition (real-app evidence)
 * --------------------------------------
 * strace showed the server doing exit_group(0) ~5 s after startup with no
 * signal and no shutdown log: the dlopen'd library calls exit()/_exit()
 * directly.  For -rdynamic executables these wrappers interpose those calls
 * and emit a diagnostic + backtrace before terminating, so the next real-app
 * run shows *who* exited.  If the build lacks -rdynamic the symbols are not
 * in .dynsym and the wrapper cannot be reached from the shared library; the
 * tests report that explicitly (do not edit build.sh from this task).
 *
 * AS-safety: the first line is formatted by hand and written with write(2).
 * backtrace()/backtrace_symbols_fd() follow on a normal (non-signal) path.
 * BE_SERVER_EXIT_GUARD=0 disables the wrappers (plain libc behaviour).
 */

#define _GNU_SOURCE 1

#include "server/runtime.h"

#include <assert.h>
#include <execinfo.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <unistd.h>

extern void be_server_print_usage(FILE *fp);

/* ------------------------------------------------------------------ */
/* exit interposition                                                  */
/* ------------------------------------------------------------------ */

static int g_exit_guard = 1;
/* Non-main-thread policy for library-initiated exits.
 *   park   (default): log, count, and park the thread forever (no unwinding;
 *                     the library's C++ frames/TLS destructors are unsafe).
 *   thread: pthread_exit(NULL) (kept for experiments; may SIGBUS in the real
 *           library because it unwinds its frames).
 *   process: legacy exit_group (kills the host). */
enum { BE_EXIT_POLICY_PARK = 0, BE_EXIT_POLICY_THREAD = 1,
       BE_EXIT_POLICY_PROCESS = 2 };
static int g_exit_policy = BE_EXIT_POLICY_PARK;
static int g_exit_debug;
static pthread_t g_main_thread;
static int g_main_thread_valid;
static volatile int g_thread_exits;
static pthread_mutex_t g_seen_mu = PTHREAD_MUTEX_INITIALIZER;
static uintptr_t g_seen_caller[64];
static int g_seen_count;

__attribute__((constructor)) static void be_server_exit_guard_init(void) {
    const char *g = getenv("BE_SERVER_EXIT_GUARD");
    const char *p = getenv("BE_SERVER_EXIT_THREAD_POLICY");
    const char *d = getenv("BE_DEBUG");
    g_main_thread = pthread_self();
    g_main_thread_valid = 1;
    if (g && !strcmp(g, "0")) g_exit_guard = 0;
    if (p && !strcmp(p, "process")) g_exit_policy = BE_EXIT_POLICY_PROCESS;
    else if (p && !strcmp(p, "thread")) g_exit_policy = BE_EXIT_POLICY_THREAD;
    else g_exit_policy = BE_EXIT_POLICY_PARK;
    if (d && *d && strcmp(d, "0") != 0) g_exit_debug = 1;
}

const char *be_server_exit_policy_label(void) {
    switch (g_exit_policy) {
    case BE_EXIT_POLICY_THREAD: return "thread-exit";
    case BE_EXIT_POLICY_PROCESS: return "process";
    default: return "parked";
    }
}

int be_server_thread_exit_count(void) {
    return __atomic_load_n(&g_thread_exits, __ATOMIC_RELAXED);
}

static int be_server_on_main_thread(void) {
    return !g_main_thread_valid || pthread_equal(pthread_self(), g_main_thread);
}

/* One diagnostic line per unique caller address: library ExitManager retry
 * loops must not flood stderr. */
static int be_server_first_caller(uintptr_t caller) {
    int i, first = 0;
    pthread_mutex_lock(&g_seen_mu);
    for (i = 0; i < g_seen_count; i++) {
        if (g_seen_caller[i] == caller) {
            pthread_mutex_unlock(&g_seen_mu);
            return 0;
        }
    }
    if (g_seen_count < (int)(sizeof(g_seen_caller) / sizeof(g_seen_caller[0])))
        g_seen_caller[g_seen_count++] = caller;
    first = 1;
    pthread_mutex_unlock(&g_seen_mu);
    return first;
}

static size_t t02_put_str(char *b, size_t n, const char *s) {
    while (s && *s && n < 160u) b[n++] = *s++;
    return n;
}

static size_t t02_put_dec(char *b, size_t n, long v) {
    char tmp[20];
    int i = 0;
    unsigned long u = v < 0 ? (unsigned long)(-v) : (unsigned long)v;
    if (v < 0 && n < 160u) b[n++] = '-';
    do {
        tmp[i++] = (char)('0' + (u % 10u));
        u /= 10u;
    } while (u && i < (int)sizeof(tmp));
    while (i > 0 && n < 160u) b[n++] = tmp[--i];
    return n;
}

/* One hand-formatted, async-signal-safe line on fd 2. */
static void be_server_exit_line(const char *fn, int status,
                                const char *kind, const char *tname) {
    char b[192];
    size_t n = 0;
    n = t02_put_str(b, n, "[be-server] exit intercepted: fn=");
    n = t02_put_str(b, n, fn ? fn : "?");
    n = t02_put_str(b, n, " status=");
    n = t02_put_dec(b, n, status);
    n = t02_put_str(b, n, " ");
    n = t02_put_str(b, n, kind ? kind : "process-exit");
    n = t02_put_str(b, n, " pid=");
    n = t02_put_dec(b, n, (long)getpid());
    n = t02_put_str(b, n, " tid=");
    n = t02_put_dec(b, n, (long)syscall(SYS_gettid));
    if (tname && *tname) {
        n = t02_put_str(b, n, " name=");
        n = t02_put_str(b, n, tname);
    }
    n = t02_put_str(b, n, "\n");
    if (n) {
        ssize_t r = write(2, b, n);
        (void)r;
    }
}

static void be_server_exit_backtrace(void) {
    void *bt[48];
    int n = backtrace(bt, (int)(sizeof(bt) / sizeof(bt[0])));
    if (n > 0) backtrace_symbols_fd(bt, n, 2);
}

static void be_server_die_sigabrt(void) __attribute__((noreturn));
static void be_server_die_sigabrt(void) {
    struct sigaction dfl;
    memset(&dfl, 0, sizeof(dfl));
    sigemptyset(&dfl.sa_mask);
    dfl.sa_handler = SIG_DFL;
    sigaction(SIGABRT, &dfl, NULL);
    syscall(SYS_tgkill, getpid(), (pid_t)syscall(SYS_gettid), SIGABRT);
    syscall(SYS_exit_group, 134);
    __builtin_unreachable();
}

/* Intended normal exit: distinguish it from an intercepted library exit. */
void be_server_fast_exit(int status) __attribute__((noreturn));
void be_server_fast_exit(int status) {
    char b[96];
    size_t n = 0;
    n = t02_put_str(b, n, "[be-server] normal exit status=");
    n = t02_put_dec(b, n, status);
    n = t02_put_str(b, n, "\n");
    if (n) {
        ssize_t r = write(2, b, n);
        (void)r;
    }
    syscall(SYS_exit_group, status);
    __builtin_unreachable();
}

static void be_server_do_exit(const char *fn, int status, void *caller,
                              int do_flush) __attribute__((noreturn));
static void be_server_park_forever(void) {
    for (;;) {
        struct timespec ts;
        ts.tv_sec = 1;
        ts.tv_nsec = 0;
        (void)nanosleep(&ts, NULL);
    }
}

static void be_server_do_exit(const char *fn, int status, void *caller,
                              int do_flush) {
    if (!be_server_on_main_thread() && g_exit_policy != BE_EXIT_POLICY_PROCESS) {
        char tname[32];
        tname[0] = '\0';
        if (pthread_getname_np(pthread_self(), tname, sizeof(tname)) != 0)
            tname[0] = '\0';
        if (g_exit_guard && be_server_first_caller((uintptr_t)caller)) {
            be_server_exit_line(fn, status,
                                g_exit_policy == BE_EXIT_POLICY_PARK
                                    ? "thread-park"
                                    : "thread-exit",
                                g_exit_policy == BE_EXIT_POLICY_PARK ? tname
                                                                     : NULL);
            be_server_exit_backtrace();
        }
        __atomic_add_fetch(&g_thread_exits, 1, __ATOMIC_RELAXED);
        if (g_exit_policy == BE_EXIT_POLICY_PARK) {
            /* Do NOT unwind: the library's ExitManager thread owns C++ frames
             * and TLS destructors that are unsafe to run here.  Park it. */
            be_server_park_forever();
        }
        pthread_exit(NULL);
        __builtin_unreachable();
    }
    if (g_exit_guard) {
        be_server_exit_line(fn, status, "process-exit", NULL);
        be_server_exit_backtrace();
        {
            char b[96];
            size_t n = 0;
            if (g_exit_debug && be_server_thread_exit_count() > 0) {
                n = t02_put_str(b, n, "[be-server] debug: intercepted thread exits=");
                n = t02_put_dec(b, n, be_server_thread_exit_count());
                n = t02_put_str(b, n, " (");
                n = t02_put_str(b, n, be_server_exit_policy_label());
                n = t02_put_str(b, n, ")\n");
            }
            n = t02_put_str(b, n, "[be-server] shutdown reason=library-exit\n");
            (void)!write(2, b, n);
        }
        if (do_flush) fflush(NULL);
    }
    syscall(SYS_exit_group, status);
    __builtin_unreachable();
}

void exit(int status) {
    be_server_do_exit("exit", status, __builtin_return_address(0), 1);
}

void _exit(int status) {
    be_server_do_exit("_exit", status, __builtin_return_address(0), 0);
}

void _Exit(int status) {
    be_server_do_exit("_Exit", status, __builtin_return_address(0), 1);
}

void abort(void) {
    if (g_exit_guard) {
        be_server_exit_line("abort", 0, "process-exit", NULL);
        be_server_exit_backtrace();
    }
    be_server_die_sigabrt();
}

void __assert_fail(const char *assertion, const char *file, unsigned int line,
                   const char *function) {
    if (g_exit_guard) {
        be_server_exit_line("__assert_fail", 0, "process-exit", NULL);
        be_server_exit_backtrace();
    }
    (void)assertion;
    (void)file;
    (void)line;
    (void)function;
    be_server_die_sigabrt();
}

/* ------------------------------------------------------------------ */
/* entry                                                               */
/* ------------------------------------------------------------------ */

static int t02_wants_help(int argc, char **argv) {
    int i;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-h") || !strcmp(argv[i], "--help")) return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    be_server_config cfg;
    int rc;

    if (t02_wants_help(argc, argv)) {
        be_server_print_usage(stdout);
        return 0;
    }

    rc = be_server_config_from_args(argc, argv, &cfg);
    if (rc != 0) {
        return 2;
    }

    rc = be_server_run(&cfg);
    if (rc != 0) {
        fprintf(stderr, "[be-server] exiting with error: %s\n",
                be_status_name(rc));
        fflush(NULL);
        be_server_fast_exit(1);
    }

    fprintf(stderr, "[be-server] clean shutdown\n");
    fflush(NULL);
    be_server_fast_exit(0);
    return 0; /* unreachable */
}
