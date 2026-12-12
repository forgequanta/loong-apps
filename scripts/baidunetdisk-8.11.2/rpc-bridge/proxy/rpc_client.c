/*
 * proxy/rpc_client.c -- generic call entry point for the loong64 proxy.
 *
 * Owner: T01.  Headers: proxy/runtime.h (public), common/values.h (codec).
 *
 * be_client_call*() is the only entry generated wrappers (T03) and special
 * handlers (T06/G1..G7) need:
 *
 *   REQUEST   u32 argc + argc values (inout args carry their initial value and
 *             BE_VAL_F_INOUT; callback args are BE_VAL_U64 tokens)
 *   RESPONSE  i32 status + return value + one value per inout arg, in argument
 *             order (INTERFACES.md 3.2 / 4.3)
 *
 * Decoded strings/arrays are copied and flagged BE_VAL_F_OWNED so the caller
 * can hand them to koffi (FreeStr) or release them with be_value_release().
 * A decoded STRING/FREE_STR is NUL-terminated beyond its declared length, so
 * be_adapter_take_free_str()'s malloc contract is satisfied while the wire
 * value stays binary-safe.
 *
 * Control calls:
 *   HANDSHAKE         dedicated payload layout from common/protocol.h
 *   PING              response payload starts with i32 status
 *   CALLBACK_RELEASE  fire-and-forget (BE_FLAG_NO_REPLY), never blocks
 */

#define _GNU_SOURCE
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "common/protocol.h"
#include "common/values.h"
#include "proxy/runtime.h"

/* ------------------------------------------------------------------ */
/* T01 internals implemented in runtime.c                              */
/* ------------------------------------------------------------------ */

int be_proxy_rt_transact(be_client *c, uint32_t type, uint32_t flags,
                         uint32_t fn_id, const void *payload, uint32_t len,
                         uint32_t timeout_ms, uint8_t **out_payload,
                         uint32_t *out_len, uint32_t *out_header_flags,
                         uint64_t *out_request_id);
int be_proxy_rt_ensure_connected(be_client *c);
int be_proxy_rt_fork_child(const be_client *c);
const char *be_proxy_rt_special_name(uint32_t fn_id);

/* ------------------------------------------------------------------ */
/* little-endian helpers                                               */
/* ------------------------------------------------------------------ */

static uint32_t rd_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static void wr_le32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

/* ------------------------------------------------------------------ */
/* request encoding                                                    */
/* ------------------------------------------------------------------ */

/* Encode "u32 argc + argc values" into a fresh malloc'd buffer.  The buffer
 * grows geometrically; a payload that cannot fit in BE_MAX_MESSAGE is
 * rejected locally (BE_ERR_MSG_TOO_LARGE) without touching the socket. */
static int encode_request(const be_value *args, uint32_t argc, uint8_t **out,
                          uint32_t *out_len) {
    size_t cap = 4096;
    uint32_t i;

    *out = NULL;
    *out_len = 0;
    for (;;) {
        uint8_t *buf = (uint8_t *)malloc(cap);
        if (!buf) return BE_ERR_INTERNAL;
        be_writer w;
        be_writer_init(&w, buf, cap);
        int rc = be_writer_u32(&w, argc);
        for (i = 0; rc == 0 && i < argc; i++) rc = be_writer_value(&w, &args[i]);
        if (rc == 0) {
            *out = buf;
            *out_len = (uint32_t)w.len;
            return 0;
        }
        int err = w.err ? w.err : BE_ERR_ENCODE;
        free(buf);
        if (err != BE_ERR_ENCODE) return err;
        if (cap >= BE_MAX_MESSAGE) return BE_ERR_MSG_TOO_LARGE;
        cap *= 2u;
        if (cap > BE_MAX_MESSAGE) cap = BE_MAX_MESSAGE;
    }
}

/* ------------------------------------------------------------------ */
/* response decoding                                                   */
/* ------------------------------------------------------------------ */

/* Copy borrowed decoded storage into malloc'd, NUL-terminated storage and set
 * BE_VAL_F_OWNED (section 4.4: be_client_call decodes own their strings). */
static int value_ownify(be_value *v) {
    if (v->flags & BE_VAL_F_OWNED) return 0;
    switch (v->kind) {
    case BE_VAL_STRING:
    case BE_VAL_FREE_STR: {
        if (!v->v.str) {
            v->len = 0;
            v->flags |= BE_VAL_F_NULL;
            return 0;
        }
        char *p = (char *)malloc((size_t)v->len + 1u);
        if (!p) return BE_ERR_INTERNAL;
        if (v->len) memcpy(p, v->v.str, v->len);
        p[v->len] = '\0';
        v->v.str = p;
        v->flags |= BE_VAL_F_OWNED;
        return 0;
    }
    case BE_VAL_BYTES: {
        if (!v->v.bytes) {
            v->len = 0;
            v->flags |= BE_VAL_F_NULL;
            return 0;
        }
        uint8_t *p = (uint8_t *)malloc(v->len ? v->len : 1u);
        if (!p) return BE_ERR_INTERNAL;
        if (v->len) memcpy(p, v->v.bytes, v->len);
        v->v.bytes = p;
        v->flags |= BE_VAL_F_OWNED;
        return 0;
    }
    case BE_VAL_STRING_ARRAY: {
        /* be_reader_value() without an arena already copies the pointer array
         * and each item and sets BE_VAL_F_OWNED; nothing to do. */
        return 0;
    }
    default:
        return 0;
    }
}

/* Decode a RESPONSE payload into ret and the inout argument slots.
 * Returns 0 with *out_status set (the peer's transport status) or a negative
 * BE_ERR_*.  On a non-zero status the payload carries no values. */
static int decode_response(const uint8_t *payload, uint32_t len, be_value *args,
                           uint32_t argc, be_value *ret, int32_t *out_status) {
    be_reader r;
    be_value rv;
    be_value *inouts = NULL;
    uint32_t i;
    uint32_t n_inout = 0;
    uint32_t k;
    int32_t status = 0;
    int rc = 0;

    *out_status = BE_ERR_DECODE;
    if (!payload && len != 0) return BE_ERR_DECODE;
    be_reader_init(&r, payload, len);
    if (be_reader_i32(&r, &status) != 0) return BE_ERR_DECODE;
    *out_status = status;
    if (status != 0) return 0; /* transport error: no values follow */

    memset(&rv, 0, sizeof(rv));
    if (be_reader_value(&r, &rv) != 0) goto decode_fail;
    if ((rc = value_ownify(&rv)) != 0) goto decode_fail;

    for (i = 0; i < argc; i++)
        if (args && (args[i].flags & BE_VAL_F_INOUT)) n_inout++;
    if (n_inout) {
        inouts = (be_value *)calloc(n_inout, sizeof(*inouts));
        if (!inouts) {
            rc = BE_ERR_INTERNAL;
            goto decode_fail;
        }
    }

    k = 0;
    for (i = 0; i < argc; i++) {
        if (!args || !(args[i].flags & BE_VAL_F_INOUT)) continue;
        be_value *slot = &inouts[k];
        if (be_reader_value(&r, slot) != 0) {
            rc = BE_ERR_DECODE;
            goto decode_fail;
        }
        if ((rc = value_ownify(slot)) != 0) goto decode_fail;
        slot->flags |= BE_VAL_F_INOUT;
        k++;
    }

    /* Everything decoded: publish. */
    if (ret) {
        be_value_release(ret);
        *ret = rv;
        memset(&rv, 0, sizeof(rv));
    } else {
        be_value_release(&rv);
    }
    if (n_inout) {
        k = 0;
        for (i = 0; i < argc; i++) {
            if (!args || !(args[i].flags & BE_VAL_F_INOUT)) continue;
            be_value_release(&args[i]);
            args[i] = inouts[k++];
        }
    }
    free(inouts);
    return 0;

decode_fail:
    be_value_release(&rv);
    if (inouts) {
        for (i = 0; i < n_inout; i++) be_value_release(&inouts[i]);
        free(inouts);
    }
    *out_status = rc ? rc : BE_ERR_DECODE;
    return rc ? rc : BE_ERR_DECODE;
}

/* ------------------------------------------------------------------ */
/* call entry points                                                   */
/* ------------------------------------------------------------------ */

int be_client_call_timeout(be_client *c, uint32_t fn_id, be_value *args,
                           uint32_t argc, be_value *ret, uint32_t timeout_ms) {
    uint8_t *payload = NULL;
    uint8_t *reply = NULL;
    uint32_t payload_len = 0;
    uint32_t reply_len = 0;
    uint32_t header_flags = 0;
    uint64_t request_id = 0;
    int32_t status = 0;
    int rc;

    if (!c) return BE_ERR_NOT_CONNECTED;
    if (argc != 0 && !args) return BE_ERR_BAD_VALUE;

    /* A fork() child (Chromium zygote/renderer, no exec) inherited the socket
     * fd from its parent.  Writing would corrupt the parent's protocol stream
     * and waiting would block until the timeout, so fail before touching
     * anything (also before the lazy connect). */
    if (be_proxy_rt_fork_child(c)) return BE_ERR_NOT_CONNECTED;

    /* One lazy connect attempt per client, so a generated wrapper works even
     * if the host never called be_client_connect(). */
    rc = be_proxy_rt_ensure_connected(c);
    if (rc != 0) return rc;

    rc = encode_request(args, argc, &payload, &payload_len);
    if (rc != 0) return rc;

    rc = be_proxy_rt_transact(c, BE_MSG_REQUEST, 0, fn_id, payload, payload_len,
                              timeout_ms, &reply, &reply_len, &header_flags,
                              &request_id);
    free(payload);
    if (rc != 0) {
        be_trace_call(BE_TRACE_LAYER_PROXY_C, fn_id,
                      be_proxy_rt_special_name(fn_id), args, argc, NULL, rc,
                      request_id);
        return rc;
    }
    if (header_flags & BE_FLAG_VERSION_MISMATCH)
        fprintf(stderr, "be-proxy: version mismatch flag on fn_id=%u (continuing)\n",
                (unsigned)fn_id);

    rc = decode_response(reply, reply_len, args, argc, ret, &status);
    free(reply);
    if (rc != 0) status = rc;

    be_trace_call(BE_TRACE_LAYER_PROXY_C, fn_id, be_proxy_rt_special_name(fn_id), args,
                  argc, ret, status, request_id);
    return status;
}

int be_client_call(be_client *c, uint32_t fn_id, be_value *args, uint32_t argc,
                   be_value *ret) {
    return be_client_call_timeout(c, fn_id, args, argc, ret, 0);
}

/* ------------------------------------------------------------------ */
/* control calls                                                       */
/* ------------------------------------------------------------------ */

static pthread_once_t g_cmdline_once = PTHREAD_ONCE_INIT;
static char g_cmdline[8192];

static void build_cmdline_once(void) {
    const char *env = getenv("BE_CLIENT_CMDLINE");
    if (env && *env) {
        snprintf(g_cmdline, sizeof(g_cmdline), "%s", env);
        return;
    }
    FILE *f = fopen("/proc/self/cmdline", "rb");
    if (!f) return;
    size_t n = fread(g_cmdline, 1, sizeof(g_cmdline) - 2u, f);
    fclose(f);
    size_t i;
    for (i = 0; i < n; i++)
        if (g_cmdline[i] == '\0') g_cmdline[i] = '|';
    if (n && g_cmdline[n - 1] == '|') n--;
    g_cmdline[n] = '\0';
}

static const char *client_cmdline(void) {
    pthread_once(&g_cmdline_once, build_cmdline_once);
    return g_cmdline;
}

int be_client_handshake(be_client *c, const char *app_version,
                        const char *electron_version, char **out_lib_version,
                        int *out_warning) {
    const char *app = app_version ? app_version : "";
    const char *elec = electron_version ? electron_version : "";
    const char *cmd = client_cmdline();
    size_t app_len = strlen(app);
    size_t elec_len = strlen(elec);
    size_t cmd_len = strlen(cmd);
    uint8_t *payload;
    size_t cap;
    be_writer w;
    uint8_t *reply = NULL;
    uint32_t reply_len = 0;
    uint32_t header_flags = 0;
    uint64_t request_id = 0;
    int rc;

    if (out_lib_version) *out_lib_version = NULL;
    if (out_warning) *out_warning = 0;

    cap = 4u + 4u + app_len + 4u + elec_len + 4u + cmd_len + 32u;
    payload = (uint8_t *)malloc(cap);
    if (!payload) return BE_ERR_INTERNAL;
    be_writer_init(&w, payload, cap);
    be_writer_u16(&w, (uint16_t)BE_PROTOCOL_VERSION);
    be_writer_u16(&w, 0);
    be_writer_u32(&w, (uint32_t)app_len);
    be_writer_bytes(&w, app, (uint32_t)app_len);
    be_writer_u32(&w, (uint32_t)elec_len);
    be_writer_bytes(&w, elec, (uint32_t)elec_len);
    be_writer_u32(&w, (uint32_t)cmd_len);
    be_writer_bytes(&w, cmd, (uint32_t)cmd_len);
    if (!be_writer_ok(&w)) {
        free(payload);
        return BE_ERR_ENCODE;
    }

    rc = be_proxy_rt_transact(c, BE_MSG_REQUEST, 0, BE_FN_ID_HANDSHAKE, payload,
                              (uint32_t)w.len, BE_HANDSHAKE_TIMEOUT_MS, &reply,
                              &reply_len, &header_flags, &request_id);
    free(payload);
    if (rc != 0) return rc;

    be_reader r;
    be_reader_init(&r, reply, reply_len);
    uint16_t sver = 0, sflags = 0;
    uint32_t lib_len = 0, pid = 0, smax = 0;
    const char *lib = NULL;
    rc = be_reader_u16(&r, &sver);
    if (rc == 0) rc = be_reader_u16(&r, &sflags);
    if (rc == 0) rc = be_reader_u32(&r, &lib_len);
    if (rc == 0) {
        if (lib_len > be_reader_remaining(&r)) {
            rc = BE_ERR_DECODE;
        } else {
            lib = (const char *)(r.buf + r.off);
            r.off += lib_len;
            rc = 0;
        }
    }
    if (rc == 0) rc = be_reader_u32(&r, &pid);
    if (rc == 0) rc = be_reader_u32(&r, &smax);
    if (rc != 0) {
        free(reply);
        return BE_ERR_DECODE;
    }

    if (out_lib_version) {
        char *copy = (char *)malloc((size_t)lib_len + 1u);
        if (copy) {
            if (lib_len) memcpy(copy, lib, lib_len);
            copy[lib_len] = '\0';
            *out_lib_version = copy;
        }
    }

    int warning = 0;
    if (header_flags & BE_FLAG_VERSION_MISMATCH) warning = 1;
    if (sflags & BE_FLAG_VERSION_MISMATCH) warning = 1;
    if (sver != (uint16_t)BE_PROTOCOL_VERSION) warning = 1;
    if (out_warning) *out_warning = warning;
    if (warning) {
        fprintf(stderr,
                "be-proxy: handshake version mismatch (client %u, server %u, "
                "server max %u) -- continuing\n",
                (unsigned)BE_PROTOCOL_VERSION, (unsigned)sver, (unsigned)smax);
    }
    free(reply);
    (void)pid;
    return 0;
}

int be_client_ping(be_client *c, uint32_t timeout_ms) {
    uint8_t *reply = NULL;
    uint32_t reply_len = 0;
    uint32_t header_flags = 0;
    uint64_t request_id = 0;
    int rc = be_proxy_rt_transact(c, BE_MSG_REQUEST, 0, BE_FN_ID_PING, NULL, 0,
                                  timeout_ms, &reply, &reply_len, &header_flags,
                                  &request_id);
    if (rc != 0) return rc;
    int32_t status = 0;
    /* PING replies are "i32 status"; a generic RESPONSE (i32 status + value)
     * also starts with the same four bytes, so both layouts parse. */
    if (reply_len >= 4) status = (int32_t)rd_le32(reply);
    free(reply);
    (void)header_flags;
    return status;
}

int be_client_release_callback(be_client *c, uint64_t token) {
    uint8_t payload[8];
    uint64_t lo = (uint64_t)(uint32_t)(token & 0xffffffffu);
    uint64_t hi = token >> 32;
    wr_le32(payload, (uint32_t)lo);
    wr_le32(payload + 4, (uint32_t)hi);
    /* Fire-and-forget: protocol.h defines no response layout for
     * CALLBACK_RELEASE, so waiting could block until the timeout. */
    return be_proxy_rt_transact(c, BE_MSG_REQUEST, BE_FLAG_NO_REPLY,
                                BE_FN_ID_CALLBACK_RELEASE, payload, sizeof(payload),
                                0, NULL, NULL, NULL, NULL);
}
