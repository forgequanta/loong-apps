/*
 * tests/unit/server_runtime/probe_gtk_t02.c -- T02 evidence probe (not a test).
 *
 * Manual investigation for task item 6 (GTK/GLib event loop) and item 7
 * (DB/crypto).  Built and run by docs/rpc-bridge/notes/T02.md commands; the
 * automated suite does not depend on it because a file dialog needs a human
 * or a window manager.
 *
 * modes:
 *   media   global_init + create a local video player, register the update /
 *           message callbacks, wait 3 s, report callback counts and threads.
 *   dialog  global_init + browser_engine_choose_win_local_files(0, ...).
 *           Run it under Xvfb and cancel the dialog with xdotool to prove the
 *           call path completes without the server owning a g_main_loop.
 */

#define _GNU_SOURCE 1

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

typedef void (*log_cb_t)(uint32_t, const char *);
typedef void (*event_cb_t)(int32_t, const char *, int32_t);
typedef void (*update_cb_t)(int32_t, uint32_t, int32_t, int32_t);
typedef void (*message_cb_t)(int32_t, int32_t, int32_t, int32_t, const char *);

static volatile int g_updates;
static volatile int g_messages;

static void on_log(uint32_t level, const char *msg) {
    fprintf(stderr, "[probe] log %u: %s\n", (unsigned)level, msg ? msg : "");
}
static void on_event(int32_t type, const char *msg, int32_t code) {
    fprintf(stderr, "[probe] event %d/%d: %s\n", (int)type, (int)code,
            msg ? msg : "");
}
static void on_update(int32_t id, uint32_t what, int32_t a, int32_t b) {
    (void)id;
    (void)what;
    (void)a;
    (void)b;
    g_updates++;
}
static void on_message(int32_t id, int32_t a, int32_t b, int32_t c,
                       const char *msg) {
    (void)id;
    (void)a;
    (void)b;
    (void)c;
    (void)msg;
    g_messages++;
}

static int count_threads(void) {
    FILE *fp = fopen("/proc/self/status", "r");
    char line[256];
    int n = -1;
    if (!fp) return -1;
    while (fgets(line, sizeof(line), fp)) {
        if (!strncmp(line, "Threads:", 8)) {
            n = atoi(line + 8);
            break;
        }
    }
    fclose(fp);
    return n;
}

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "media";
    void *h;
    uint32_t (*global_init)(void *, void *, const char *) = NULL;
    uint32_t (*create_player)(int32_t *) = NULL;
    uint32_t (*create_video)(int32_t *) = NULL;
    uint32_t (*set_param)(int32_t, const char *) = NULL;
    uint32_t (*control)(int32_t, uint32_t) = NULL;
    uint32_t (*set_update)(int32_t, update_cb_t) = NULL;
    uint32_t (*set_message)(int32_t, message_cb_t) = NULL;
    uint32_t (*destroy_all)(void) = NULL;
    char *(*choose_files)(int64_t, const char *, int32_t *) = NULL;
    uint32_t r;
    int32_t player = 0;

    if (argc < 3) {
        fprintf(stderr, "usage: %s MODE /path/to/libbrowserengine.so\n", argv[0]);
        return 2;
    }
    h = dlopen(argv[2], RTLD_NOW | RTLD_GLOBAL);
    if (!h) {
        fprintf(stderr, "dlopen: %s\n", dlerror());
        return 1;
    }
    *(void **)(&global_init) = dlsym(h, "browser_engine_global_init");
    *(void **)(&create_player) =
        dlsym(h, "browser_engine_media_create_local_video_player");
    *(void **)(&create_video) = dlsym(h, "browser_engine_media_create_video_player");
    *(void **)(&set_param) = dlsym(h, "browser_engine_media_set_param");
    *(void **)(&control) = dlsym(h, "browser_engine_media_control");
    *(void **)(&set_update) = dlsym(h, "browser_engine_media_set_update_callback");
    *(void **)(&set_message) =
        dlsym(h, "browser_engine_media_set_msg_callback");
    *(void **)(&destroy_all) = dlsym(h, "browser_engine_media_destroy_all");
    *(void **)(&choose_files) =
        dlsym(h, "browser_engine_choose_win_local_files");
    if (!global_init) {
        fprintf(stderr, "missing global_init\n");
        return 1;
    }
    printf("threads before init: %d\n", count_threads());
    r = global_init((void *)on_log, (void *)on_event,
                    "baidunetdisk|--no-sandbox");
    printf("global_init=%u threads=%d\n", (unsigned)r, count_threads());
    fflush(stdout);
    if (r != 0) return 1;

    if (!strcmp(mode, "media") || !strcmp(mode, "media2")) {
        if (!strcmp(mode, "media2")) create_player = create_video;
        if (!create_player) {
            printf("no media_create_local_video_player\n");
            return 1;
        }
        r = create_player(&player);
        printf("create_local_video_player ret=%u id=%d threads=%d\n", (unsigned)r,
               (int)player, count_threads());
        if (set_update) {
            uint32_t x = set_update(player, on_update);
            printf("set_update_callback ret=%u\n", (unsigned)x);
        }
        if (set_message) {
            uint32_t x = set_message(player, on_message);
            printf("set_msg_callback ret=%u\n", (unsigned)x);
        }
        if (!strcmp(mode, "media2")) {
            if (set_param) {
                uint32_t x = set_param(player, "{}");
                printf("set_param ret=%u\n", (unsigned)x);
            }
            if (control) {
                uint32_t x = control(player, 1u);
                printf("control(play) ret=%u\n", (unsigned)x);
            }
        }
        fflush(stdout);
        sleep(3);
        printf("after 3s: updates=%d messages=%d threads=%d\n", g_updates,
               g_messages, count_threads());
        if (destroy_all) printf("destroy_all=%u\n", (unsigned)destroy_all());
        fflush(stdout);
        _exit(0); /* library static destructors fault under LATX */
    }

    if (!strcmp(mode, "dialog")) {
        int32_t out = 0;
        char *s;
        if (!choose_files) {
            printf("no choose_win_local_files\n");
            return 1;
        }
        printf("calling choose_win_local_files(hwnd=0) ...\n");
        fflush(stdout);
        s = choose_files(0, argc > 3 ? argv[3] : "", &out);
        printf("choose returned: out=%d value=%s\n", (int)out, s ? s : "(null)");
        free(s);
        fflush(stdout);
        _exit(0); /* library static destructors fault under LATX */
    }

    fprintf(stderr, "unknown mode %s\n", mode);
    return 2;
}
