/*
 * tests/mock/mock_cb_lib.c -- T04: tiny x86_64 "browser engine" used by the
 * callbacks suite.
 *
 * It exports the small core set be-server needs plus a handful of real
 * callback-accepting API names (from common/api.json).  Each function invokes
 * its callback synchronously (or from a worker thread for the explicit
 * worker-thread case), which is exactly what the libffi closures must bridge.
 *
 * Special playerId values used by the tests:
 *   browser_engine_media_set_msg_callback:
 *      -2        invoke the callback from a new pthread (worker-thread path)
 *      <= -10000 invoke abs(id) times (high-frequency path)
 *      other     one callback with deterministic arguments ("msg:hello")
 *   browser_engine_media_set_buf_callback:
 *      the callback's returned string is compared with "buf-ok"; the u32
 *      return is 0x600D on a match and 0x0BAD on a mismatch/NULL.
 */

#define _GNU_SOURCE 1

#include <pthread.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef void (*msg_cb_t)(int32_t, int32_t, int32_t, int32_t, const char *);
typedef void (*buf_cb_t)(int32_t, uint32_t, int32_t);
typedef const char *(*buf_ret_cb_t)(int32_t, uint32_t, int32_t);
typedef void (*update_cb_t)(int32_t, uint32_t, int32_t, int32_t);
typedef void (*str_cb_t)(const char *);
typedef void (*i32_cb_t)(int32_t);
typedef void (*cmderr_cb_t)(const char *, bool, int32_t);

uint32_t browser_engine_global_init(void *log_cb, void *event_cb,
                                    const char *cmdline) {
    (void)log_cb;
    (void)event_cb;
    (void)cmdline;
    return 0u;
}

const char *browser_engine_get_version(void) { return "mock-cb-1.0"; }

char *browser_engine_get_param_by_id(int32_t id, int32_t *out) {
    char *s = (char *)malloc(16);
    if (out) *out = 0;
    if (!s) return NULL;
    strcpy(s, id == 0 ? "{}" : "{\"mock\":1}");
    return s;
}

uint32_t browser_engine_set_config(uint32_t key, const char *value) {
    extern volatile int mock_async_msg_ok;
    extern volatile int mock_async_buf_ok;
    extern volatile int mock_async_upd_ok;
    (void)value;
    switch (key) {
    case 0x1234u: return mock_async_msg_ok ? 1u : 0u;
    case 0x5678u: return mock_async_buf_ok ? 2u : 0u;
    case 0x9ABCu: return mock_async_upd_ok ? 3u : 0u;
    default: break;
    }
    if (key == 0xFFFFFFFFu) return 0xDEADu;
    return 0u;
}

volatile int mock_async_msg_ok;
volatile int mock_async_buf_ok;
volatile int mock_async_upd_ok;

static void *async_msg(void *arg) {
    msg_cb_t cb = (msg_cb_t)arg;
    usleep(100000);
    cb(11, 22, 33, 44, "async-msg");
    mock_async_msg_ok = 1;
    return NULL;
}

static void *async_msg_now(void *arg) {
    msg_cb_t cb = (msg_cb_t)arg;
    cb(11, 22, 33, 44, "async-msg");
    mock_async_msg_ok = 1;
    return NULL;
}

static void *async_buf(void *arg) {
    buf_ret_cb_t cb = (buf_ret_cb_t)arg;
    const char *got;
    usleep(100000);
    got = cb(7, 9u, -2);
    if (got && strcmp(got, "buf-ok") == 0) mock_async_buf_ok = 1;
    return NULL;
}

static void *async_upd(void *arg) {
    update_cb_t cb = (update_cb_t)arg;
    usleep(100000);
    cb(55, 9u, 8, 7);
    mock_async_upd_ok = 1;
    return NULL;
}

static void spawn_detached(void *(*fn)(void *), void *arg) {
    pthread_t t;
    if (pthread_create(&t, NULL, fn, arg) == 0) pthread_detach(t);
}

static void *worker_msg(void *arg) {
    msg_cb_t cb = (msg_cb_t)arg;
    cb(77, 78, 79, 80, "from-worker");
    return NULL;
}

uint32_t browser_engine_media_set_msg_callback(int32_t player_id,
                                               msg_cb_t cb) {
    if (!cb) return 0xBAD0u;
    if (player_id == -4) {
        spawn_detached(async_msg_now, (void *)cb);
        return 0u;
    }
    if (player_id == -3) {
        spawn_detached(async_msg, (void *)cb);
        return 0u;
    }
    if (player_id == -2) {
        pthread_t t;
        if (pthread_create(&t, NULL, worker_msg, (void *)cb) != 0)
            return 0xBAD2u;
        pthread_join(t, NULL);
        return 0u;
    }
    if (player_id <= -10000) {
        int32_t n = -player_id;
        int32_t i;
        for (i = 0; i < n; i++) cb(i, 42, 7, -1, "spam");
        return 0u;
    }
    cb(player_id, 42, 7, -1, "msg:hello");
    return 0u;
}

uint32_t browser_engine_media_set_buf_callback(int32_t player_id,
                                               buf_ret_cb_t cb) {
    const char *expected = "buf-ok";
    const char *got;
    if (!cb) return 0xBAD0u;
    if (player_id == -3) {
        spawn_detached(async_buf, (void *)cb);
        return 0u;
    }
    got = cb(player_id, 2u, 3);
    if (!got) return 0x0BADu;
    return strcmp(got, expected) == 0 ? 0x600Du : 0x0BADu;
}

static void *worker_update(void *arg) {
    update_cb_t cb = (update_cb_t)arg;
    cb(55, 9u, 8, 7);
    return NULL;
}

uint32_t browser_engine_media_set_update_callback(int32_t player_id,
                                                  update_cb_t cb) {
    pthread_t t;
    (void)player_id;
    if (!cb) return 0xBAD0u;
    if (player_id == -3) {
        spawn_detached(async_upd, (void *)cb);
        return 0u;
    }
    if (pthread_create(&t, NULL, worker_update, (void *)cb) != 0)
        return 0xBAD2u;
    pthread_join(t, NULL);
    return 0u;
}

uint32_t browser_engine_set_task_callback(bool on, str_cb_t start_cb,
                                          str_cb_t progress_cb,
                                          str_cb_t end_cb, i32_cb_t change_cb,
                                          cmderr_cb_t error_cb) {
    (void)on;
    if (start_cb) start_cb("task-start");
    if (progress_cb) progress_cb("progress-42");
    if (end_cb) end_cb("task-end");
    if (change_cb) change_cb(5);
    if (error_cb) error_cb("task-error", true, -3);
    return 0u;
}
