/*
 * server/library.c -- T02: real x86_64 library loading, special-function
 * registry, core-symbol dispatch, weak wave-1 fallbacks.
 *
 * Owner: T02 (this file).  Interface: server/runtime.h, server/special.h.
 *
 * Responsibilities
 * ----------------
 *  1. Resolve and dlopen the *x86_64* libbrowserengine.  The loong64 proxy
 *     is also called libbrowserengine.so, so the file is validated as an
 *     x86-64 ELF before dlopen; a wrong-architecture file is refused with a
 *     message that names the proxy recursion risk.
 *  2. Cache dlsym results; a missing symbol is a per-function error.
 *  3. Call browser_engine_global_init() exactly once at startup with the
 *     forwarded client cmdline and the server log/event trampolines, and
 *     make a later client-initiated global_init idempotent (a special
 *     handler intercepts it before generated dispatch).
 *  4. Serve the small core set (get_version / get_param_by_id / set_config /
 *     choose_win_local_files / login-state helpers) so the server is useful
 *     before T03's generated dispatch is linked.
 *  5. Provide the weak fallbacks required by INTERFACES.md section 6.1 and
 *     the special-registry implementation described in section 6.
 *
 * Threading
 * ---------
 * Symbol lookups, the special registry and global_init are mutex-guarded.
 * The per-call trace annotation is thread-local.
 */

#define _GNU_SOURCE 1

#include "server/runtime.h"
#include "server/callbacks.h"
#include "server/special.h"

/* T03 generates the id macros; use them when present so the pre-init-safe
 * whitelist never hardcodes raw numbers.  Runtime-only builds (T03 absent)
 * fall back to the same FNV-1a algorithm from the names. */
#if defined(__has_include)
#  if __has_include("generated/fn_ids.h")
#    include "generated/fn_ids.h"
#    define T02_HAVE_FN_IDS 1
#  endif
#endif

#include <dlfcn.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* Implemented in server/rpc_server.c (T02): re-arm PR_SET_PDEATHSIG, verify
 * the original parent still exists, and repair the SIGCHLD reaper after the
 * closed library touched process state. */
extern void be_server_process_hygiene(const char *where);

/* Weak default so unit tests can link server/library.c without the socket
 * runtime; server/rpc_server.c provides the strong implementation. */
__attribute__((weak)) void be_server_process_hygiene(const char *where) {
    (void)where;
}

/* ------------------------------------------------------------------ */
/* small utilities                                                     */
/* ------------------------------------------------------------------ */

#define T02_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))
#define T02_MAX_ARGS 4096u

/* FNV-1a32, identical to the id algorithm in tools/check_spec.py (T00).
 * A name whose hash lands in the reserved 0xF0000000 block has bit 28
 * flipped so it can never be mistaken for a control fn_id. */
uint32_t be_t02_fn_id_for_name(const char *name) {
    uint32_t h = 2166136261u;
    const unsigned char *p = (const unsigned char *)name;
    if (!name) return 0;
    while (*p) {
        h ^= (uint32_t)*p++;
        h *= 16777619u;
    }
    if ((h & BE_FN_ID_RESERVED_MASK) == BE_FN_ID_RESERVED_MASK) {
        h ^= 0x10000000u;
    }
    return h;
}

static char *t02_strdup(const char *s) {
    size_t n;
    char *p;
    if (!s) return NULL;
    n = strlen(s);
    p = (char *)malloc(n + 1u);
    if (!p) return NULL;
    memcpy(p, s, n + 1u);
    return p;
}

static const char *t02_getenv_nonempty(const char *name) {
    const char *v = getenv(name);
    return (v && *v) ? v : NULL;
}

/* ------------------------------------------------------------------ */
/* configuration-derived strings (owned by library.c)                  */
/* ------------------------------------------------------------------ */

static char g_app_dir[4096];
static char g_exe_dir[4096];
static char g_client_cmdline[16384];
static char g_lib_path[4096];
static char g_lib_error[1024];

static int t02_dirname_of(const char *path, char *out, size_t cap) {
    const char *slash;
    size_t n;
    if (!path || !*path) return -1;
    slash = strrchr(path, '/');
    if (!slash) {
        if (cap < 2u) return -1;
        strcpy(out, ".");
        return 0;
    }
    n = (size_t)(slash - path);
    if (n == 0u) n = 1u; /* "/x" -> "/" */
    if (n + 1u > cap) return -1;
    memcpy(out, path, n);
    out[n] = '\0';
    return 0;
}

static int t02_exe_path(char *out, size_t cap) {
    ssize_t n = readlink("/proc/self/exe", out, cap - 1u);
    if (n <= 0) return -1;
    out[n] = '\0';
    return 0;
}

static void t02_derive_dirs(void) {
    if (!g_exe_dir[0]) {
        char exe[4096];
        if (t02_exe_path(exe, sizeof(exe)) == 0) {
            (void)t02_dirname_of(exe, g_exe_dir, sizeof(g_exe_dir));
        }
    }
    if (!g_app_dir[0]) {
        const char *env = t02_getenv_nonempty("BE_APP_DIR");
        if (env) {
            snprintf(g_app_dir, sizeof(g_app_dir), "%s", env);
        } else if (g_exe_dir[0]) {
            snprintf(g_app_dir, sizeof(g_app_dir), "%s", g_exe_dir);
        }
    }
}

const char *be_server_app_dir(void) {
    t02_derive_dirs();
    return g_app_dir[0] ? g_app_dir : NULL;
}

/* Set by be_server_config_from_args(); NULL keeps /proc/self/cmdline. */
static void t02_set_client_cmdline(const char *s) {
    if (!s || !*s) return;
    snprintf(g_client_cmdline, sizeof(g_client_cmdline), "%s", s);
}

static void t02_read_own_cmdline(void) {
    FILE *fp;
    char buf[8192];
    size_t n, i;
    size_t used = 0;
    if (g_client_cmdline[0]) return;
    fp = fopen("/proc/self/cmdline", "rb");
    if (!fp) return;
    n = fread(buf, 1, sizeof(buf), fp);
    fclose(fp);
    if (!n) return;
    /* /proc/self/cmdline items are NUL separated; the bridge format is
     * "exe|arg1|arg2" (see INTERFACES.md section 9 and the task book). */
    for (i = 0; i < n && used + 2u < sizeof(g_client_cmdline); i++) {
        if (buf[i] == '\0') {
            if (i + 1u < n) g_client_cmdline[used++] = '|';
        } else {
            g_client_cmdline[used++] = buf[i];
        }
    }
    g_client_cmdline[used] = '\0';
}

const char *be_server_client_cmdline(void) {
    t02_read_own_cmdline();
    return g_client_cmdline;
}

/* Used by be_server_config_from_args() in rpc_server.c. */
void be_t02_set_app_dir(const char *dir) {
    if (dir && *dir) snprintf(g_app_dir, sizeof(g_app_dir), "%s", dir);
}

void be_t02_set_client_cmdline(const char *cmdline) {
    t02_set_client_cmdline(cmdline);
}

/* ------------------------------------------------------------------ */
/* ELF validation                                                      */
/* ------------------------------------------------------------------ */

typedef struct t02_elf_info {
    int is_elf;
    int class64;
    int little_endian;
    int machine;
    int ok_x86_64;
} t02_elf_info;

static int t02_probe_elf(const char *path, t02_elf_info *info,
                         char *err, size_t errcap) {
    int fd;
    unsigned char hdr[EI_NIDENT + 2u + 2u]; /* ident + e_type + e_machine */
    ssize_t n;
    memset(info, 0, sizeof(*info));
    fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        snprintf(err, errcap, "cannot open '%s': %s", path, strerror(errno));
        return -1;
    }
    n = read(fd, hdr, sizeof(hdr));
    close(fd);
    if (n < (ssize_t)sizeof(hdr)) {
        snprintf(err, errcap, "'%s' is too short to be an ELF shared object",
                 path);
        return -1;
    }
    if (hdr[EI_MAG0] != ELFMAG0 || hdr[EI_MAG1] != ELFMAG1 ||
        hdr[EI_MAG2] != ELFMAG2 || hdr[EI_MAG3] != ELFMAG3) {
        snprintf(err, errcap, "'%s' is not an ELF file", path);
        return -1;
    }
    info->is_elf = 1;
    info->class64 = (hdr[EI_CLASS] == ELFCLASS64);
    info->little_endian = (hdr[EI_DATA] == ELFDATA2LSB);
    /* e_machine follows e_type (2 bytes each) right after the 16-byte
     * e_ident on both ELF32 and ELF64. */
    info->machine = (int)hdr[EI_NIDENT + 2u] |
                    ((int)hdr[EI_NIDENT + 3u] << 8);
    info->ok_x86_64 = info->class64 && info->little_endian &&
                      info->machine == EM_X86_64;
    if (!info->ok_x86_64) {
        snprintf(err, errcap,
                 "refusing '%s': not an x86-64 ELF (class=%s, data=%s, "
                 "machine=%d). libbrowserengine.so inside the app dir may be "
                 "the loong64 proxy; point BE_LIB_PATH at the real x86_64 "
                 "library instead of loading the proxy recursively.",
                 path, info->class64 ? "ELF64" : "ELF32",
                 info->little_endian ? "LE" : "BE", info->machine);
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* dlopen / dlsym                                                      */
/* ------------------------------------------------------------------ */

typedef struct t02_sym {
    struct t02_sym *next;
    char *name;
    void *fn;
} t02_sym;

static void *g_lib;
static int g_lib_open;
static t02_sym *g_syms;
static pthread_mutex_t g_lib_mu = PTHREAD_MUTEX_INITIALIZER;
static char *g_version;
static int g_global_init_done;
static int g_global_init_status;
static int g_global_init_running;
static pthread_t g_global_init_thread;
static pthread_mutex_t g_init_mu = PTHREAD_MUTEX_INITIALIZER;

/* Lazy initialisation (T02 follow-up):
 *   - no global_init at server start;
 *   - first known call that needs the library triggers the trampoline init;
 *   - a client browser_engine_global_init arriving first installs the
 *     client's real callback closures instead (T04).
 * --no-auto-init clears this; an explicit client global_init still runs. */
static int g_auto_init_enabled = 0; /* opt-in via BE_SERVER_AUTO_INIT=1 */

enum {
    T02_INIT_SRC_NONE = 0,
    T02_INIT_SRC_TRAMPOLINE = 1, /* server stubs only (D01 applies) */
    T02_INIT_SRC_CLIENT = 2,     /* all client callback tokens resolved */
    T02_INIT_SRC_MIXED = 3       /* some client callbacks, some stubs */
};
static int g_init_source = T02_INIT_SRC_NONE;

int be_server_lib_is_open(void) { return g_lib_open; }

/* Called by be_server_run() from the parsed --no-auto-init flag. */
void be_t02_set_auto_init(int enabled) {
    g_auto_init_enabled = enabled ? 1 : 0;
}

int be_server_auto_init_enabled(void) { return g_auto_init_enabled; }

const char *be_server_lib_error(void) {
    return g_lib_error[0] ? g_lib_error : NULL;
}

static int t02_core_symbols_ok(void *lib) {
    static const char *core[] = {"browser_engine_global_init",
                                 "browser_engine_get_version",
                                 "browser_engine_get_param_by_id"};
    size_t i;
    for (i = 0; i < T02_ARRAY_LEN(core); i++) {
        if (!dlsym(lib, core[i])) {
            snprintf(g_lib_error, sizeof(g_lib_error),
                     "core symbol '%s' missing from the loaded library: %s",
                     core[i], dlerror() ? dlerror() : "dlsym failed");
            return -1;
        }
    }
    return 0;
}

int be_server_lib_open(const char *path) {
    char resolved[4096];
    char err[1024];
    const char *candidates[4];
    int ncand = 0;
    int i;
    void *lib;
    t02_elf_info elf;

    pthread_mutex_lock(&g_lib_mu);
    if (g_lib_open) {
        int same = (path == NULL) || (strcmp(g_lib_path, path) == 0);
        pthread_mutex_unlock(&g_lib_mu);
        return same ? 0 : BE_ERR_BUSY;
    }

    resolved[0] = '\0';
    if (path && *path) {
        candidates[ncand++] = path;
    } else {
        const char *env = t02_getenv_nonempty("BE_LIB_PATH");
        t02_derive_dirs();
        if (env) candidates[ncand++] = env;
        if (g_app_dir[0]) {
            static char cand_app[4096];
            snprintf(cand_app, sizeof(cand_app), "%s/libbrowserengine-x86_64.so",
                     g_app_dir);
            candidates[ncand++] = cand_app;
        }
        if (g_exe_dir[0]) {
            static char cand_exe[4096];
            if (!g_app_dir[0] || strcmp(g_app_dir, g_exe_dir) != 0) {
                snprintf(cand_exe, sizeof(cand_exe),
                         "%s/libbrowserengine-x86_64.so", g_exe_dir);
                candidates[ncand++] = cand_exe;
            }
        }
        {
            /* T05 passes the x86 dependency directory; use it as the last
             * search root.  Dependencies themselves are found because T05
             * also puts it on LD_LIBRARY_PATH before exec. */
            const char *x86dir = t02_getenv_nonempty("BE_X86_LIB_DIR");
            if (x86dir) {
                static char cand_x86[4096];
                snprintf(cand_x86, sizeof(cand_x86),
                         "%s/libbrowserengine-x86_64.so", x86dir);
                candidates[ncand++] = cand_x86;
            }
        }
    }

    if (ncand == 0) {
        snprintf(g_lib_error, sizeof(g_lib_error),
                 "no library path: set BE_LIB_PATH or pass --lib "
                 "(searched libbrowserengine-x86_64.so next to the server)");
        pthread_mutex_unlock(&g_lib_mu);
        return BE_ERR_LIB_SYMBOL;
    }

    for (i = 0; i < ncand; i++) {
        if (access(candidates[i], R_OK) == 0) {
            snprintf(resolved, sizeof(resolved), "%s", candidates[i]);
            break;
        }
    }
    if (!resolved[0]) {
        snprintf(resolved, sizeof(resolved), "%s", candidates[0]);
    }

    if (t02_probe_elf(resolved, &elf, err, sizeof(err)) != 0) {
        snprintf(g_lib_error, sizeof(g_lib_error), "%s", err);
        pthread_mutex_unlock(&g_lib_mu);
        return BE_ERR_LIB_SYMBOL;
    }

    lib = dlopen(resolved, RTLD_NOW | RTLD_GLOBAL);
    if (!lib) {
        const char *e = dlerror();
        snprintf(g_lib_error, sizeof(g_lib_error), "dlopen('%s') failed: %s",
                 resolved, e ? e : "unknown dlerror");
        pthread_mutex_unlock(&g_lib_mu);
        return BE_ERR_LIB_SYMBOL;
    }
    if (t02_core_symbols_ok(lib) != 0) {
        dlclose(lib);
        pthread_mutex_unlock(&g_lib_mu);
        return BE_ERR_LIB_SYMBOL;
    }

    g_lib = lib;
    g_lib_open = 1;
    snprintf(g_lib_path, sizeof(g_lib_path), "%s", resolved);
    {
        const char *(*ver)(void) =
            (const char *(*)(void))dlsym(lib, "browser_engine_get_version");
        const char *v = ver ? ver() : NULL;
        free(g_version);
        g_version = t02_strdup(v ? v : "");
    }
    snprintf(g_lib_error, sizeof(g_lib_error), "%s", "");
    pthread_mutex_unlock(&g_lib_mu);
    return 0;
}

void be_server_lib_close(void) {
    t02_sym *s;
    pthread_mutex_lock(&g_lib_mu);
    for (s = g_syms; s;) {
        t02_sym *n = s->next;
        free(s->name);
        free(s);
        s = n;
    }
    g_syms = NULL;
    if (g_lib) dlclose(g_lib);
    g_lib = NULL;
    g_lib_open = 0;
    free(g_version);
    g_version = NULL;
    pthread_mutex_unlock(&g_lib_mu);
}

void *be_lib_symbol(const char *name) {
    t02_sym *s;
    void *fn = NULL;
    if (!name || !*name) return NULL;
    pthread_mutex_lock(&g_lib_mu);
    if (!g_lib_open) {
        snprintf(g_lib_error, sizeof(g_lib_error),
                 "library is not open (call be_server_lib_open first)");
        pthread_mutex_unlock(&g_lib_mu);
        return NULL;
    }
    for (s = g_syms; s; s = s->next) {
        if (!strcmp(s->name, name)) {
            fn = s->fn;
            pthread_mutex_unlock(&g_lib_mu);
            return fn;
        }
    }
    dlerror();
    fn = dlsym(g_lib, name);
    if (!fn) {
        const char *e = dlerror();
        snprintf(g_lib_error, sizeof(g_lib_error), "dlsym('%s') failed: %s",
                 name, e ? e : "symbol not found");
        pthread_mutex_unlock(&g_lib_mu);
        return NULL;
    }
    s = (t02_sym *)calloc(1u, sizeof(*s));
    if (s) {
        s->name = t02_strdup(name);
        s->fn = fn;
        if (s->name) {
            s->next = g_syms;
            g_syms = s;
        } else {
            free(s);
        }
    }
    snprintf(g_lib_error, sizeof(g_lib_error), "%s", "");
    pthread_mutex_unlock(&g_lib_mu);
    return fn;
}

const char *be_lib_version(void) {
    const char *v;
    pthread_mutex_lock(&g_lib_mu);
    v = g_version;
    pthread_mutex_unlock(&g_lib_mu);
    return v;
}

/* ------------------------------------------------------------------ */
/* per-call trace annotation (thread-local)                            */
/* ------------------------------------------------------------------ */

typedef struct t02_call_info {
    const char *name;
    const char *symbol;
    int32_t status;
    int32_t lib_status;
} t02_call_info;

static __thread t02_call_info t_call_info;
static __thread int t_call_annotated;

void be_server_call_info_set(const char *name, const char *symbol,
                             int32_t status, int32_t lib_status) {
    t_call_info.name = name;
    t_call_info.symbol = symbol;
    t_call_info.status = status;
    t_call_info.lib_status = lib_status;
    t_call_annotated = 1;
}

void be_server_call_info_clear(void) {
    t_call_info.name = NULL;
    t_call_info.symbol = NULL;
    t_call_info.status = 0;
    t_call_info.lib_status = 0;
    t_call_annotated = 0;
}

/* Per-request: true once T03 (generated dispatch) or a special handler has
 * annotated this call.  be_lib_call() only fills a fallback annotation when
 * this is false, so the dispatcher's symbol/lib_status survive. */
int be_server_call_info_annotated(void) { return t_call_annotated; }

const char *be_server_call_info_name(void) { return t_call_info.name; }
const char *be_server_call_info_symbol(void) { return t_call_info.symbol; }
int32_t be_server_call_info_status(void) { return t_call_info.status; }
int32_t be_server_call_info_lib_status(void) { return t_call_info.lib_status; }

/* ------------------------------------------------------------------ */
/* special registry (INTERFACES.md section 6)                          */
/* ------------------------------------------------------------------ */

typedef struct t02_special {
    char *name;
    uint32_t fn_id;
    be_special_handler handler;
    void *user;
} t02_special;

#define T02_MAX_SPECIALS 1024u

static t02_special g_specials[T02_MAX_SPECIALS];
static size_t g_special_count;
static pthread_mutex_t g_special_mu = PTHREAD_MUTEX_INITIALIZER;

static t02_special *t02_find_special_locked(const char *name, uint32_t fn_id) {
    size_t i;
    for (i = 0; i < g_special_count; i++) {
        if (name && g_specials[i].name && !strcmp(g_specials[i].name, name)) {
            return &g_specials[i];
        }
    }
    if (fn_id) {
        for (i = 0; i < g_special_count; i++) {
            if (g_specials[i].fn_id == fn_id) return &g_specials[i];
        }
    }
    return NULL;
}

int be_register_special_id(uint32_t fn_id, const char *fn_name,
                           be_special_handler handler, void *user) {
    t02_special *slot;
    uint32_t id = fn_id;
    if (!handler || !fn_name || !*fn_name) return BE_ERR_INTERNAL;
    if (!id) id = be_t02_fn_id_for_name(fn_name);
    pthread_mutex_lock(&g_special_mu);
    slot = t02_find_special_locked(fn_name, 0);
    if (slot) {
        int same = (slot->handler == handler && slot->user == user &&
                    slot->fn_id == id);
        pthread_mutex_unlock(&g_special_mu);
        return same ? 0 : BE_ERR_DUPLICATE;
    }
    if (g_special_count >= T02_MAX_SPECIALS) {
        pthread_mutex_unlock(&g_special_mu);
        return BE_ERR_BUSY;
    }
    slot = &g_specials[g_special_count];
    slot->name = t02_strdup(fn_name);
    if (!slot->name) {
        pthread_mutex_unlock(&g_special_mu);
        return BE_ERR_INTERNAL;
    }
    slot->fn_id = id;
    slot->handler = handler;
    slot->user = user;
    g_special_count++;
    pthread_mutex_unlock(&g_special_mu);
    return 0;
}

int be_register_special(const char *fn_name, be_special_handler handler,
                        void *user) {
    if (!fn_name || !*fn_name) return BE_ERR_INTERNAL;
    return be_register_special_id(be_t02_fn_id_for_name(fn_name), fn_name,
                                  handler, user);
}

int be_unregister_special(const char *fn_name) {
    size_t i;
    int found = 0;
    if (!fn_name) return BE_ERR_INTERNAL;
    pthread_mutex_lock(&g_special_mu);
    for (i = 0; i < g_special_count; i++) {
        if (g_specials[i].name && !strcmp(g_specials[i].name, fn_name)) {
            free(g_specials[i].name);
            g_specials[i] = g_specials[g_special_count - 1u];
            memset(&g_specials[g_special_count - 1u], 0, sizeof(g_specials[0]));
            g_special_count--;
            found = 1;
            break;
        }
    }
    pthread_mutex_unlock(&g_special_mu);
    return found ? 0 : BE_ERR_NOT_FOUND;
}

size_t be_special_count(void) {
    size_t n;
    pthread_mutex_lock(&g_special_mu);
    n = g_special_count;
    pthread_mutex_unlock(&g_special_mu);
    return n;
}

int be_special_try_call(uint32_t fn_id, const char *fn_name, be_value *args,
                        uint32_t argc, be_value *ret) {
    be_special_handler handler = NULL;
    void *user = NULL;
    int rc;
    pthread_mutex_lock(&g_special_mu);
    {
        t02_special *slot = t02_find_special_locked(fn_name, fn_id);
        if (slot) {
            handler = slot->handler;
            user = slot->user;
        }
    }
    pthread_mutex_unlock(&g_special_mu);
    if (!handler) return 0;
    rc = handler(args, argc, ret, user);
    if (rc < 0) return rc;
    return 1;
}

static const char *t02_special_name_by_id(uint32_t fn_id) {
    const char *name = NULL;
    pthread_mutex_lock(&g_special_mu);
    {
        t02_special *slot = t02_find_special_locked(NULL, fn_id);
        if (slot) name = slot->name;
    }
    pthread_mutex_unlock(&g_special_mu);
    return name;
}

/* ------------------------------------------------------------------ */
/* weak wave-1 fallbacks (INTERFACES.md section 6.1)                   */
/* ------------------------------------------------------------------ */

#if defined(__GNUC__) || defined(__clang__)
#define T02_WEAK __attribute__((weak))
#else
#define T02_WEAK
#endif

T02_WEAK int be_dispatch_generated(uint32_t fn_id, be_value *args,
                                   uint32_t argc, be_value *ret) {
    (void)fn_id;
    (void)args;
    (void)argc;
    if (ret) *ret = be_value_void();
    return BE_ERR_UNKNOWN_FN;
}

T02_WEAK const char *be_generated_fn_name(uint32_t fn_id) {
    (void)fn_id;
    return NULL;
}

T02_WEAK const char *be_generated_proto_name(uint32_t proto_id) {
    (void)proto_id;
    return NULL;
}

T02_WEAK int be_generated_make_closure(uint64_t token, uint32_t proto_id,
                                       void *user, void **out_fn) {
    (void)token;
    (void)proto_id;
    (void)user;
    if (out_fn) *out_fn = NULL;
    return BE_ERR_UNSUPPORTED;
}

T02_WEAK int be_callbacks_token_to_fn(uint64_t token, uint32_t proto_id,
                                      void **out_fn) {
    (void)token;
    (void)proto_id;
    if (out_fn) *out_fn = NULL;
    return BE_ERR_CALLBACK;
}

T02_WEAK int be_callbacks_release(uint64_t token) {
    (void)token;
    return BE_ERR_NOT_FOUND;
}

/* T04 owns the strong versions in server/callbacks.c.  The weak defaults
 * keep --runtime-only linkable and make the startup global_init observable
 * on stderr before any client is connected. */
T02_WEAK void be_server_on_log(uint32_t level, const char *message) {
    fprintf(stderr, "[be-server] lib log %u: %s\n", (unsigned)level,
            message ? message : "<null>");
}

T02_WEAK void be_server_on_event(int32_t type, const char *message,
                                 int32_t code) {
    fprintf(stderr, "[be-server] lib event %d/%d: %s\n", (int)type, (int)code,
            message ? message : "<null>");
}

/* ------------------------------------------------------------------ */
/* global_init                                                         */
/* ------------------------------------------------------------------ */

#define T02_PROTO_INTERNAL_LOG 3960283321u   /* browserEngineInternalLogCallback */
#define T02_PROTO_COMMON_EVENT 338524299u    /* browserEngineCommonEventCallback */

typedef uint32_t (*t02_global_init_fn)(void *log_cb, void *event_cb,
                                       const char *cmdline);
typedef const char *(*t02_get_version_fn)(void);
typedef char *(*t02_get_param_fn)(int32_t id, int32_t *out);
typedef uint32_t (*t02_set_config_fn)(uint32_t key, const char *value);
typedef char *(*t02_choose_files_fn)(int64_t hwnd, const char *arg, int32_t *out);
typedef uint32_t (*t02_void_fn)(void);
typedef uint32_t (*t02_string_fn)(const char *s);
typedef char *(*t02_get_cmdline_fn)(const char *arg, int32_t *out);
typedef char *(*t02_get_setting_fn)(bool flag, const char *a, const char *b,
                                    int32_t *out);

int be_server_global_init_done(void) { return g_global_init_done; }

int be_server_global_init_status(void) { return g_global_init_status; }

/* Resolve a client callback token to a native pointer when T04 is linked;
 * otherwise fall back to the server's own trampoline.  The proto ids are the
 * frozen api.json values for the two global_init callbacks. */
/* A cmdline is "exe|arg..."; a JSON config blob ("{}", "[...]") is not. */
static int t02_looks_like_cmdline(const char *s) {
    if (!s || !*s) return 0;
    while (*s == ' ' || *s == '\t') s++;
    if (!*s || *s == '{' || *s == '[') return 0;
    return 1;
}

/* Resolve one global_init callback argument.  A client token is only usable
 * when T04's closure factory is linked; otherwise we fall back to the server
 * trampoline and remember that this init is not fully client-owned (D01). */
static void *t02_callback_or_trampoline(const be_value *v, uint32_t proto_id,
                                        void *fallback, int *client_count,
                                        int *trampoline_count) {
    void *fn = NULL;
    if (v && v->kind == BE_VAL_U64 && v->v.u64 != 0u) {
        if (be_callbacks_token_to_fn(v->v.u64, proto_id, &fn) == 0 && fn) {
            if (client_count) (*client_count)++;
            return fn;
        }
        fprintf(stderr,
                "[be-server] global_init callback token %llu (proto %u) cannot "
                "be resolved to a closure; falling back to the server "
                "trampoline (D01)\n",
                (unsigned long long)v->v.u64, (unsigned)proto_id);
    }
    if (trampoline_count) (*trampoline_count)++;
    return fallback;
}

static int t02_do_global_init_locked(const char *cmdline, const be_value *args,
                                     uint32_t argc) {
    t02_global_init_fn init_fn;
    void *log_cb;
    void *event_cb;
    const char *use_cmdline = cmdline;
    const char *cmdline_src = "explicit";
    int client_cbs = 0;
    int trampoline_cbs = 0;
    int source;
    uint32_t st;
    struct timespec t0, t1;
    long long elapsed_us;

    init_fn = (t02_global_init_fn)be_lib_symbol("browser_engine_global_init");
    if (!init_fn) return BE_ERR_LIB_SYMBOL;

    /* The third argument is the client cmdline ("exe|arg...").  Some call
     * sites pass a JSON config blob ("{}") instead; that is not a cmdline, so
     * fall back to BE_CLIENT_CMDLINE (forwarded from the proxy) and finally
     * to our own /proc/self/cmdline.  The chosen source is logged. */
    if (cmdline && *cmdline) {
        use_cmdline = cmdline;
        cmdline_src = "explicit";
    } else if (args && argc >= 3u && args[2].kind == BE_VAL_STRING &&
               args[2].v.str && args[2].len > 0u &&
               t02_looks_like_cmdline(args[2].v.str)) {
        use_cmdline = args[2].v.str;
        cmdline_src = "client request";
    } else {
        const char *env = be_server_client_cmdline();
        if (env && *env) {
            use_cmdline = env;
            cmdline_src = "BE_CLIENT_CMDLINE";
        } else {
            use_cmdline = "";
            cmdline_src = "empty";
        }
    }

    log_cb = t02_callback_or_trampoline(argc >= 1u ? &args[0] : NULL,
                                        T02_PROTO_INTERNAL_LOG,
                                        (void *)&be_server_on_log, &client_cbs,
                                        &trampoline_cbs);
    event_cb = t02_callback_or_trampoline(argc >= 2u ? &args[1] : NULL,
                                          T02_PROTO_COMMON_EVENT,
                                          (void *)&be_server_on_event,
                                          &client_cbs, &trampoline_cbs);

    if (client_cbs > 0 && trampoline_cbs == 0) {
        source = T02_INIT_SRC_CLIENT;
    } else if (client_cbs > 0) {
        source = T02_INIT_SRC_MIXED;
    } else {
        source = T02_INIT_SRC_TRAMPOLINE;
    }

    fprintf(stderr,
            "[be-server] browser_engine_global_init(cmdline=%.240s "
            "[from %s]) callbacks: client=%d trampoline=%d\n",
            use_cmdline, cmdline_src, client_cbs, trampoline_cbs);
    clock_gettime(CLOCK_MONOTONIC, &t0);
    st = init_fn(log_cb, event_cb, use_cmdline);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    elapsed_us = (long long)(t1.tv_sec - t0.tv_sec) * 1000000ll +
                 (long long)(t1.tv_nsec - t0.tv_nsec) / 1000ll;
    fprintf(stderr,
            "[be-server] browser_engine_global_init -> %u (source=%s, %.1f ms)\n",
            (unsigned)st,
            source == T02_INIT_SRC_CLIENT
                ? "client-callbacks"
                : (source == T02_INIT_SRC_MIXED ? "mixed" : "trampolines"),
            (double)elapsed_us / 1000.0);
    /* global_init routinely spawns netdisk_service and may replace signal
     * dispositions; repair/reap here before serving the request. */
    be_server_process_hygiene("after global_init");
    pthread_mutex_lock(&g_init_mu);
    g_global_init_done = 1;
    g_global_init_status = (st == 0u) ? 0 : (int)st;
    g_init_source = source;
    pthread_mutex_unlock(&g_init_mu);
    return 0;
}

/* Called by be_server_run() before listening, and by the global_init special
 * handler when the client asks first.  Idempotent and safe to re-enter: a
 * recursive call on the initialising thread gets BE_ERR_BUSY instead of a
 * second library init. */
static int t02_ensure_global_init(const char *cmdline, const be_value *args,
                                  uint32_t argc) {
    int rc;
    for (;;) {
        pthread_mutex_lock(&g_init_mu);
        if (g_global_init_done) {
            int st = g_global_init_status;
            pthread_mutex_unlock(&g_init_mu);
            return st < 0 ? st : 0;
        }
        if (!g_global_init_running) {
            g_global_init_running = 1;
            g_global_init_thread = pthread_self();
            pthread_mutex_unlock(&g_init_mu);
            break;
        }
        {
            int same_thread = pthread_equal(g_global_init_thread, pthread_self());
            pthread_mutex_unlock(&g_init_mu);
            if (same_thread) return BE_ERR_BUSY;
        }
        usleep(1000);
    }

    rc = t02_do_global_init_locked(cmdline, args, argc);

    pthread_mutex_lock(&g_init_mu);
    g_global_init_running = 0;
    if (rc < 0) {
        /* Record the failure once so later callers get the same bridge error
         * instead of a second (possibly crashing) library init. */
        g_global_init_done = 1;
        g_global_init_status = rc;
    }
    pthread_mutex_unlock(&g_init_mu);
    return rc;
}

/* Entry point used by be_server_run() (declared locally there, not a public
 * frozen symbol). */
int be_server_auto_global_init(void) {
    return t02_ensure_global_init(NULL, NULL, 0u);
}

/* ------------------------------------------------------------------ */
/* core dispatch (usable before T03's generated dispatch is linked)    */
/* ------------------------------------------------------------------ */

typedef int (*t02_core_handler)(be_value *args, uint32_t argc, be_value *ret);

/* Copy a FreeStr return into a malloc'd buffer, free the library's pointer
 * inside the x86 process, and hand the copy to the request loop. */
static int t02_take_free_str(char *s, be_value *ret) {
    size_t n;
    char *copy;
    if (!s) {
        *ret = be_value_free_str(NULL, 0u);
        return 0;
    }
    n = strlen(s);
    if (n > 0xffffffffu) {
        free(s);
        return BE_ERR_ENCODE;
    }
    copy = (char *)malloc(n + 1u);
    if (!copy) {
        free(s);
        return BE_ERR_INTERNAL;
    }
    memcpy(copy, s, n + 1u);
    free(s);
    *ret = be_value_free_str(copy, (uint32_t)n);
    ret->flags |= BE_VAL_F_OWNED;
    return 0;
}

static int t02_argc_is(uint32_t argc, uint32_t want) {
    if (argc == want) return 0;
    return argc > want ? BE_ERR_TOO_MANY_ARGS : BE_ERR_BAD_VALUE;
}

static int t02_arg_kind(const be_value *args, uint32_t argc, uint32_t i,
                        be_value_kind want) {
    if (i >= argc) return BE_ERR_BAD_VALUE;
    if (args[i].kind != want) return BE_ERR_BAD_VALUE;
    return 0;
}

static int t02_h_get_version(be_value *args, uint32_t argc, be_value *ret) {
    const char *v;
    (void)args;
    if (t02_argc_is(argc, 0u)) return BE_ERR_TOO_MANY_ARGS;
    v = be_lib_version();
    if (!v) v = "";
    *ret = be_value_str(v, (uint32_t)strlen(v));
    return 0;
}

static int t02_h_get_param_by_id(be_value *args, uint32_t argc, be_value *ret) {
    t02_get_param_fn fn;
    int32_t out;
    char *s;
    int rc;
    rc = t02_argc_is(argc, 2u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_I32))) return rc;
    if ((rc = t02_arg_kind(args, argc, 1u, BE_VAL_I32))) return rc;
    fn = (t02_get_param_fn)be_lib_symbol("browser_engine_get_param_by_id");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    out = args[1].v.i32;
    s = fn(args[0].v.i32, &out);
    args[1].v.i32 = out;
    args[1].flags |= BE_VAL_F_INOUT;
    return t02_take_free_str(s, ret);
}

static int t02_h_set_config(be_value *args, uint32_t argc, be_value *ret) {
    t02_set_config_fn fn;
    const char *value;
    int rc;
    rc = t02_argc_is(argc, 2u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_U32))) return rc;
    if ((rc = t02_arg_kind(args, argc, 1u, BE_VAL_STRING))) return rc;
    fn = (t02_set_config_fn)be_lib_symbol("browser_engine_set_config");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    value = args[1].v.str ? args[1].v.str : "";
    *ret = be_value_u32(fn(args[0].v.u32, value));
    return 0;
}

static int t02_h_choose_win_local_files(be_value *args, uint32_t argc,
                                        be_value *ret) {
    t02_choose_files_fn fn;
    int32_t out;
    char *s;
    int rc;
    rc = t02_argc_is(argc, 3u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_I64))) return rc;
    if ((rc = t02_arg_kind(args, argc, 1u, BE_VAL_STRING))) return rc;
    if ((rc = t02_arg_kind(args, argc, 2u, BE_VAL_I32))) return rc;
    fn = (t02_choose_files_fn)be_lib_symbol(
        "browser_engine_choose_win_local_files");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    out = args[2].v.i32;
    s = fn(args[0].v.i64, args[1].v.str ? args[1].v.str : "", &out);
    args[2].v.i32 = out;
    args[2].flags |= BE_VAL_F_INOUT;
    return t02_take_free_str(s, ret);
}

static int t02_h_get_cmdline(be_value *args, uint32_t argc, be_value *ret) {
    t02_get_cmdline_fn fn;
    int32_t out;
    char *s;
    int rc;
    rc = t02_argc_is(argc, 2u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_STRING))) return rc;
    if ((rc = t02_arg_kind(args, argc, 1u, BE_VAL_I32))) return rc;
    fn = (t02_get_cmdline_fn)be_lib_symbol("browser_engine_get_cmdline");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    out = args[1].v.i32;
    s = fn(args[0].v.str ? args[0].v.str : "", &out);
    args[1].v.i32 = out;
    args[1].flags |= BE_VAL_F_INOUT;
    return t02_take_free_str(s, ret);
}

static int t02_h_get_setting(be_value *args, uint32_t argc, be_value *ret) {
    t02_get_setting_fn fn;
    int32_t out;
    char *s;
    int rc;
    rc = t02_argc_is(argc, 4u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_BOOL))) return rc;
    if ((rc = t02_arg_kind(args, argc, 1u, BE_VAL_STRING))) return rc;
    if ((rc = t02_arg_kind(args, argc, 2u, BE_VAL_STRING))) return rc;
    if ((rc = t02_arg_kind(args, argc, 3u, BE_VAL_I32))) return rc;
    fn = (t02_get_setting_fn)be_lib_symbol("browser_engine_get_setting");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    out = args[3].v.i32;
    s = fn(args[0].v.b != 0, args[1].v.str ? args[1].v.str : "",
           args[2].v.str ? args[2].v.str : "", &out);
    args[3].v.i32 = out;
    args[3].flags |= BE_VAL_F_INOUT;
    return t02_take_free_str(s, ret);
}

static int t02_h_load_local_login_info(be_value *args, uint32_t argc,
                                       be_value *ret) {
    t02_void_fn fn;
    int rc = t02_argc_is(argc, 0u);
    (void)args;
    if (rc) return BE_ERR_TOO_MANY_ARGS;
    fn = (t02_void_fn)be_lib_symbol("browser_engine_load_local_login_info");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn());
    return 0;
}

static int t02_h_set_login_state(be_value *args, uint32_t argc, be_value *ret) {
    t02_string_fn fn;
    int rc = t02_argc_is(argc, 1u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_STRING))) return rc;
    fn = (t02_string_fn)be_lib_symbol("browser_engine_set_login_state");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn(args[0].v.str ? args[0].v.str : ""));
    return 0;
}

static int t02_h_clear_login_state(be_value *args, uint32_t argc,
                                   be_value *ret) {
    t02_void_fn fn;
    int rc = t02_argc_is(argc, 0u);
    (void)args;
    if (rc) return BE_ERR_TOO_MANY_ARGS;
    fn = (t02_void_fn)be_lib_symbol("browser_engine_clear_login_state");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn());
    return 0;
}

/* Special: intercepts a client-initiated global_init.  The server has
 * already initialised the library at startup, so this only returns the
 * recorded status and never calls the library a second time. */
static int t02_h_global_init(be_value *args, uint32_t argc, be_value *ret,
                             void *user) {
    int rc;
    int was_done;
    (void)user;
    was_done = be_server_global_init_done();
    rc = t02_ensure_global_init(NULL, args, argc);
    if (rc < 0) return rc;
    if (was_done) {
        if (g_init_source == T02_INIT_SRC_CLIENT) {
            fprintf(stderr,
                    "[be-server] browser_engine_global_init: library already "
                    "initialised with client callbacks; returning recorded "
                    "status %d\n",
                    g_global_init_status);
        } else {
            fprintf(stderr,
                    "[be-server] browser_engine_global_init: library already "
                    "initialised with server trampolines; the client's callback "
                    "tokens cannot replace the registered callbacks (D01, "
                    "expected only when a non-global_init call raced ahead). "
                    "Returning recorded status %d\n",
                    g_global_init_status);
        }
    }
    *ret = be_value_u32((uint32_t)g_global_init_status);
    return 0;
}

BE_REGISTER_SPECIAL("browser_engine_global_init", t02_h_global_init);

typedef struct t02_core_entry {
    const char *name;
    t02_core_handler handler;
    uint32_t fn_id;
} t02_core_entry;

static t02_core_entry g_core[] = {
    {"browser_engine_get_version", t02_h_get_version, 0u},
    {"browser_engine_get_param_by_id", t02_h_get_param_by_id, 0u},
    {"browser_engine_set_config", t02_h_set_config, 0u},
    {"browser_engine_choose_win_local_files", t02_h_choose_win_local_files, 0u},
    {"browser_engine_get_cmdline", t02_h_get_cmdline, 0u},
    {"browser_engine_get_setting", t02_h_get_setting, 0u},
    {"browser_engine_load_local_login_info", t02_h_load_local_login_info, 0u},
    {"browser_engine_set_login_state", t02_h_set_login_state, 0u},
    {"browser_engine_clear_login_state", t02_h_clear_login_state, 0u},
};

static pthread_once_t g_core_once = PTHREAD_ONCE_INIT;

static void t02_init_core_ids(void) {
    size_t i;
    for (i = 0; i < T02_ARRAY_LEN(g_core); i++) {
        g_core[i].fn_id = be_t02_fn_id_for_name(g_core[i].name);
    }
}

static const t02_core_entry *t02_core_by_name(const char *name) {
    size_t i;
    if (!name) return NULL;
    pthread_once(&g_core_once, t02_init_core_ids);
    for (i = 0; i < T02_ARRAY_LEN(g_core); i++) {
        if (!strcmp(g_core[i].name, name)) return &g_core[i];
    }
    return NULL;
}

static const t02_core_entry *t02_core_by_id(uint32_t fn_id) {
    size_t i;
    pthread_once(&g_core_once, t02_init_core_ids);
    for (i = 0; i < T02_ARRAY_LEN(g_core); i++) {
        if (g_core[i].fn_id == fn_id) return &g_core[i];
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* T02-only test dispatcher (gated by BE_SERVER_TEST_DISPATCH=1)       */
/* ------------------------------------------------------------------ */
/*
 * --runtime-only links no generated display code, so tests need a way to
 * exercise the real dlsym -> invoke -> encode path against tests/mock/
 * mock_t02_lib.c.  This table is compiled in but inactive unless
 * BE_SERVER_TEST_DISPATCH is set; production dispatch is T03's generated
 * switch.  The ids live in 0x7E000000.. (never produced by FNV for the
 * frozen api.json; checked by tests/unit/server_runtime).
 */
enum {
    T02_MOCK_FN_ADD = 0x7EA00001u,
    T02_MOCK_FN_ECHO = 0x7EA00002u,
    T02_MOCK_FN_FREESTR = 0x7EA00003u,
    T02_MOCK_FN_INOUT = 0x7EA00004u,
    T02_MOCK_FN_TRIGGER_CB = 0x7EA00005u,
    T02_MOCK_FN_INIT_COUNT = 0x7EA00006u,
    T02_MOCK_FN_CMDLINE_MATCHES = 0x7EA00007u,
    T02_MOCK_FN_GET_CMDLINE = 0x7EA00008u,
    T02_MOCK_FN_EXIT_THREAD = 0x7EA00009u
};

typedef uint32_t (*t02_mock_add_fn)(uint32_t, uint32_t);
typedef const char *(*t02_mock_echo_fn)(const char *);
typedef char *(*t02_mock_freestr_fn)(uint32_t);
typedef uint32_t (*t02_mock_inout_fn)(int32_t, int32_t *);
typedef uint32_t (*t02_mock_trigger_fn)(uint32_t);
typedef uint32_t (*t02_mock_count_fn)(void);
typedef uint32_t (*t02_mock_cmdline_match_fn)(const char *);
typedef const char *(*t02_mock_get_string_fn)(void);
typedef uint32_t (*t02_mock_exit_thread_fn)(uint32_t);

static int t02_test_dispatch_active(void) {
    static int cached = -1;
    if (cached < 0) {
        const char *v = t02_getenv_nonempty("BE_SERVER_TEST_DISPATCH");
        cached = (v && strcmp(v, "0") != 0) ? 1 : 0;
    }
    return cached;
}

static const char *t02_test_name_by_id(uint32_t fn_id) {
    switch (fn_id) {
    case T02_MOCK_FN_ADD: return "mock_add";
    case T02_MOCK_FN_ECHO: return "mock_echo";
    case T02_MOCK_FN_FREESTR: return "mock_freestr";
    case T02_MOCK_FN_INOUT: return "mock_inout";
    case T02_MOCK_FN_TRIGGER_CB: return "mock_trigger_callback";
    case T02_MOCK_FN_INIT_COUNT: return "mock_get_init_count";
    case T02_MOCK_FN_CMDLINE_MATCHES: return "mock_cmdline_matches";
    case T02_MOCK_FN_GET_CMDLINE: return "mock_get_cmdline";
    case T02_MOCK_FN_EXIT_THREAD: return "mock_exit_thread";
    default: return NULL;
    }
}

static int t02_test_id_known(uint32_t fn_id) {
    if (!t02_test_dispatch_active()) return 0;
    switch (fn_id) {
    case T02_MOCK_FN_ADD:
    case T02_MOCK_FN_ECHO:
    case T02_MOCK_FN_FREESTR:
    case T02_MOCK_FN_INOUT:
    case T02_MOCK_FN_TRIGGER_CB:
    case T02_MOCK_FN_INIT_COUNT:
    case T02_MOCK_FN_CMDLINE_MATCHES:
    case T02_MOCK_FN_GET_CMDLINE:
    case T02_MOCK_FN_EXIT_THREAD:
        return 1;
    default:
        return 0;
    }
}

static int t02_h_mock_add(be_value *args, uint32_t argc, be_value *ret) {
    t02_mock_add_fn fn;
    int rc = t02_argc_is(argc, 2u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_U32))) return rc;
    if ((rc = t02_arg_kind(args, argc, 1u, BE_VAL_U32))) return rc;
    fn = (t02_mock_add_fn)be_lib_symbol("mock_add");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn(args[0].v.u32, args[1].v.u32));
    return 0;
}

static int t02_h_mock_echo(be_value *args, uint32_t argc, be_value *ret) {
    t02_mock_echo_fn fn;
    const char *s;
    int rc = t02_argc_is(argc, 1u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_STRING))) return rc;
    fn = (t02_mock_echo_fn)be_lib_symbol("mock_echo");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    s = fn(args[0].v.str ? args[0].v.str : "");
    if (!s) {
        *ret = be_value_str(NULL, 0u);
        return 0;
    }
    *ret = be_value_str(s, (uint32_t)strlen(s));
    return 0;
}

static int t02_h_mock_freestr(be_value *args, uint32_t argc, be_value *ret) {
    t02_mock_freestr_fn fn;
    int rc = t02_argc_is(argc, 1u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_U32))) return rc;
    fn = (t02_mock_freestr_fn)be_lib_symbol("mock_freestr");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    return t02_take_free_str(fn(args[0].v.u32), ret);
}

static int t02_h_mock_inout(be_value *args, uint32_t argc, be_value *ret) {
    t02_mock_inout_fn fn;
    int32_t out;
    int rc = t02_argc_is(argc, 2u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_I32))) return rc;
    if ((rc = t02_arg_kind(args, argc, 1u, BE_VAL_I32))) return rc;
    fn = (t02_mock_inout_fn)be_lib_symbol("mock_inout");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    out = args[1].v.i32;
    *ret = be_value_u32(fn(args[0].v.i32, &out));
    args[1].v.i32 = out;
    args[1].flags |= BE_VAL_F_INOUT;
    return 0;
}

static int t02_h_mock_trigger_cb(be_value *args, uint32_t argc, be_value *ret) {
    t02_mock_trigger_fn fn;
    int rc = t02_argc_is(argc, 1u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_U32))) return rc;
    fn = (t02_mock_trigger_fn)be_lib_symbol("mock_trigger_callback");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn(args[0].v.u32));
    return 0;
}

static int t02_h_mock_init_count(be_value *args, uint32_t argc, be_value *ret) {
    t02_mock_count_fn fn;
    int rc = t02_argc_is(argc, 0u);
    (void)args;
    if (rc) return BE_ERR_TOO_MANY_ARGS;
    fn = (t02_mock_count_fn)be_lib_symbol("mock_get_init_count");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn());
    return 0;
}

static int t02_h_mock_cmdline_matches(be_value *args, uint32_t argc,
                                      be_value *ret) {
    t02_mock_cmdline_match_fn fn;
    int rc = t02_argc_is(argc, 1u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_STRING))) return rc;
    fn = (t02_mock_cmdline_match_fn)be_lib_symbol("mock_cmdline_matches");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn(args[0].v.str ? args[0].v.str : ""));
    return 0;
}

static int t02_h_mock_get_cmdline(be_value *args, uint32_t argc,
                                  be_value *ret) {
    t02_mock_get_string_fn fn;
    const char *s;
    int rc = t02_argc_is(argc, 0u);
    (void)args;
    if (rc) return BE_ERR_TOO_MANY_ARGS;
    fn = (t02_mock_get_string_fn)be_lib_symbol("mock_get_cmdline");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    s = fn();
    *ret = be_value_str(s ? s : "", s ? (uint32_t)strlen(s) : 0u);
    return 0;
}

static int t02_h_mock_exit_thread(be_value *args, uint32_t argc,
                                  be_value *ret) {
    t02_mock_exit_thread_fn fn;
    int rc = t02_argc_is(argc, 1u);
    if (rc) return rc;
    if ((rc = t02_arg_kind(args, argc, 0u, BE_VAL_U32))) return rc;
    fn = (t02_mock_exit_thread_fn)be_lib_symbol("mock_exit_thread");
    if (!fn) return BE_ERR_LIB_SYMBOL;
    *ret = be_value_u32(fn(args[0].v.u32));
    return 0;
}

static int t02_test_call(uint32_t fn_id, be_value *args, uint32_t argc,
                         be_value *ret, const char **out_name) {
    struct {
        uint32_t id;
        const char *name;
        t02_core_handler handler;
    } table[] = {
        {T02_MOCK_FN_ADD, "mock_add", t02_h_mock_add},
        {T02_MOCK_FN_ECHO, "mock_echo", t02_h_mock_echo},
        {T02_MOCK_FN_FREESTR, "mock_freestr", t02_h_mock_freestr},
        {T02_MOCK_FN_INOUT, "mock_inout", t02_h_mock_inout},
        {T02_MOCK_FN_TRIGGER_CB, "mock_trigger_callback", t02_h_mock_trigger_cb},
        {T02_MOCK_FN_INIT_COUNT, "mock_get_init_count", t02_h_mock_init_count},
        {T02_MOCK_FN_CMDLINE_MATCHES, "mock_cmdline_matches",
         t02_h_mock_cmdline_matches},
        {T02_MOCK_FN_GET_CMDLINE, "mock_get_cmdline", t02_h_mock_get_cmdline},
        {T02_MOCK_FN_EXIT_THREAD, "mock_exit_thread", t02_h_mock_exit_thread},
    };
    size_t i;
    if (!t02_test_dispatch_active()) return BE_ERR_UNKNOWN_FN;
    for (i = 0; i < T02_ARRAY_LEN(table); i++) {
        if (table[i].id == fn_id) {
            int rc;
            if (out_name) *out_name = table[i].name;
            rc = table[i].handler(args, argc, ret);
            return rc;
        }
    }
    return BE_ERR_UNKNOWN_FN;
}

/* ------------------------------------------------------------------ */
/* pre-init-safe whitelist                                             */
/* ------------------------------------------------------------------ */
/*
 * Real-app evidence: the main process's first engine call is
 * browser_engine_get_param_by_id, and the real library serves it (and
 * get_version / get_cmdline / encrypt / decrypt) correctly with no
 * global_init.  Initialising early would wedge those calls in the trampoline
 * path and make the app's later global_init unable to install its JS
 * callbacks (D01).  These functions are therefore served *without* touching
 * global_init; everything else still lazy-inits first.
 *
 * BE_PREINIT_SAFE=<name>[,<name>...] extends the list; a leading '!' (or '-')
 * replaces the built-in list for experiments.  Names are matched by FNV id and
 * by generated name, so an entry works even when fn_ids.h is absent.
 */
typedef struct t02_preinit_entry {
    const char *name;
    uint32_t fn_id;
} t02_preinit_entry;

static t02_preinit_entry g_preinit[] = {
#ifdef T02_HAVE_FN_IDS
    {"browser_engine_get_version", BE_FN_BROWSER_ENGINE_GET_VERSION},
    {"browser_engine_get_param_by_id", BE_FN_BROWSER_ENGINE_GET_PARAM_BY_ID},
    {"browser_engine_get_cmdline", BE_FN_BROWSER_ENGINE_GET_CMDLINE},
    {"browser_engine_get_setting", BE_FN_BROWSER_ENGINE_GET_SETTING},
    {"browser_engine_encrypt", BE_FN_BROWSER_ENGINE_ENCRYPT},
    {"browser_engine_decrypt", BE_FN_BROWSER_ENGINE_DECRYPT},
#else
    {"browser_engine_get_version", 0u},
    {"browser_engine_get_param_by_id", 0u},
    {"browser_engine_get_cmdline", 0u},
    {"browser_engine_get_setting", 0u},
    {"browser_engine_encrypt", 0u},
    {"browser_engine_decrypt", 0u},
#endif
};

#define T02_PREINIT_MAX 64u
static t02_preinit_entry g_preinit_all[T02_PREINIT_MAX];
static size_t g_preinit_count;
static char g_preinit_env_buf[2048];
static size_t g_preinit_env_used;
static pthread_once_t g_preinit_once = PTHREAD_ONCE_INIT;

static int t02_is_space(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

static void t02_preinit_init(void) {
    size_t i;
    size_t nb = sizeof(g_preinit) / sizeof(g_preinit[0]);
    const char *env;

    g_preinit_count = 0;
    for (i = 0; i < nb && g_preinit_count < T02_PREINIT_MAX; i++) {
        t02_preinit_entry e = g_preinit[i];
        if (!e.fn_id) e.fn_id = be_t02_fn_id_for_name(e.name);
        g_preinit_all[g_preinit_count++] = e;
    }

    env = getenv("BE_PREINIT_SAFE");
    if (!env || !*env) return;
    if (*env == '!' || *env == '-') {
        /* replace the built-in whitelist (experiments only) */
        g_preinit_count = 0;
        env++;
    }
    while (*env && g_preinit_count < T02_PREINIT_MAX) {
        const char *start;
        size_t n;
        while (*env && (*env == ',' || t02_is_space(*env))) env++;
        if (!*env) break;
        start = env;
        while (*env && *env != ',' && !t02_is_space(*env)) env++;
        n = (size_t)(env - start);
        if (!n || g_preinit_env_used + n + 1u > sizeof(g_preinit_env_buf))
            continue;
        memcpy(g_preinit_env_buf + g_preinit_env_used, start, n);
        g_preinit_env_buf[g_preinit_env_used + n] = '\0';
        {
            t02_preinit_entry e;
            e.name = g_preinit_env_buf + g_preinit_env_used;
            e.fn_id = be_t02_fn_id_for_name(e.name);
            g_preinit_all[g_preinit_count++] = e;
        }
        g_preinit_env_used += n + 1u;
    }
}

static int t02_is_preinit_safe(uint32_t fn_id, const char *name) {
    size_t i;
    pthread_once(&g_preinit_once, t02_preinit_init);
    for (i = 0; i < g_preinit_count; i++) {
        if (g_preinit_all[i].fn_id == fn_id) return 1;
        if (name && g_preinit_all[i].name &&
            !strcmp(name, g_preinit_all[i].name))
            return 1;
    }
    return 0;
}

static int t02_debug_enabled(void) {
    const char *d = getenv("BE_DEBUG");
    return d && *d && strcmp(d, "0") != 0;
}

/* ------------------------------------------------------------------ */
/* be_lib_call                                                         */
/* ------------------------------------------------------------------ */

int be_lib_call(uint32_t fn_id, be_value *args, uint32_t argc, be_value *ret) {
    const char *name;
    const t02_core_entry *ce = NULL;
    int rc;
    int hit;

    if (!ret) return BE_ERR_INTERNAL;
    *ret = be_value_void();
    be_server_call_info_clear();

    name = be_generated_fn_name(fn_id);
    if (!name) {
        ce = t02_core_by_id(fn_id);
        if (ce) name = ce->name;
    }
    if (!name) name = t02_special_name_by_id(fn_id);
    if (!name) name = t02_test_name_by_id(fn_id);

    /* Lazy initialisation policy:
     *  - the client's own global_init installs the client callbacks;
     *  - a pre-init-safe whitelist (get_version/get_param/get_cmdline/
     *    encrypt/decrypt + BE_PREINIT_SAFE additions) is served with no init
     *    and no side effects;
     *  - any other known call triggers the trampoline init first.
     * --no-auto-init disables the trigger; explicit global_init still works. */
    if (name && !strcmp(name, "browser_engine_global_init")) {
        /* handled below by the special registry */
    } else if (!g_auto_init_enabled && !be_server_global_init_done()) {
        /* Default policy: never initialise on our own.  Everything before the
         * client's global_init is served as-is (the real library handles the
         * read-only paths correctly); we only record the call at BE_DEBUG. */
        if (t02_debug_enabled()) {
            fprintf(stderr,
                    "[be-server] pre-init call: %s (auto-init disabled)\n",
                    name ? name : "(unknown-by-id)");
        }
    } else if (t02_is_preinit_safe(fn_id, name)) {
        if (t02_debug_enabled()) {
            fprintf(stderr,
                    "[be-server] fn=%s: pre-init-safe, serving without init\n",
                    name ? name : "(by-id)");
        }
    } else {
        int known = (name != NULL) || t02_test_id_known(fn_id);
        if (known && g_auto_init_enabled && !be_server_global_init_done()) {
            rc = t02_ensure_global_init(NULL, NULL, 0u);
            if (rc < 0) {
                be_server_call_info_set(name, NULL, rc, 0);
                return rc;
            }
            if (be_server_global_init_status() != 0) {
                fprintf(stderr,
                        "[be-server] lazy global_init returned library status "
                        "%d; failing this call instead of using an "
                        "uninitialised library\n",
                        be_server_global_init_status());
                be_server_call_info_set(name, NULL, BE_ERR_INTERNAL,
                                        be_server_global_init_status());
                return BE_ERR_INTERNAL;
            }
        }
    }

    /* 1. special registry (T06 / G1..G7 / T02's global_init interceptor) */
    hit = be_special_try_call(fn_id, name, args, argc, ret);
    if (hit != 0) {
        const char *symbol = NULL;
        int32_t lib_status = 0;
        rc = hit < 0 ? hit : 0;
        /* T02's global_init special handler still calls a real symbol; make
         * server-c name it and carry its library status instead of null/0. */
        if (name && !strcmp(name, "browser_engine_global_init")) {
            symbol = name;
            if (ret->kind == BE_VAL_U32) lib_status = (int32_t)ret->v.u32;
        }
        if (!be_server_call_info_annotated()) {
            be_server_call_info_set(name, symbol, rc, lib_status);
        }
        return rc;
    }

    /* 2. T03 generated dispatch (weak default: BE_ERR_UNKNOWN_FN) */
    rc = be_dispatch_generated(fn_id, args, argc, ret);
    if (rc != BE_ERR_UNKNOWN_FN) {
        if (!be_server_call_info_annotated()) {
            be_server_call_info_set(name, NULL, rc, 0);
        }
        return rc;
    }

    /* 3. T02 core fallback for the small startup/DB set */
    if (!ce) ce = t02_core_by_name(name);
    if (ce) {
        rc = ce->handler(args, argc, ret);
        if (!be_server_call_info_annotated()) {
            be_server_call_info_set(ce->name, ce->name, rc,
                                    ret->kind == BE_VAL_U32
                                        ? (int32_t)ret->v.u32
                                        : 0);
        }
        return rc;
    }

    /* 4. T02-only mock dispatcher (inactive unless BE_SERVER_TEST_DISPATCH) */
    {
        const char *mock_name = NULL;
        rc = t02_test_call(fn_id, args, argc, ret, &mock_name);
        if (rc != BE_ERR_UNKNOWN_FN) {
            /* The generated dispatcher annotates "unknown" first; the mock
             * dispatcher knows the real name, so overwrite unconditionally. */
            be_server_call_info_set(mock_name, mock_name, rc,
                                    ret->kind == BE_VAL_U32
                                        ? (int32_t)ret->v.u32
                                        : 0);
            return rc;
        }
    }

    if (!be_server_call_info_annotated()) {
        be_server_call_info_set(name, NULL, BE_ERR_UNKNOWN_FN, 0);
    }
    return BE_ERR_UNKNOWN_FN;
}
