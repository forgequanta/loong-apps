/*
 * PoC: x86_64 side of the libbrowserengine RPC bridge.
 *
 * This program is cross-compiled with Zig for x86_64-linux-gnu.2.28 and
 * executed through LATX (binfmt_misc) on loong64.  It loads the real
 * x86_64 libbrowserengine.so, initializes it, and exposes a tiny Unix
 * socket protocol used by the loong64 proxy library.
 *
 * Only browser_engine_get_version and browser_engine_get_param_by_id are
 * implemented.  The real bridge must cover all symbols listed in
 * api-spec.jsonl.
 */
#define _GNU_SOURCE
#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <dlfcn.h>
#include <sys/socket.h>
#include <sys/un.h>

#define OP_GET_VERSION 1
#define OP_GET_PARAM   2

static void log_cb(uint32_t level, const char *msg) {
    fprintf(stderr, "[be-server] log %u: %s\n", level, msg ? msg : "<null>");
}

static void event_cb(int32_t type, const char *msg, int32_t code) {
    fprintf(stderr, "[be-server] event %d/%d: %s\n", type, code,
            msg ? msg : "<null>");
}

static int read_full(int fd, void *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = read(fd, (char *)buf + off, len - off);
        if (n <= 0)
            return -1;
        off += (size_t)n;
    }
    return 0;
}

static int write_full(int fd, const void *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, (const char *)buf + off, len - off);
        if (n <= 0)
            return -1;
        off += (size_t)n;
    }
    return 0;
}

struct response {
    int32_t status;
    int32_t out;
    uint32_t len;
};

int main(int argc, char **argv) {
    const char *sock_path = argc > 1 ? argv[1] : "/tmp/be-proxy.sock";
    const char *lib_path = argc > 2 ? argv[2] : getenv("BE_LIB_PATH");
    if (!lib_path)
        lib_path = "libbrowserengine.so";
    const char *cmdline = argc > 3 ? argv[3] : getenv("BE_CLIENT_CMDLINE");
    if (!cmdline)
        cmdline = "baidunetdisk|--no-sandbox";

    signal(SIGPIPE, SIG_IGN);

    void *lib = dlopen(lib_path, RTLD_NOW | RTLD_GLOBAL);
    if (!lib) {
        fprintf(stderr, "[be-server] dlopen(%s): %s\n", lib_path, dlerror());
        return 1;
    }

    const char *(*get_version)(void) =
        (const char *(*)(void))dlsym(lib, "browser_engine_get_version");
    uint32_t (*global_init)(void *, void *, const char *) =
        (uint32_t (*)(void *, void *, const char *))dlsym(
            lib, "browser_engine_global_init");
    char *(*get_param)(int32_t, int32_t *) =
        (char *(*)(int32_t, int32_t *))dlsym(
            lib, "browser_engine_get_param_by_id");

    if (!get_version || !global_init || !get_param) {
        fprintf(stderr, "[be-server] missing symbols\n");
        return 1;
    }

    fprintf(stderr, "[be-server] library version: %s\n", get_version());
    uint32_t ret = global_init((void *)log_cb, (void *)event_cb, cmdline);
    fprintf(stderr, "[be-server] global_init: %u\n", ret);
    if (ret != 0)
        return 1;

    unlink(sock_path);
    int listen_fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd < 0) {
        perror("socket");
        return 1;
    }

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, sock_path, sizeof(addr.sun_path) - 1);

    if (bind(listen_fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        return 1;
    }
    if (listen(listen_fd, 16) < 0) {
        perror("listen");
        return 1;
    }

    fprintf(stderr, "[be-server] listening on %s\n", sock_path);
    for (;;) {
        int client = accept(listen_fd, NULL, NULL);
        if (client < 0) {
            if (errno == EINTR)
                continue;
            perror("accept");
            break;
        }
        fprintf(stderr, "[be-server] client connected\n");

        for (;;) {
            int32_t req[2];
            if (read_full(client, req, sizeof(req)) < 0)
                break;

            struct response resp;
            memset(&resp, 0, sizeof(resp));

            if (req[0] == OP_GET_VERSION) {
                const char *v = get_version();
                resp.status = 0;
                resp.len = (uint32_t)strlen(v);
                if (write_full(client, &resp, sizeof(resp)) < 0)
                    break;
                if (resp.len && write_full(client, v, resp.len) < 0)
                    break;
            } else if (req[0] == OP_GET_PARAM) {
                int32_t out = 0;
                char *value = get_param(req[1], &out);
                resp.status = 0;
                resp.out = out;
                resp.len = value ? (uint32_t)strlen(value) : 0;
                if (write_full(client, &resp, sizeof(resp)) < 0) {
                    free(value);
                    break;
                }
                if (resp.len && write_full(client, value, resp.len) < 0) {
                    free(value);
                    break;
                }
                free(value);
                fprintf(stderr, "[be-server] get_param(%d) out=%d len=%u\n",
                        req[1], out, resp.len);
            } else {
                resp.status = -1;
                if (write_full(client, &resp, sizeof(resp)) < 0)
                    break;
            }
        }

        close(client);
        fprintf(stderr, "[be-server] client disconnected\n");
    }

    return 0;
}
