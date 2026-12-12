/*
 * proxy/reader.c -- the proxy reader thread and the reentrant nested pump.
 *
 * Owner: T01.
 *
 * One reader thread per connection.  It owns the receive side: it reads
 * exactly one 28-byte be_msg_header plus payload_len bytes, validates the
 * header, traces the frame and dispatches it:
 *
 *   RESPONSE         -> wake the waiting be_client_call() (pending table)
 *   CALLBACK         -> be_callbacks_handle_message() (T04 strong / T01 weak);
 *                       a BE_CALLBACK_REPLY result is framed as
 *                       CALLBACK_RESULT (u64 token + i32 status + one value)
 *   ERROR            -> fail every pending request, close the connection
 *   CALLBACK_RESULT  -> unexpected on the proxy side; ignored
 *
 * The reader never closes the fd (connect()/close() own it) so a closed fd
 * number can never be reused underneath an in-flight read.
 *
 * Reentrancy: a JS callback may call browser_engine_* again from this thread.
 * be_client_call() then cannot wait on the condvar (nobody else would read the
 * socket), so it calls be_proxy_rt_pump(), which reads and dispatches frames on
 * this same thread until its own response arrives.  Because the outer reader
 * is suspended inside the callback, there is exactly one reader at any time.
 */

#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/callbacks.h"
#include "proxy/runtime.h"

/* implemented in runtime.c */
int be_proxy_rt_fd(be_client *c);
int be_proxy_rt_reader_should_stop(be_client *c);
void be_proxy_rt_reader_exit(be_client *c, int32_t status);
int be_proxy_rt_dispatch(be_client *c, const be_msg_header *h, uint8_t *payload,
                         uint32_t len);
int be_proxy_rt_send_frame(be_client *c, uint32_t type, uint32_t flags,
                           uint64_t request_id, uint32_t fn_id,
                           const void *payload, uint32_t len);
int be_proxy_rt_pending_done(be_client *c, uint64_t request_id);
int be_proxy_rt_note_version_mismatch(be_client *c);

/* 1 MiB for one encoded callback result (the only result-returning callback
 * in the real API is browserEnginePlayerBufCallback, which returns a string). */
#define BE_CB_REPLY_CAP (1024u * 1024u)

/* ------------------------------------------------------------------ */
/* small local helpers                                                 */
/* ------------------------------------------------------------------ */

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p) {
    return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

static void wr_le64(uint8_t *p, uint64_t v) {
    wr_le32(p, (uint32_t)(v & 0xffffffffu));
    wr_le32(p + 4, (uint32_t)(v >> 32));
}

static void deadline_from_now(uint32_t ms, struct timespec *ts) {
    clock_gettime(CLOCK_MONOTONIC, ts);
    ts->tv_sec += (time_t)(ms / 1000u);
    ts->tv_nsec += (long)(ms % 1000u) * 1000000L;
    if (ts->tv_nsec >= 1000000000L) {
        ts->tv_sec += 1;
        ts->tv_nsec -= 1000000000L;
    }
}

static int32_t ms_left(const struct timespec *deadline) {
    struct timespec now;
    clock_gettime(CLOCK_MONOTONIC, &now);
    int64_t d = ((int64_t)deadline->tv_sec - (int64_t)now.tv_sec) * 1000 +
                ((int64_t)deadline->tv_nsec - (int64_t)now.tv_nsec) / 1000000;
    if (d <= 0) return 0;
    if (d > (int64_t)UINT32_MAX) return (int32_t)UINT32_MAX;
    return (int32_t)d;
}

/* Read exactly n bytes.  0 = ok, BE_ERR_DISCONNECTED = EOF (clean at a frame
 * boundary or mid-frame), BE_ERR_IO = hard error. */
static int32_t read_exact(int fd, uint8_t *buf, size_t n) {
    size_t off = 0;
    while (off < n) {
        ssize_t r = read(fd, buf + off, n - off);
        if (r < 0) {
            if (errno == EINTR) continue;
            return BE_ERR_IO;
        }
        if (r == 0) return BE_ERR_DISCONNECTED;
        off += (size_t)r;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* outbound control messages                                           */
/* ------------------------------------------------------------------ */

static void send_error_frame(be_client *c, uint64_t request_id, uint32_t fn_id,
                             int32_t status, const char *detail) {
    size_t dlen = detail ? strlen(detail) : 0;
    if (dlen > 4096u) dlen = 4096u;
    uint32_t total = (uint32_t)(4u + dlen);
    uint8_t *buf = (uint8_t *)malloc(total ? total : 1u);
    if (!buf) return;
    wr_le32(buf, (uint32_t)status);
    if (dlen) memcpy(buf + 4, detail, dlen);
    (void)be_proxy_rt_send_frame(c, BE_MSG_ERROR, 0, request_id, fn_id, buf, total);
    free(buf);
}

/* Compose CALLBACK_RESULT (u64 token, i32 status, one result value) and send
 * it.  `reply` holds exactly one encoded be_value written by T04's
 * handle_message(); when it is empty a BE_VAL_VOID value is substituted. */
static void send_callback_result(be_client *c, uint64_t token,
                                 uint32_t request_id, const be_writer *reply) {
    if (!reply || reply->err != 0) {
        send_error_frame(c, request_id, (uint32_t)(token & 0xffffffffu),
                         reply ? reply->err : BE_ERR_CALLBACK,
                         "callback result encode failed");
        return;
    }
    uint32_t vlen = (uint32_t)reply->len;
    uint32_t total = 12u + (vlen ? vlen : 12u);
    uint8_t *buf = (uint8_t *)malloc(total);
    if (!buf) return;
    wr_le64(buf, token);
    wr_le32(buf + 8, 0);
    if (vlen) {
        memcpy(buf + 12, reply->buf, vlen);
    } else {
        memset(buf + 12, 0, 12); /* kind=VOID, flags=0, reserved=0, count=0, len=0 */
    }
    int rc = be_proxy_rt_send_frame(c, BE_MSG_CALLBACK_RESULT, 0, request_id,
                                    (uint32_t)(token & 0xffffffffu), buf, total);
    if (rc == 0) {
        BE_TRACE_WIRE(BE_TRACE_LAYER_PROXY_WIRE, 1, BE_MSG_CALLBACK_RESULT, request_id,
                      (uint32_t)(token & 0xffffffffu), token, 0, total);
    }
    free(buf);
}

/* ------------------------------------------------------------------ */
/* one frame: read, validate, trace, dispatch                          */
/* ------------------------------------------------------------------ */

/* Returns 1 when a frame was handled, 0 on EOF/EOF-like disconnect and a
 * negative BE_ERR_* on a fatal protocol/IO error (the caller closes). */
static int read_one(be_client *c, uint8_t *cb_reply, size_t cb_cap) {
    int fd = be_proxy_rt_fd(c);
    if (fd < 0) return 0;

    uint8_t raw[BE_HEADER_SIZE];
    int32_t rc = read_exact(fd, raw, sizeof(raw));
    if (rc != 0) return rc == BE_ERR_DISCONNECTED ? 0 : rc;

    be_msg_header h;
    memset(&h, 0, sizeof(h));
    memcpy(&h, raw, sizeof(h)); /* packed little-endian header == wire bytes */

    int version_mismatch = 0;
    rc = be_header_validate(&h, &version_mismatch);
    if (rc != 0) {
        /* Bad magic / bad type / version above max / oversized length: report
         * and stop instead of allocating or looping.  Fail the pending callers
         * with the precise status *before* the best-effort ERROR frame (whose
         * send may fail and mark the connection dead). */
        be_proxy_rt_reader_exit(c, rc);
        send_error_frame(c, h.request_id, h.fn_id, rc,
                         rc == BE_ERR_BAD_MAGIC   ? "bad magic"
                         : rc == BE_ERR_VERSION   ? "unsupported version"
                         : rc == BE_ERR_MSG_TOO_LARGE ? "payload too large"
                                                    : "invalid header");
        return rc;
    }
    if (version_mismatch) {
        /* Warning only (INTERFACES.md 3.5): keep serving.  Log once per
         * connection instead of once per frame. */
        if (be_proxy_rt_note_version_mismatch(c))
            fprintf(stderr,
                    "be-proxy: peer protocol version %u differs from %u "
                    "(continuing)\n",
                    (unsigned)h.version, (unsigned)BE_PROTOCOL_VERSION);
    }

    uint8_t *payload = NULL;
    if (h.payload_len != 0) {
        /* payload_len <= BE_MAX_MESSAGE is guaranteed by be_header_validate. */
        payload = (uint8_t *)malloc(h.payload_len);
        if (!payload) return BE_ERR_INTERNAL;
        rc = read_exact(fd, payload, h.payload_len);
        if (rc != 0) {
            free(payload);
            return rc == BE_ERR_DISCONNECTED ? 0 : rc;
        }
    }

    uint64_t token = 0;
    if ((h.type == BE_MSG_CALLBACK || h.type == BE_MSG_CALLBACK_RESULT) &&
        payload && h.payload_len >= 8)
        token = rd_le64(payload);

    BE_TRACE_WIRE(BE_TRACE_LAYER_PROXY_WIRE, 0, h.type, h.request_id, h.fn_id, token,
                  h.flags, h.payload_len);

    switch (h.type) {
    case BE_MSG_RESPONSE:
        /* Ownership of payload moves into the pending table. */
        (void)be_proxy_rt_dispatch(c, &h, payload, h.payload_len);
        return 1;

    case BE_MSG_CALLBACK: {
        be_writer w;
        be_writer_init(&w, cb_reply, cb_reply ? cb_cap : 0);
        int hrc = be_callbacks_handle_message(&h, payload ? payload : (const uint8_t *)"",
                                              h.payload_len, &w);
        if (hrc == BE_CALLBACK_REPLY) {
            BE_TRACE_CALLBACK(BE_TRACE_LAYER_PROXY_C, 0, token, NULL, 0, BE_OK);
            send_callback_result(c, token, h.request_id, &w);
        } else if (hrc < 0) {
            BE_TRACE_CALLBACK(BE_TRACE_LAYER_PROXY_C, 0, token, NULL, 0, hrc);
            send_error_frame(c, h.request_id, h.fn_id, hrc, "callback dispatch failed");
        }
        free(payload);
        return 1;
    }

    case BE_MSG_CALLBACK_RESULT:
        /* The proxy is the callee for callbacks; a stray result is a peer bug.
         * Drop it rather than killing a healthy connection. */
        free(payload);
        return 1;

    case BE_MSG_ERROR: {
        int32_t status = BE_ERR_PROTOCOL;
        const char *detail = "";
        uint32_t dlen = 0;
        if (payload && h.payload_len >= 4) {
            status = (int32_t)rd_le32(payload);
            detail = (const char *)(payload + 4);
            dlen = h.payload_len - 4u;
        }
        if (dlen > 200u) dlen = 200u;
        fprintf(stderr, "be-proxy: peer ERROR status=%d (%s)%.*s%.*s\n", (int)status,
                be_status_name(status), (int)(dlen ? 1 : 0), dlen ? " " : "",
                (int)dlen, detail);
        free(payload);
        /* ERROR is transport-level: fail everything and close. */
        be_proxy_rt_reader_exit(c, status);
        return status < 0 ? status : BE_ERR_PROTOCOL;
    }

    default:
        /* Unknown type: ignore (forward compatibility). */
        free(payload);
        return 1;
    }
}

/* ------------------------------------------------------------------ */
/* reader thread                                                       */
/* ------------------------------------------------------------------ */

void *be_proxy_rt_reader_main(void *arg) {
    be_client *c = (be_client *)arg;
    uint8_t *cb_reply = (uint8_t *)malloc(BE_CB_REPLY_CAP);
    int32_t fatal = BE_ERR_DISCONNECTED;

    be_callbacks_mark_reader_thread(1);
    for (;;) {
        if (be_proxy_rt_reader_should_stop(c)) break;
        int rc = read_one(c, cb_reply, BE_CB_REPLY_CAP);
        if (rc <= 0) {
            /* Keep the precise protocol error (BAD_MAGIC/VERSION/TOO_LARGE/IO)
             * instead of flattening everything to DISCONNECTED. */
            if (rc < 0) fatal = rc;
            break;
        }
    }
    be_callbacks_mark_reader_thread(0);
    free(cb_reply);

    /* Wake every waiter with a definite error: never leave a caller hanging. */
    be_proxy_rt_reader_exit(c, fatal);
    return NULL;
}

/* ------------------------------------------------------------------ */
/* nested pump (reentrant call from a JS callback on this thread)       */
/* ------------------------------------------------------------------ */

/* Returns 1 when the request is complete, 0 on timeout, negative on a fatal
 * error (all pending requests have been failed). */
int be_proxy_rt_pump(be_client *c, uint64_t request_id, uint32_t timeout_ms) {
    struct timespec deadline;
    uint8_t *cb_reply = NULL;
    int result = 0;

    deadline_from_now(timeout_ms, &deadline);
    for (;;) {
        if (be_proxy_rt_pending_done(c, request_id)) {
            result = 1;
            break;
        }
        int fd = be_proxy_rt_fd(c);
        if (fd < 0) {
            result = BE_ERR_DISCONNECTED;
            break;
        }
        int32_t left = ms_left(&deadline);
        if (left <= 0) {
            result = 0;
            break;
        }
        struct pollfd pfd;
        pfd.fd = fd;
        pfd.events = POLLIN;
        pfd.revents = 0;
        int pr = poll(&pfd, 1, left);
        if (pr < 0) {
            if (errno == EINTR) continue;
            result = BE_ERR_IO;
            break;
        }
        if (pr == 0) {
            result = 0;
            break;
        }
        if (!cb_reply) cb_reply = (uint8_t *)malloc(BE_CB_REPLY_CAP);
        int rc = read_one(c, cb_reply, BE_CB_REPLY_CAP);
        if (rc <= 0) {
            result = rc == 0 ? BE_ERR_DISCONNECTED : rc;
            break;
        }
    }

    free(cb_reply);
    if (result < 0) be_proxy_rt_reader_exit(c, result);
    return result;
}
