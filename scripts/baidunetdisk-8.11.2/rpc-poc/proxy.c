/*
 * PoC: loong64 side of the libbrowserengine RPC bridge.
 *
 * This shared object is loaded by koffi in the native loong64 Electron.
 * It exports the same symbols as the real libbrowserengine.so and forwards
 * the calls to the x86_64 server over a Unix domain socket.
 *
 * Only two symbols are implemented here.  In the real bridge, all symbols
 * in api-spec.jsonl must be generated from the same argument type table.
 */
#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/un.h>

#define OP_GET_VERSION 1
#define OP_GET_PARAM   2

static int server_fd = -1;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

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

static int ensure_connected(void) {
    if (server_fd >= 0)
        return 0;

    const char *path = getenv("BE_PROXY_SOCK");
    if (!path)
        path = "/tmp/be-proxy.sock";

    int fd = socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd < 0)
        return -1;

    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        close(fd);
        return -1;
    }

    server_fd = fd;
    return 0;
}

static char *rpc_call(int32_t op, int32_t arg, int32_t *out) {
    char *result = NULL;
    pthread_mutex_lock(&lock);

    if (ensure_connected() < 0)
        goto done;

    int32_t req[2] = {op, arg};
    if (write_full(server_fd, req, sizeof(req)) < 0)
        goto drop;

    struct response {
        int32_t status;
        int32_t out;
        uint32_t len;
    } resp;

    if (read_full(server_fd, &resp, sizeof(resp)) < 0)
        goto drop;

    if (resp.status != 0) {
        result = NULL;
        goto done;
    }

    if (out)
        *out = resp.out;

    if (resp.len > 0) {
        result = (char *)malloc((size_t)resp.len + 1);
        if (!result)
            goto done;
        if (read_full(server_fd, result, resp.len) < 0) {
            free(result);
            result = NULL;
            goto drop;
        }
        result[resp.len] = '\0';
    }

done:
    pthread_mutex_unlock(&lock);
    return result;

drop:
    close(server_fd);
    server_fd = -1;
    pthread_mutex_unlock(&lock);
    return NULL;
}

/* Same signature as the real library.  The returned string is allocated
 * with the client libc; koffi's FreeStr disposable will call free() on it. */
char *browser_engine_get_param_by_id(int32_t id, int32_t *out) {
    return rpc_call(OP_GET_PARAM, id, out);
}

/* The real function returns a plain string (not FreeStr).  Cache it so the
 * caller can use it without ownership concerns. */
const char *browser_engine_get_version(void) {
    static char cached[64];
    static int have_cache = 0;

    pthread_mutex_lock(&lock);
    if (have_cache) {
        pthread_mutex_unlock(&lock);
        return cached;
    }
    pthread_mutex_unlock(&lock);

    int32_t out = 0;
    char *value = rpc_call(OP_GET_VERSION, 0, &out);
    if (!value)
        return "";

    pthread_mutex_lock(&lock);
    strncpy(cached, value, sizeof(cached) - 1);
    cached[sizeof(cached) - 1] = '\0';
    have_cache = 1;
    pthread_mutex_unlock(&lock);

    free(value);
    return cached;
}
