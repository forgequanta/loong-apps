/*
 * proxy/spawn.c -- T05: be-server path discovery, spawning and the Unix
 * socket plumbing shared by proxy/lifecycle.c.
 *
 * Rules implemented here (docs/rpc-bridge/notes/T05.md has the long form):
 *   - no compile-time install path: APP_DIR comes from BE_APP_DIR or
 *     dladdr(self), the server/library/x86 dir come from APP_DIR or env;
 *   - one socket per client, mode 0600, name be-<pid>-<8 hex>.sock,
 *     path always shorter than sizeof(sun_path);
 *   - the child gets PR_SET_PDEATHSIG(SIGTERM), its own session, 0/1/2
 *     redirected away from the parent's stdio and every unrelated fd
 *     closed; the parent never blocks forever on a broken server;
 *   - a live listener is never disturbed by the stale-socket probe
 *     (SO_ACCEPTCON is checked before any connect is attempted).
 */

#define _GNU_SOURCE

#include "proxy/spawn_internal.h"

#include <dirent.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/types.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef SYS_close_range
#define SYS_close_range 436
#endif

extern char **environ;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

static int64_t be_now_ms(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
}

static void be_sleep_ms(uint32_t ms) {
    struct timespec ts;
    ts.tv_sec = (time_t)(ms / 1000u);
    ts.tv_nsec = (long)(ms % 1000u) * 1000000L;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) {
    }
}

static void set_err(char *err, size_t cap, const char *fmt, ...) {
    if (!err || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static int copy_str(char *dst, size_t cap, const char *src) {
    size_t n;
    if (!dst || !src || cap == 0) return -1;
    n = strlen(src);
    if (n >= cap) return -1;
    memcpy(dst, src, n + 1);
    return 0;
}

static int path_join(char *out, size_t cap, const char *dir, const char *name) {
    int n = snprintf(out, cap, "%s/%s", dir, name);
    return (n < 0 || (size_t)n >= cap) ? -1 : 0;
}

int be_spawn_log_enabled(void) {
    const char *d = getenv("BE_DEBUG");
    const char *l = getenv("BE_LOG");
    return (d && *d && strcmp(d, "0") != 0) ||
           (l && *l && strcmp(l, "0") != 0);
}

void be_spawn_log(const char *fmt, ...) {
    va_list ap;
    if (!be_spawn_log_enabled()) return;
    fputs("[be-proxy] ", stderr);
    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fputc('\n', stderr);
    fflush(stderr);
}

/* ------------------------------------------------------------------ */
/* path discovery                                                      */
/* ------------------------------------------------------------------ */

static void trim_trailing_slashes(char *p) {
    size_t n = strlen(p);
    while (n > 1 && p[n - 1] == '/') {
        p[n - 1] = '\0';
        n--;
    }
}

int be_paths_discover(be_paths *out, char *err, size_t errcap,
                      int need_server) {
    const char *env;
    char self[BE_PATH_CAP];

    if (!out) {
        set_err(err, errcap, "be_paths_discover: NULL out");
        return BE_ERR_INTERNAL;
    }
    memset(out, 0, sizeof *out);

    env = getenv("BE_APP_DIR");
    if (env && *env) {
        if (copy_str(out->app_dir, sizeof out->app_dir, env) != 0) {
            set_err(err, errcap, "BE_APP_DIR is too long (%zu bytes)",
                    strlen(env));
            return BE_ERR_INTERNAL;
        }
        out->app_dir_from_env = 1;
    } else {
        Dl_info info;
        self[0] = '\0';
        /* Non-static on purpose: the symbol must be reachable through the
         * dynamic symbol table for dladdr() in both the .so and the
         * lifecycle probe (-Wl,--export-dynamic). */
        if (dladdr((void *)(uintptr_t)&be_paths_discover, &info) != 0 &&
            info.dli_fname && info.dli_fname[0]) {
            char real[BE_PATH_CAP];
            if (realpath(info.dli_fname, real) != NULL) {
                copy_str(self, sizeof self, real);
            } else {
                copy_str(self, sizeof self, info.dli_fname);
            }
        }
        if (self[0]) {
            char *slash = strrchr(self, '/');
            if (slash) {
                if (slash == self) {
                    self[1] = '\0';
                } else {
                    *slash = '\0';
                }
            }
            if (copy_str(out->app_dir, sizeof out->app_dir, self) != 0) {
                set_err(err, errcap, "derived APP_DIR is too long");
                return BE_ERR_INTERNAL;
            }
            out->app_dir_from_dladdr = 1;
        } else if (getcwd(out->app_dir, sizeof out->app_dir) != NULL) {
            /* Test-only fallback; documented. */
        } else {
            set_err(err, errcap,
                    "cannot derive APP_DIR: dladdr() and getcwd() both failed; "
                    "set BE_APP_DIR");
            return BE_ERR_NO_SERVER;
        }
    }
    trim_trailing_slashes(out->app_dir);

    env = getenv("BE_SERVER_PATH");
    if (env && *env) {
        if (copy_str(out->server, sizeof out->server, env) != 0) {
            set_err(err, errcap, "BE_SERVER_PATH is too long");
            return BE_ERR_INTERNAL;
        }
    } else if (path_join(out->server, sizeof out->server, out->app_dir,
                         "be-server") != 0) {
        set_err(err, errcap, "server path does not fit in %d bytes",
                (int)sizeof out->server);
        return BE_ERR_INTERNAL;
    }

    env = getenv("BE_LIB_PATH");
    if (env && *env) {
        if (copy_str(out->lib, sizeof out->lib, env) != 0) {
            set_err(err, errcap, "BE_LIB_PATH is too long");
            return BE_ERR_INTERNAL;
        }
    } else if (path_join(out->lib, sizeof out->lib, out->app_dir,
                         "libbrowserengine-x86_64.so") != 0) {
        set_err(err, errcap, "library path does not fit");
        return BE_ERR_INTERNAL;
    }

    env = getenv("BE_X86_LIB_DIR");
    if (env && *env) {
        if (copy_str(out->x86_lib_dir, sizeof out->x86_lib_dir, env) != 0) {
            set_err(err, errcap, "BE_X86_LIB_DIR is too long");
            return BE_ERR_INTERNAL;
        }
    } else if (path_join(out->x86_lib_dir, sizeof out->x86_lib_dir,
                         out->app_dir, "x86_64") != 0) {
        set_err(err, errcap, "x86 library dir does not fit");
        return BE_ERR_INTERNAL;
    }

    if (need_server) {
        if (access(out->server, X_OK) != 0) {
            set_err(err, errcap,
                    "be-server not found or not executable: %s (%s); "
                    "set BE_SERVER_PATH or BE_APP_DIR",
                    out->server, strerror(errno));
            return BE_ERR_NO_SERVER;
        }
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* socket path construction                                            */
/* ------------------------------------------------------------------ */

static uint32_t be_random_u32(void) {
    uint32_t v = 0;
    ssize_t n = getrandom(&v, sizeof v, 0);
    if (n == (ssize_t)sizeof v) return v;
    {
        int fd = open("/dev/urandom", O_RDONLY | O_CLOEXEC);
        if (fd >= 0) {
            n = read(fd, &v, sizeof v);
            close(fd);
            if (n == (ssize_t)sizeof v) return v;
        }
    }
    {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        v = (uint32_t)(ts.tv_nsec ^ (ts.tv_sec << 12) ^
                       (uint32_t)(uintptr_t)&v ^ (uint32_t)getpid());
    }
    return v ? v : 0x9e3779b9u;
}

static int dir_is_private(const struct stat *st) {
    return S_ISDIR(st->st_mode) && st->st_uid == geteuid() &&
           (st->st_mode & 0077) == 0;
}

/* Make <base>/be-<uid>-<pid> with mode 0700 and verify it is ours. */
static int make_private_subdir(const char *base, char *out, size_t outcap,
                               char *err, size_t errcap) {
    struct stat st;
    char sub[BE_PATH_CAP];
    int n = snprintf(sub, sizeof sub, "%s/be-%u-%ld", base,
                     (unsigned)geteuid(), (long)getpid());
    if (n < 0 || (size_t)n >= sizeof sub) {
        set_err(err, errcap, "socket dir name is too long");
        return BE_ERR_INTERNAL;
    }
    if (mkdir(sub, 0700) != 0 && errno != EEXIST) {
        set_err(err, errcap, "mkdir %s: %s", sub, strerror(errno));
        return BE_ERR_IO;
    }
    if (lstat(sub, &st) != 0) {
        set_err(err, errcap, "lstat %s: %s", sub, strerror(errno));
        return BE_ERR_IO;
    }
    if (!S_ISDIR(st.st_mode)) {
        set_err(err, errcap, "%s exists and is not a directory", sub);
        return BE_ERR_PEER_CRED;
    }
    if (st.st_uid != geteuid()) {
        set_err(err, errcap, "%s is owned by uid %u, not %u", sub,
                (unsigned)st.st_uid, (unsigned)geteuid());
        return BE_ERR_PEER_CRED;
    }
    if ((st.st_mode & 0077) != 0) {
        if (chmod(sub, 0700) != 0) {
            set_err(err, errcap, "chmod %s 0700: %s", sub, strerror(errno));
            return BE_ERR_IO;
        }
    }
    return copy_str(out, outcap, sub);
}

/* A directory we may put a 0600 socket in directly.  Sticky world-writable
 * directories (e.g. /tmp) are refused for the *direct* path; the caller
 * then creates a private subdirectory instead. */
static int base_usable(const char *base, char *dir, size_t dircap,
                       char *err, size_t errcap) {
    struct stat st;
    if (lstat(base, &st) != 0) {
        if (errno != ENOENT) {
            set_err(err, errcap, "lstat %s: %s", base, strerror(errno));
            return BE_ERR_IO;
        }
        if (mkdir(base, 0700) != 0 && errno != EEXIST) {
            set_err(err, errcap, "mkdir %s: %s", base, strerror(errno));
            return BE_ERR_IO;
        }
        if (lstat(base, &st) != 0) {
            set_err(err, errcap, "lstat %s: %s", base, strerror(errno));
            return BE_ERR_IO;
        }
    }
    if (S_ISLNK(st.st_mode)) {
        set_err(err, errcap, "%s is a symlink; refusing to use it", base);
        return BE_ERR_PEER_CRED;
    }
    if (!S_ISDIR(st.st_mode)) {
        set_err(err, errcap, "%s is not a directory", base);
        return BE_ERR_IO;
    }
    if (st.st_uid != geteuid()) {
        set_err(err, errcap, "%s is owned by uid %u, not %u", base,
                (unsigned)st.st_uid, (unsigned)geteuid());
        return BE_ERR_PEER_CRED;
    }
    if (dir_is_private(&st)) return copy_str(dir, dircap, base);

    if ((st.st_mode & 0002) != 0 && (st.st_mode & 01000) == 0) {
        set_err(err, errcap,
                "%s is world-writable and not sticky; refusing", base);
        return BE_ERR_PEER_CRED;
    }
    return make_private_subdir(base, dir, dircap, err, errcap);
}

int be_socket_path_make(const be_paths *p, char *out, size_t outcap,
                        char *err, size_t errcap) {
    char bases[4][BE_PATH_CAP];
    int nb = 0, attempt;
    const char *env;
    const char *tmp;
    size_t namelen;

    if (!out || outcap < BE_SUN_PATH_MAX) {
        set_err(err, errcap, "socket path buffer too small");
        return BE_ERR_INTERNAL;
    }
    out[0] = '\0';

    env = getenv("BE_SOCKET_DIR");
    if (env && *env && copy_str(bases[nb], BE_PATH_CAP, env) == 0) nb++;
    env = getenv("XDG_RUNTIME_DIR");
    if (env && *env && copy_str(bases[nb], BE_PATH_CAP, env) == 0) nb++;
    tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    if (nb < 4) {
        int n = snprintf(bases[nb], BE_PATH_CAP, "%s/be-%u", tmp,
                         (unsigned)geteuid());
        if (n > 0 && (size_t)n < BE_PATH_CAP) nb++;
    }
    if (nb < 4) {
        int n = snprintf(bases[nb], BE_PATH_CAP, "/tmp/be-%u-%ld",
                         (unsigned)geteuid(), (long)getpid());
        if (n > 0 && (size_t)n < BE_PATH_CAP) nb++;
    }
    if (nb == 0) {
        set_err(err, errcap, "no usable socket directory");
        return BE_ERR_NO_SERVER;
    }

    for (attempt = 0; attempt < 8; attempt++) {
        char name[BE_SOCKET_NAME_CAP];
        int b;
        int n = snprintf(name, sizeof name, "be-%ld-%08x.sock", (long)getpid(),
                         (unsigned)be_random_u32());
        if (n < 0 || (size_t)n >= sizeof name) continue;
        namelen = (size_t)n;

        for (b = 0; b < nb; b++) {
            char dir[BE_PATH_CAP];
            char candidate[BE_SUN_PATH_MAX];
            struct stat st;
            int rc = base_usable(bases[b], dir, sizeof dir, err, errcap);
            if (rc != 0) {
                be_spawn_log("socket base %s unusable: %s", bases[b],
                             err ? err : "");
                continue;
            }
            if (strlen(dir) + 1 + namelen + 1 > BE_SUN_PATH_MAX) {
                be_spawn_log("socket base %s too long (%zu + name %zu > %d)",
                             dir, strlen(dir), namelen, BE_SUN_PATH_MAX - 1);
                continue;
            }
            n = snprintf(candidate, sizeof candidate, "%s/%s", dir, name);
            if (n < 0 || (size_t)n >= sizeof candidate) continue;
            if (lstat(candidate, &st) == 0) continue; /* name collision */
            if (errno != ENOENT) continue;
            if (b > 0) {
                be_spawn_log("socket dir fallback after candidate 0: %s", dir);
            }
            return copy_str(out, outcap, candidate);
        }
    }
    set_err(err, errcap, "no secure socket directory with a path shorter "
                         "than %d bytes (tried %d candidate dirs)",
            BE_SUN_PATH_MAX, nb);
    return BE_ERR_NO_SERVER;
}

int be_socket_prepare_path(const char *path, char *err, size_t errcap) {
    char dir[BE_PATH_CAP];
    char *slash;
    struct stat st;

    if (!path || !*path) {
        set_err(err, errcap, "empty socket path");
        return BE_ERR_INTERNAL;
    }
    if (strlen(path) + 1 > BE_SUN_PATH_MAX) {
        set_err(err, errcap, "socket path is %zu bytes, limit is %d",
                strlen(path), BE_SUN_PATH_MAX - 1);
        return BE_ERR_INTERNAL;
    }
    if (copy_str(dir, sizeof dir, path) != 0) {
        set_err(err, errcap, "socket path too long");
        return BE_ERR_INTERNAL;
    }
    slash = strrchr(dir, '/');
    if (!slash) {
        set_err(err, errcap, "socket path %s is not absolute", path);
        return BE_ERR_INTERNAL;
    }
    if (slash == dir) {
        dir[1] = '\0';
    } else {
        *slash = '\0';
    }
    if (mkdir(dir, 0700) != 0 && errno != EEXIST) {
        set_err(err, errcap, "mkdir %s: %s", dir, strerror(errno));
        return BE_ERR_IO;
    }
    if (lstat(dir, &st) != 0) {
        set_err(err, errcap, "lstat %s: %s", dir, strerror(errno));
        return BE_ERR_IO;
    }
    if (S_ISLNK(st.st_mode) || !S_ISDIR(st.st_mode)) {
        set_err(err, errcap, "%s is not a real directory", dir);
        return BE_ERR_PEER_CRED;
    }
    if (st.st_uid != geteuid()) {
        set_err(err, errcap, "%s is owned by uid %u, not %u", dir,
                (unsigned)st.st_uid, (unsigned)geteuid());
        return BE_ERR_PEER_CRED;
    }
    if ((st.st_mode & 0002) != 0 && (st.st_mode & 01000) == 0) {
        set_err(err, errcap, "%s is world-writable and not sticky", dir);
        return BE_ERR_PEER_CRED;
    }
    return 0;
}

int be_socket_listening(const char *path) {
    FILE *f;
    char line[1024];
    int found = 0, listening = 0;

    if (!path || !*path) return 0;
    f = fopen("/proc/net/unix", "re");
    if (!f) return -1;
    if (!fgets(line, sizeof line, f)) { /* header */
        fclose(f);
        return -1;
    }
    while (fgets(line, sizeof line, f)) {
        unsigned long inode;
        unsigned num, ref, proto, flags, type, st;
        char p[BE_PATH_CAP];
        int n = sscanf(line, "%x: %x %x %x %x %x %lu %4095[^\n]", &num, &ref,
                       &proto, &flags, &type, &st, &inode, p);
        if (n < 8) continue;
        {
            char *q = p;
            while (*q == ' ' || *q == '\t') q++;
            if (strcmp(q, path) != 0) continue;
            found = 1;
            /* SO_ACCEPTCON is printed as 00010000 by the kernel. */
            listening = (flags & 0x00010000u) != 0;
            break;
        }
    }
    fclose(f);
    if (!found) return 0;
    return listening ? 1 : 0;
}

int be_socket_harden(const char *path, char *err, size_t errcap) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        set_err(err, errcap, "lstat %s: %s", path, strerror(errno));
        return BE_ERR_IO;
    }
    if (S_ISLNK(st.st_mode)) {
        set_err(err, errcap, "%s is a symlink; refusing", path);
        return BE_ERR_PEER_CRED;
    }
    if (!S_ISSOCK(st.st_mode)) {
        set_err(err, errcap, "%s is not a socket", path);
        return BE_ERR_IO;
    }
    if ((st.st_mode & 0777) != BE_SOCKET_MODE) {
        if (chmod(path, BE_SOCKET_MODE) != 0) {
            set_err(err, errcap, "chmod %s 0600: %s", path, strerror(errno));
            return BE_ERR_IO;
        }
        be_spawn_log("hardened socket %s from %03o to 0600", path,
                     (unsigned)(st.st_mode & 0777));
        if (lstat(path, &st) != 0 || (st.st_mode & 0777) != BE_SOCKET_MODE) {
            set_err(err, errcap, "%s is still not 0600", path);
            return BE_ERR_PEER_CRED;
        }
    }
    if (st.st_uid != geteuid()) {
        set_err(err, errcap, "%s is owned by uid %u, not %u", path,
                (unsigned)st.st_uid, (unsigned)geteuid());
        return BE_ERR_PEER_CRED;
    }
    return 0;
}

int be_socket_check_owner(const char *path, char *err, size_t errcap) {
    struct stat st;
    if (lstat(path, &st) != 0) {
        set_err(err, errcap, "lstat %s: %s", path, strerror(errno));
        return BE_ERR_IO;
    }
    if (S_ISLNK(st.st_mode)) {
        set_err(err, errcap, "%s is a symlink; refusing", path);
        return BE_ERR_PEER_CRED;
    }
    if (!S_ISSOCK(st.st_mode)) {
        set_err(err, errcap, "%s is not a socket", path);
        return BE_ERR_PEER_CRED;
    }
    if (st.st_uid != geteuid()) {
        set_err(err, errcap, "%s is owned by uid %u, not %u", path,
                (unsigned)st.st_uid, (unsigned)geteuid());
        return BE_ERR_PEER_CRED;
    }
    if ((st.st_mode & 0022) != 0) {
        set_err(err, errcap, "%s is group/world writable (%03o); refusing",
                path, (unsigned)(st.st_mode & 0777));
        return BE_ERR_PEER_CRED;
    }
    return 0;
}

/* Non-blocking connect with a bounded wait.  Returns 0 and *out_fd on
 * success; on failure returns -1 and stores errno in *out_errno. */
static int try_connect_once(const char *path, uint32_t wait_ms, int *out_fd,
                            int *out_errno) {
    int fd, fl, rc, soerr = 0;
    socklen_t sl;
    size_t plen;
    struct sockaddr_un addr;
    struct pollfd pfd;

    *out_fd = -1;
    *out_errno = 0;
    if (strlen(path) + 1 > BE_SUN_PATH_MAX) {
        *out_errno = ENAMETOOLONG;
        return -1;
    }
    fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        *out_errno = errno;
        return -1;
    }
    memset(&addr, 0, sizeof addr);
    addr.sun_family = AF_UNIX;
    plen = strlen(path);
    memcpy(addr.sun_path, path, plen + 1);

    fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        *out_errno = errno;
        close(fd);
        return -1;
    }
    if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0) {
        if (errno != EINPROGRESS && errno != EAGAIN && errno != EINTR) {
            *out_errno = errno;
            close(fd);
            return -1;
        }
        pfd.fd = fd;
        pfd.events = POLLOUT;
        pfd.revents = 0;
        rc = poll(&pfd, 1, (int)wait_ms);
        if (rc <= 0) {
            *out_errno = (rc == 0) ? ETIMEDOUT : errno;
            close(fd);
            return -1;
        }
        sl = sizeof soerr;
        if (getsockopt(fd, SOL_SOCKET, SO_ERROR, &soerr, &sl) != 0) {
            *out_errno = errno;
            close(fd);
            return -1;
        }
        if (soerr != 0) {
            *out_errno = soerr;
            close(fd);
            return -1;
        }
    }
    if (fcntl(fd, F_SETFL, fl) < 0) { /* restore blocking mode */
        *out_errno = errno;
        close(fd);
        return -1;
    }
    *out_fd = fd;
    return 0;
}

int be_socket_probe(const char *path, int *state, char *err, size_t errcap) {
    struct stat st;
    int fd = -1, errn = 0;

    if (!path || !state) {
        set_err(err, errcap, "be_socket_probe: bad arguments");
        return BE_ERR_INTERNAL;
    }
    if (lstat(path, &st) != 0) {
        if (errno == ENOENT) {
            *state = BE_SOCK_ABSENT;
            return 0;
        }
        set_err(err, errcap, "lstat %s: %s", path, strerror(errno));
        return BE_ERR_IO;
    }
    if (S_ISLNK(st.st_mode)) {
        *state = BE_SOCK_HOSTILE;
        return 0;
    }
    if (!S_ISSOCK(st.st_mode)) {
        *state = BE_SOCK_NOT_SOCK;
        return 0;
    }
    /* Never disturb a live listener: no connect when the kernel already
     * says SO_ACCEPTCON.  This keeps a single-connection server alive. */
    if (be_socket_listening(path) == 1) {
        *state = BE_SOCK_LIVE;
        return 0;
    }
    if (try_connect_once(path, 50, &fd, &errn) == 0) {
        close(fd);
        *state = BE_SOCK_LIVE;
        return 0;
    }
    *state = BE_SOCK_STALE;
    return 0;
}

/* ------------------------------------------------------------------ */
/* stale socket sweep                                                  */
/* ------------------------------------------------------------------ */
/*
 * Abnormal exits (kill -9, crash, OOM) can leave be-*.sock inodes behind.
 * Once per process we remove only sockets that are provably dead:
 *   - regular unix socket (never a symlink), owned by us
 *   - older than BE_SOCKET_SWEEP_MIN_AGE seconds (default 60) so a listener
 *     that is between bind() and listen() is never raced
 *   - be_socket_probe() says BE_SOCK_STALE (no SO_ACCEPTCON, connect refused)
 * Live listeners and other users' files are never touched.
 */
static int sweep_min_age(void) {
    const char *e = getenv("BE_SOCKET_SWEEP_MIN_AGE");
    if (e && *e) {
        char *end = NULL;
        long v = strtol(e, &end, 10);
        if (end && *end == '\0' && v >= 0 && v <= 86400) return (int)v;
    }
    return 60;
}

/* Only touch sockets this proxy generates: be-<pid>-<8 hex>.sock.
 * Explicit user paths and other tools' sockets are left alone. */
static int is_generated_socket_name(const char *n) {
    const char *p;
    int i;

    if (strncmp(n, "be-", 3) != 0) return 0;
    p = n + 3;
    while (*p >= '0' && *p <= '9') p++;
    if (p == n + 3 || *p != '-') return 0;
    p++;
    for (i = 0; i < 8; i++) {
        char c = p[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return strcmp(p + 8, ".sock") == 0;
}

static int sweep_one_entry(const char *path, int min_age) {
    struct stat st;
    int state = BE_SOCK_ABSENT;

    if (lstat(path, &st) != 0) return 0;
    if (!S_ISSOCK(st.st_mode)) return 0;
    if (st.st_uid != geteuid()) return 0;
    if (min_age > 0 && time(NULL) - st.st_mtime < min_age) return 0;
    if (be_socket_probe(path, &state, NULL, 0) != 0) return 0;
    if (state != BE_SOCK_STALE) return 0;
    if (unlink(path) == 0) {
        be_spawn_log("swept stale socket %s", path);
        return 1;
    }
    return 0;
}

static int sweep_one_dir(const char *dir, int min_age) {
    DIR *d;
    struct dirent *de;
    char prefix[64];
    int removed = 0;

    d = opendir(dir);
    if (!d) return 0;
    snprintf(prefix, sizeof prefix, "be-%u-", (unsigned)geteuid());
    while ((de = readdir(d)) != NULL) {
        char path[BE_PATH_CAP];
        struct stat st;
        int n;

        if (de->d_name[0] == '.') continue;
        n = snprintf(path, sizeof path, "%s/%s", dir, de->d_name);
        if (n < 0 || (size_t)n >= sizeof path) continue;

        if (is_generated_socket_name(de->d_name)) {
            removed += sweep_one_entry(path, min_age);
            continue;
        }
        /* Private per-process socket subdir (TMPDIR fallback): sweep inside,
         * then remove it only when it became empty and is ours. */
        if (strncmp(de->d_name, prefix, strlen(prefix)) != 0) continue;
        if (lstat(path, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (st.st_uid != geteuid()) continue;
        {
            DIR *sub = opendir(path);
            struct dirent *sde;
            if (sub) {
                while ((sde = readdir(sub)) != NULL) {
                    char sp[BE_PATH_CAP];
                    int sn;
                    if (sde->d_name[0] == '.') continue;
                    sn = snprintf(sp, sizeof sp, "%s/%s", path, sde->d_name);
                    if (sn > 0 && (size_t)sn < sizeof sp)
                        removed += sweep_one_entry(sp, min_age);
                }
                closedir(sub);
            }
            if (rmdir(path) == 0) continue;   /* empty (or already gone) */
        }
    }
    closedir(d);
    return removed;
}

int be_socket_sweep_stale(void) {
    int min_age = sweep_min_age();
    int removed = 0;
    const char *env;
    const char *tmp;
    char base[BE_PATH_CAP];

    env = getenv("BE_SOCKET_DIR");
    if (env && *env) removed += sweep_one_dir(env, min_age);
    env = getenv("XDG_RUNTIME_DIR");
    if (env && *env) removed += sweep_one_dir(env, min_age);
    tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    if (snprintf(base, sizeof base, "%s/be-%u", tmp, (unsigned)geteuid()) > 0)
        removed += sweep_one_dir(base, min_age);
    return removed;
}

/* ------------------------------------------------------------------ */
/* peer credentials                                                    */
/* ------------------------------------------------------------------ */

int be_peer_cred(int fd, pid_t *out_pid, uid_t *out_uid, char *err,
                 size_t errcap) {
    struct ucred cr;
    socklen_t len = sizeof cr;
    memset(&cr, 0, sizeof cr);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) != 0) {
        set_err(err, errcap, "SO_PEERCRED: %s", strerror(errno));
        return BE_ERR_PEER_CRED;
    }
    if (out_pid) *out_pid = cr.pid;
    if (out_uid) *out_uid = cr.uid;
    return 0;
}

int be_peer_verify(int fd, pid_t expect_pid, uid_t expect_uid, char *err,
                   size_t errcap) {
    struct ucred cr;
    socklen_t len = sizeof cr;
    const char *override;

    if (fd < 0) {
        set_err(err, errcap, "no connection to verify");
        return BE_ERR_PEER_CRED;
    }
    memset(&cr, 0, sizeof cr);
    if (getsockopt(fd, SOL_SOCKET, SO_PEERCRED, &cr, &len) != 0) {
        set_err(err, errcap, "SO_PEERCRED failed: %s", strerror(errno));
        return BE_ERR_PEER_CRED;
    }
    if (expect_uid == (uid_t)-1) expect_uid = geteuid();
    if (cr.uid != expect_uid) {
        set_err(err, errcap, "peer uid %u != expected %u",
                (unsigned)cr.uid, (unsigned)expect_uid);
        return BE_ERR_PEER_CRED;
    }
    if (expect_pid > 0 && cr.pid != expect_pid) {
        override = getenv("BE_ALLOW_PEER_PID_MISMATCH");
        if (!(override && *override && strcmp(override, "0") != 0)) {
            set_err(err, errcap,
                    "peer pid %ld != expected %ld (set "
                    "BE_ALLOW_PEER_PID_MISMATCH=1 to debug)",
                    (long)cr.pid, (long)expect_pid);
            return BE_ERR_PEER_CRED;
        }
        be_spawn_log("peer pid %ld != expected %ld (override enabled)",
                     (long)cr.pid, (long)expect_pid);
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* process helpers                                                     */
/* ------------------------------------------------------------------ */

int be_proc_alive(pid_t pid) {
    int st;
    pid_t r;
    if (pid <= 0) return 0;
    r = waitpid(pid, &st, WNOHANG);
    if (r == pid) return 0; /* we are the parent and just reaped it */
    if (r == 0) return 1;
    if (errno == EINTR) return 1;
    /* ECHILD: not our child (or libuv already reaped it). */
    if (kill(pid, 0) == 0) return 1;
    return (errno == EPERM) ? 1 : 0;
}

int be_proc_terminate(pid_t pid, uint32_t grace_ms) {
    int64_t deadline;
    int st;

    if (pid <= 0) return 0;
    if (!be_proc_alive(pid)) return 0;

    if (kill(pid, SIGTERM) != 0 && errno == ESRCH) return 0;
    deadline = be_now_ms() + (int64_t)grace_ms;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return 0;
        if (r < 0 && errno == ECHILD) {
            if (kill(pid, 0) != 0 && errno == ESRCH) return 0;
        }
        if (be_now_ms() >= deadline) break;
        be_sleep_ms(10);
    }
    kill(pid, SIGKILL);
    deadline = be_now_ms() + 2000;
    for (;;) {
        pid_t r = waitpid(pid, &st, WNOHANG);
        if (r == pid) return 0;
        if (r < 0 && errno == ECHILD) {
            if (kill(pid, 0) != 0 && errno == ESRCH) return 0;
        }
        if (be_now_ms() >= deadline) return BE_ERR_TIMEOUT;
        be_sleep_ms(10);
    }
}

/* ------------------------------------------------------------------ */
/* environment assembly                                                */
/* ------------------------------------------------------------------ */

typedef struct strlist {
    char **v;
    size_t n;
    size_t cap;
} strlist;

static void sl_free(strlist *l) {
    size_t i;
    if (!l) return;
    for (i = 0; i < l->n; i++) free(l->v[i]);
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

static int sl_push(strlist *l, char *s) {
    if (l->n + 2 > l->cap) {
        size_t ncap = l->cap ? l->cap * 2 : 32;
        char **nv = (char **)realloc(l->v, ncap * sizeof(char *));
        if (!nv) {
            free(s);
            return -1;
        }
        l->v = nv;
        l->cap = ncap;
    }
    l->v[l->n++] = s;
    l->v[l->n] = NULL;
    return 0;
}

static int sl_add(strlist *l, const char *s) {
    char *dup = strdup(s);
    if (!dup) return -1;
    return sl_push(l, dup);
}

static int sl_addf(strlist *l, const char *fmt, ...) {
    va_list ap, ap2;
    int n;
    char *s;

    va_start(ap, fmt);
    va_copy(ap2, ap);
    n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return -1;
    }
    s = (char *)malloc((size_t)n + 1);
    if (!s) {
        va_end(ap2);
        return -1;
    }
    vsnprintf(s, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return sl_push(l, s);
}

/* Variables we explicitly compute and therefore strip from the inherited
 * environment first (otherwise getenv() in the child could see a stale
 * value, because getenv returns the first match). */
static int env_is_override(const char *name) {
    static const char *names[] = {
        "BE_SOCKET_PATH", "BE_LIB_PATH", "BE_APP_DIR", "BE_X86_LIB_DIR",
        "BE_CLIENT_CMDLINE", "BE_READY_FD", "LD_LIBRARY_PATH",
        "BE_SERVER_PATH", NULL
    };
    int i;
    for (i = 0; names[i]; i++)
        if (strcmp(name, names[i]) == 0) return 1;
    return 0;
}

/* Allow-list: GUI/session basics plus debugging switches.  Everything else
 * (notably LD_PRELOAD, which would be a loong64 object) is dropped. */
static int env_is_passthrough(const char *name) {
    static const char *exact[] = {
        "DISPLAY", "XAUTHORITY", "HOME", "LANG", "LANGUAGE", "PATH",
        "TMPDIR", "USER", "LOGNAME", "DBUS_SESSION_BUS_ADDRESS", "TERM",
        "SHELL", "WAYLAND_DISPLAY", "LD_LIBRARY_PATH", "BE_TRACE",
        "BE_TRACE_FILE", "BE_LOG", "BE_LOG_FILE", "BE_DEBUG",
        "BE_ALLOW_PEER_PID_MISMATCH", "BE_SERVER_FLAGS", NULL
    };
    static const char *prefix[] = { "XDG_", "LC_", NULL };
    int i;
    for (i = 0; exact[i]; i++)
        if (strcmp(name, exact[i]) == 0) return 1;
    for (i = 0; prefix[i]; i++)
        if (strncmp(name, prefix[i], strlen(prefix[i])) == 0) return 1;
    return 0;
}

/* BE_SERVER_PASS_ENV=A,B: explicit extra inheritance for tests/debug. */
static int env_extra_allowed(const char *name) {
    const char *extra = getenv("BE_SERVER_PASS_ENV");
    const char *p;
    size_t nlen = strlen(name);
    if (!extra || !*extra) return 0;
    p = extra;
    while (*p) {
        const char *comma = strchr(p, ',');
        size_t len = comma ? (size_t)(comma - p) : strlen(p);
        if (len == nlen && strncmp(p, name, len) == 0) return 1;
        if (!comma) break;
        p = comma + 1;
    }
    return 0;
}

static int build_env(strlist *env, const be_paths *p, const char *socket_path,
                     const char *cmdline, int ready_fd, char *err,
                     size_t errcap) {
    char **e;
    char ldpath[3 * BE_PATH_CAP];
    const char *old_ld = getenv("LD_LIBRARY_PATH");

    for (e = environ; e && *e; e++) {
        const char *eq = strchr(*e, '=');
        char name[128];
        size_t nlen;
        if (!eq) continue;
        nlen = (size_t)(eq - *e);
        if (nlen == 0 || nlen >= sizeof name) continue;
        memcpy(name, *e, nlen);
        name[nlen] = '\0';
        if (env_is_override(name)) continue;
        if (env_is_passthrough(name) || env_extra_allowed(name)) {
            if (sl_add(env, *e) != 0) goto oom;
        }
    }

    if (old_ld && *old_ld) {
        snprintf(ldpath, sizeof ldpath, "%s:%s:%s", p->x86_lib_dir,
                 p->app_dir, old_ld);
    } else {
        snprintf(ldpath, sizeof ldpath, "%s:%s", p->x86_lib_dir, p->app_dir);
    }
    if (sl_addf(env, "LD_LIBRARY_PATH=%s", ldpath) != 0) goto oom;
    if (sl_addf(env, "BE_SOCKET_PATH=%s", socket_path) != 0) goto oom;
    if (sl_addf(env, "BE_LIB_PATH=%s", p->lib) != 0) goto oom;
    if (sl_addf(env, "BE_APP_DIR=%s", p->app_dir) != 0) goto oom;
    if (sl_addf(env, "BE_X86_LIB_DIR=%s", p->x86_lib_dir) != 0) goto oom;
    if (sl_addf(env, "BE_CLIENT_CMDLINE=%s", cmdline ? cmdline : "") != 0)
        goto oom;
    if (ready_fd >= 0 && sl_addf(env, "BE_READY_FD=%d", ready_fd) != 0)
        goto oom;
    return 0;

oom:
    set_err(err, errcap, "out of memory building the server environment");
    return BE_ERR_INTERNAL;
}

/* Read /proc/self/cmdline and turn NULs into '|' -> "exe|arg1|arg2". */
static char *read_client_cmdline(void) {
    char *buf = (char *)malloc(BE_CLIENT_CMDLINE_CAP);
    int fd;
    ssize_t n;

    if (!buf) return NULL;
    buf[0] = '\0';
    fd = open("/proc/self/cmdline", O_RDONLY | O_CLOEXEC);
    if (fd < 0) return buf;
    n = read(fd, buf, BE_CLIENT_CMDLINE_CAP - 1);
    close(fd);
    if (n <= 0) {
        buf[0] = '\0';
        return buf;
    }
    buf[n] = '\0';
    {
        ssize_t i;
        for (i = 0; i < n; i++)
            if (buf[i] == '\0') buf[i] = '|';
    }
    while (n > 0 && buf[n - 1] == '|') buf[--n] = '\0';
    return buf;
}

/* Returns 0 when disabled, 1 when a path was produced. */
static int resolve_log_path(char *out, size_t cap) {
    static unsigned counter;
    const char *file = getenv("BE_LOG_FILE");
    const char *log = getenv("BE_LOG");
    const char *tmp;

    if (file && *file) {
        return copy_str(out, cap, file) == 0 ? 1 : 0;
    }
    if (!log || !*log || strcmp(log, "0") == 0 ||
        strcmp(log, "no") == 0 || strcmp(log, "false") == 0) {
        return 0;
    }
    if (strchr(log, '/')) { /* BE_LOG=/path/to/file */
        return copy_str(out, cap, log) == 0 ? 1 : 0;
    }
    tmp = getenv("TMPDIR");
    if (!tmp || !*tmp) tmp = "/tmp";
    {
        unsigned seq = __sync_fetch_and_add(&counter, 1);
        int n = snprintf(out, cap, "%s/be-server-%ld-%u.log", tmp,
                         (long)getpid(), seq);
        return (n > 0 && (size_t)n < cap) ? 1 : 0;
    }
}

/* ------------------------------------------------------------------ */
/* fork/exec                                                           */
/* ------------------------------------------------------------------ */

pid_t be_spawn_server(const be_paths *p, const char *socket_path,
                      int *out_ready_fd, char *err, size_t errcap) {
    strlist env = { 0 };
    char *argv[3];
    char *cmdline = NULL;
    char logpath[BE_PATH_CAP];
    int errpipe[2] = { -1, -1 };
    int readypipe[2] = { -1, -1 };
    int devnull = -1, logfd = -1;
    pid_t pid;
    pid_t parent_pid;
    int rc;

    if (out_ready_fd) *out_ready_fd = -1;
    if (!p || !socket_path || !*socket_path) {
        set_err(err, errcap, "be_spawn_server: bad arguments");
        return -1;
    }
    if (strlen(socket_path) + 1 > BE_SUN_PATH_MAX) {
        set_err(err, errcap, "socket path is %zu bytes (limit %d)",
                strlen(socket_path), BE_SUN_PATH_MAX - 1);
        return -1;
    }
    if (access(p->server, X_OK) != 0) {
        set_err(err, errcap, "be-server not executable: %s (%s)",
                p->server, strerror(errno));
        return -1;
    }

    cmdline = read_client_cmdline();
    if (!cmdline) {
        set_err(err, errcap, "out of memory");
        return -1;
    }
    if (!cmdline[0]) {
        /* Last resort: at least identify the executable. */
        copy_str(cmdline, BE_CLIENT_CMDLINE_CAP, "unknown");
    }

    devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull < 0) {
        set_err(err, errcap, "/dev/null: %s", strerror(errno));
        goto fail;
    }
    if (resolve_log_path(logpath, sizeof logpath)) {
        logfd = open(logpath, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC,
                     0600);
        if (logfd < 0) {
            set_err(err, errcap, "cannot open log %s: %s", logpath,
                    strerror(errno));
            goto fail;
        }
    }
    if (pipe2(errpipe, O_CLOEXEC) != 0) {
        set_err(err, errcap, "pipe2: %s", strerror(errno));
        goto fail;
    }
    if (pipe2(readypipe, O_CLOEXEC) != 0) {
        set_err(err, errcap, "pipe2: %s", strerror(errno));
        goto fail;
    }

    argv[0] = (char *)p->server;
    argv[1] = (char *)socket_path;
    argv[2] = NULL;

    rc = build_env(&env, p, socket_path, cmdline, 4, err, errcap);
    if (rc != 0) goto fail;

    parent_pid = getpid();
    pid = fork();
    if (pid < 0) {
        set_err(err, errcap, "fork: %s", strerror(errno));
        goto fail;
    }

    if (pid == 0) {
        /* ---- child: async-signal-safe calls only until execve ---- */
        int e;

        (void)prctl(PR_SET_PDEATHSIG, SIGTERM, 0, 0, 0);
        /* If the parent died between fork() and prctl(), the signal is
         * owed to us but never delivered: check and bail out. */
        if (getppid() != parent_pid) _exit(126);
        /* Reset inherited dispositions: an Electron process that ignores
         * SIGTERM would otherwise make PR_SET_PDEATHSIG a no-op. */
        {
            int sig;
            for (sig = 1; sig < 64; sig++) {
                if (sig == SIGKILL || sig == SIGSTOP) continue;
                (void)signal(sig, SIG_DFL);
            }
        }
        (void)setsid();
        (void)umask(0077);

        if (devnull >= 0) {
            (void)dup2(devnull, 0);
            (void)dup2(devnull, 1);
            (void)dup2(devnull, 2);
        }
        if (logfd >= 0) {
            (void)dup2(logfd, 1);
            (void)dup2(logfd, 2);
        }
        /* fd 3: exec error pipe (CLOEXEC, closed by a successful exec) */
        (void)dup2(errpipe[1], 3);
        (void)fcntl(3, F_SETFD, FD_CLOEXEC);
        /* fd 4: readiness pipe, intentionally inherited (BE_READY_FD=4) */
        (void)dup2(readypipe[1], 4);
        (void)fcntl(4, F_SETFD, 0);

        /* Close everything else. */
        if (syscall(SYS_close_range, 5u, ~0u, 0u) != 0) {
            long i;
            for (i = 5; i < 1024; i++) (void)close((int)i);
        }

        execve(p->server, argv, env.v);
        e = errno;
        (void)!write(3, &e, sizeof e);
        _exit(127);
    }

    /* ---- parent ---- */
    {
        int st = 0;
        ssize_t n;
        int child_errno = 0;

        close(errpipe[1]);
        errpipe[1] = -1;
        close(readypipe[1]);
        readypipe[1] = -1;
        if (devnull >= 0) { close(devnull); devnull = -1; }
        if (logfd >= 0) { close(logfd); logfd = -1; }

        do {
            n = read(errpipe[0], &child_errno, sizeof child_errno);
        } while (n < 0 && errno == EINTR);
        close(errpipe[0]);
        errpipe[0] = -1;

        if (n > 0) {
            while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
            }
            set_err(err, errcap, "exec %s failed: %s", p->server,
                    strerror(child_errno));
            close(readypipe[0]);
            readypipe[0] = -1;
            goto fail;
        }
        /* Success: turn the readiness write end into non-CLOEXEC already
         * done in the child; the read end stays with us. */
        if (out_ready_fd) {
            *out_ready_fd = readypipe[0];
        } else {
            close(readypipe[0]);
        }
        readypipe[0] = -1;
        sl_free(&env);
        free(cmdline);
        return pid;
    }

fail:
    if (errpipe[0] >= 0) close(errpipe[0]);
    if (errpipe[1] >= 0) close(errpipe[1]);
    if (readypipe[0] >= 0) close(readypipe[0]);
    if (readypipe[1] >= 0) close(readypipe[1]);
    if (devnull >= 0) close(devnull);
    if (logfd >= 0) close(logfd);
    sl_free(&env);
    free(cmdline);
    return -1;
}

/* ------------------------------------------------------------------ */
/* readiness / connect                                                 */
/* ------------------------------------------------------------------ */

int be_socket_wait_ready(const char *path, pid_t pid, int ready_fd,
                         uint32_t timeout_ms, char *err, size_t errcap) {
    int64_t deadline;
    int backoff = 2;
    int64_t start = be_now_ms();

    if (timeout_ms < BE_SPAWN_TIMEOUT_MIN_MS) timeout_ms = BE_SPAWN_TIMEOUT_MIN_MS;
    if (timeout_ms > BE_SPAWN_TIMEOUT_MAX_MS) timeout_ms = BE_SPAWN_TIMEOUT_MAX_MS;
    deadline = start + (int64_t)timeout_ms;

    for (;;) {
        struct stat st;

        if (ready_fd >= 0) {
            struct pollfd pfd;
            pfd.fd = ready_fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            if (poll(&pfd, 1, 0) > 0) {
                char b;
                ssize_t n = read(ready_fd, &b, 1);
                if (n == 1) return 0;
                if (n == 0) {
                    /* Server closed the pipe without a byte: T02 may not
                     * implement BE_READY_FD.  Fall through to /proc
                     * polling; the fd is unusable from now on. */
                    ready_fd = -1;
                }
            }
        }

        if (lstat(path, &st) == 0) {
            if (S_ISLNK(st.st_mode)) {
                set_err(err, errcap, "%s is a symlink; refusing", path);
                return BE_ERR_PEER_CRED;
            }
            if (S_ISSOCK(st.st_mode)) {
                int l = be_socket_listening(path);
                if (l == 1) return 0;
                if (l < 0 && be_now_ms() - start > 200) {
                    /* /proc/net/unix unavailable (sandbox): accept the
                     * socket inode plus a short grace period. */
                    return 0;
                }
            } else if (S_ISREG(st.st_mode)) {
                set_err(err, errcap, "%s exists and is a regular file; "
                                     "refusing to use it", path);
                return BE_ERR_PEER_CRED;
            }
        }

        if (!be_proc_alive(pid)) {
            set_err(err, errcap,
                    "be-server (pid %ld) exited before it started listening "
                    "on %s", (long)pid, path);
            return BE_ERR_NO_SERVER;
        }
        if (be_now_ms() >= deadline) {
            set_err(err, errcap,
                    "timed out after %ums waiting for be-server (pid %ld) to "
                    "listen on %s", (unsigned)timeout_ms, (long)pid, path);
            return BE_ERR_TIMEOUT;
        }
        be_sleep_ms((uint32_t)backoff);
        if (backoff < 50) backoff *= 2;
    }
}

int be_connect_path(const char *path, pid_t expect_pid, uint32_t timeout_ms,
                    int *out_fd, char *err, size_t errcap) {
    int64_t deadline;
    uint32_t backoff = 5;
    int last_errno = 0;

    if (!path || !out_fd) {
        set_err(err, errcap, "be_connect_path: bad arguments");
        return BE_ERR_INTERNAL;
    }
    *out_fd = -1;
    deadline = be_now_ms() + (int64_t)(timeout_ms ? timeout_ms : 5000);

    for (;;) {
        int fd = -1, errn = 0, rc;
        if (try_connect_once(path, 250, &fd, &errn) == 0) {
            rc = be_peer_verify(fd, expect_pid, (uid_t)-1, err, errcap);
            if (rc != 0) {
                close(fd);
                return rc;
            }
            *out_fd = fd;
            return 0;
        }
        last_errno = errn;
        if (errn != ENOENT && errn != ECONNREFUSED && errn != ETIMEDOUT &&
            errn != EAGAIN && errn != EINTR) {
            set_err(err, errcap, "connect %s: %s", path, strerror(errn));
            return (errn == EACCES || errn == EPERM) ? BE_ERR_PEER_CRED
                                                     : BE_ERR_IO;
        }
        if (be_now_ms() >= deadline) {
            set_err(err, errcap, "timed out connecting to %s: %s", path,
                    strerror(last_errno ? last_errno : ETIMEDOUT));
            return BE_ERR_TIMEOUT;
        }
        be_sleep_ms(backoff);
        if (backoff < 100) backoff *= 2;
    }
}
