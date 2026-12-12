/*
 * tests/unit/server_runtime/test_values_t02.c -- T02 value codec unit test.
 *
 * Compiled for x86_64 by test_values.py and run through LATX on loong64.
 * Covers every frozen value kind, bit-exact floats, binary-safe strings,
 * string arrays, inout flags, arena NUL-termination, ownership release and
 * the wire-size helper used for RESPONSE allocation.
 */

#define _GNU_SOURCE 1

#include "common/values.h"
#include "server/runtime.h"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern size_t be_value_wire_size(const be_value *v);

static int g_fail;
static int g_checks;

#define CHECK(cond, ...)                                                       \
    do {                                                                       \
        g_checks++;                                                            \
        if (!(cond)) {                                                         \
            g_fail++;                                                          \
            fprintf(stderr, "FAIL %s:%d: ", __FILE__, __LINE__);               \
            fprintf(stderr, __VA_ARGS__);                                      \
            fputc('\n', stderr);                                               \
        }                                                                      \
    } while (0)

static void roundtrip(const be_value *in, be_value *out, uint8_t *buf,
                      size_t cap) {
    be_writer w;
    be_reader r;
    be_writer_init(&w, buf, cap);
    CHECK(be_writer_value(&w, in) == 0, "encode kind %d failed err=%d",
          (int)in->kind, (int)w.err);
    CHECK(w.len == be_value_wire_size(in), "wire_size mismatch kind %d: %zu != %zu",
          (int)in->kind, w.len, be_value_wire_size(in));
    be_reader_init(&r, buf, w.len);
    CHECK(be_reader_value(&r, out) == 0, "decode kind %d failed err=%d",
          (int)in->kind, (int)r.err);
    CHECK(be_reader_remaining(&r) == 0, "decoder left %zu bytes", be_reader_remaining(&r));
    CHECK(out->kind == in->kind, "kind roundtrip %d != %d", (int)out->kind, (int)in->kind);
}

int main(void) {
    uint8_t buf[8192];
    be_value out;

    /* scalars */
    {
        be_value v = be_value_i32(-2147483647 - 1);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.v.i32 == v.v.i32, "i32");
    }
    {
        be_value v = be_value_u32(0xffffffffu);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.v.u32 == v.v.u32, "u32");
    }
    {
        be_value v = be_value_i64(INT64_MIN);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.v.i64 == v.v.i64, "i64");
    }
    {
        be_value v = be_value_u64(UINT64_MAX);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.v.u64 == v.v.u64, "u64");
    }
    {
        be_value v = be_value_bool(1);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.v.b == 1, "bool");
    }
    {
        /* preserve the exact float bit pattern, including NaN payload */
        uint32_t bits = 0x7fc12345u;
        float f;
        memcpy(&f, &bits, sizeof(f));
        {
            be_value v = be_value_f32(f);
            roundtrip(&v, &out, buf, sizeof(buf));
            memcpy(&bits, &out.v.f32, sizeof(bits));
            CHECK(bits == 0x7fc12345u, "f32 bits 0x%08x", bits);
            CHECK(isnan(out.v.f32), "f32 NaN");
        }
    }
    {
        uint64_t bits = 0xfff8000000000001ull;
        double d;
        memcpy(&d, &bits, sizeof(d));
        {
            be_value v = be_value_f64(d);
            roundtrip(&v, &out, buf, sizeof(buf));
            memcpy(&bits, &out.v.f64, sizeof(bits));
            CHECK(bits == 0xfff8000000000001ull, "f64 bits 0x%016llx",
                  (unsigned long long)bits);
        }
    }
    {
        be_value v = be_value_ptr(NULL);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.v.ptr == NULL && (out.flags & BE_VAL_F_NULL), "ptr NULL");
    }
    {
        be_value v = be_value_ptr((void *)(uintptr_t)0x123456789abcdefull);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK((uintptr_t)out.v.ptr == (uintptr_t)0x123456789abcdefull, "ptr");
    }

    /* binary-safe string with embedded NUL and non-UTF8 bytes */
    {
        static const char raw[] = {'a', '\0', 'b', (char)0xff, 'c'};
        be_value v = be_value_str(raw, sizeof(raw));
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.len == sizeof(raw), "binary string len %u", out.len);
        CHECK(memcmp(out.v.str, raw, sizeof(raw)) == 0, "binary string bytes");
    }

    /* arena copies must be NUL-terminated without changing the length */
    {
        static const char raw[] = {'x', '\0', 'y'};
        be_value v = be_value_str(raw, sizeof(raw));
        be_arena *a = be_arena_create(64);
        char *cstr;
        CHECK(a != NULL, "arena create");
        cstr = (char *)be_value_cstr(a, &v);
        CHECK(cstr != NULL, "arena cstr");
        CHECK(memcmp(cstr, raw, sizeof(raw)) == 0, "arena bytes");
        CHECK(cstr[sizeof(raw)] == '\0', "arena NUL terminator");
        be_arena_destroy(a);
    }

    /* string array */
    {
        static const char *const items[] = {"alpha", "", "gamma-delta"};
        be_value v = be_value_string_array(items, 3);
        be_arena *a = be_arena_create(64);
        roundtrip(&v, &out, buf, sizeof(buf));
        CHECK(out.count == 3, "string_array count");
        CHECK(out.v.str_array.items && out.v.str_array.items[3] == NULL,
              "string_array NULL terminator");
        CHECK(!strcmp(out.v.str_array.items[2], "gamma-delta"), "string_array item");
        CHECK(be_value_cstr(a, &v) == NULL, "cstr on array returns NULL");
        be_arena_destroy(a);
    }

    /* string array decoded into an arena gets NUL-terminated copies */
    {
        static const char *const items[] = {"one", "two"};
        be_value v = be_value_string_array(items, 2);
        be_writer w;
        be_reader r;
        be_arena *a = be_arena_create(32);
        be_value av;
        be_writer_init(&w, buf, sizeof(buf));
        CHECK(be_writer_value(&w, &v) == 0, "encode array");
        be_reader_init(&r, buf, w.len);
        CHECK(be_reader_value_ex(&r, &av, a) == 0, "decode array with arena");
        CHECK(av.count == 2, "arena array count");
        CHECK(av.v.str_array.items && !strcmp(av.v.str_array.items[1], "two"),
              "arena array item");
        be_arena_destroy(a);
    }

    /* inout encoding sets BE_VAL_F_INOUT on the wire */
    {
        be_value v = be_value_inout_i32(-7);
        be_writer w;
        be_reader r;
        be_writer_init(&w, buf, sizeof(buf));
        CHECK(be_writer_inout(&w, &v) == 0, "encode inout");
        be_reader_init(&r, buf, w.len);
        CHECK(be_reader_inout(&r, &out) == 0, "decode inout");
        CHECK(out.flags & BE_VAL_F_INOUT, "inout flag");
        CHECK(out.v.i32 == -7, "inout value");
    }

    /* vector encoding: u32 count + values */
    {
        be_value vals[3] = {be_value_i32(1), be_value_str("two", 3),
                            be_value_f64(3.5)};
        be_writer w;
        be_reader r;
        be_value decoded[3];
        be_writer_init(&w, buf, sizeof(buf));
        CHECK(be_writer_values(&w, vals, 3) == 0, "encode values");
        be_reader_init(&r, buf, w.len);
        CHECK(be_reader_values(&r, decoded, 3) == 0, "decode values");
        CHECK(decoded[1].len == 3 && !memcmp(decoded[1].v.str, "two", 3),
              "vector string");
        CHECK(decoded[2].v.f64 == 3.5, "vector double");
    }

    /* truncation must fail, never read past the buffer */
    {
        be_value v = be_value_str("abcdef", 6);
        be_writer w;
        be_reader r;
        be_writer_init(&w, buf, sizeof(buf));
        CHECK(be_writer_value(&w, &v) == 0, "encode truncation case");
        be_reader_init(&r, buf, w.len - 1u);
        CHECK(be_reader_value(&r, &out) != 0, "truncated value accepted");
        CHECK(r.err == BE_ERR_DECODE, "truncation error %d", (int)r.err);
    }

    /* writer overflow is sticky, not a buffer overrun */
    {
        be_value v = be_value_str("0123456789", 10);
        be_writer w;
        be_writer_init(&w, buf, 8);
        CHECK(be_writer_value(&w, &v) == BE_ERR_ENCODE, "overflow not detected");
        CHECK(!be_writer_ok(&w), "writer err not sticky");
    }

    /* release frees owned heap storage (checked by ASan-less sanity: no crash) */
    {
        char *p = (char *)malloc(6);
        be_value v;
        memcpy(p, "owned", 6);
        v = be_value_str(p, 5);
        v.flags |= BE_VAL_F_OWNED;
        be_value_release(&v);
        CHECK(v.kind == BE_VAL_VOID, "release resets value");
        {
            const char **items = (const char **)calloc(3, sizeof(char *));
            be_value arr;
            items[0] = strdup("a");
            items[1] = strdup("b");
            items[2] = NULL;
            arr = be_value_string_array(items, 2);
            arr.flags |= BE_VAL_F_OWNED;
            be_value_release(&arr);
            CHECK(arr.kind == BE_VAL_VOID, "release array resets value");
        }
    }

    /* type tokens used by api.json */
    CHECK(be_value_kind_from_type("i32") == BE_VAL_I32, "i32 token");
    CHECK(be_value_kind_from_type("uint32") == BE_VAL_U32, "uint32 token");
    CHECK(be_value_kind_from_type("int64") == BE_VAL_I64, "int64 token");
    CHECK(be_value_kind_from_type("uint64") == BE_VAL_U64, "uint64 token");
    CHECK(be_value_kind_from_type("bool") == BE_VAL_BOOL, "bool token");
    CHECK(be_value_kind_from_type("float") == BE_VAL_F32, "float token");
    CHECK(be_value_kind_from_type("double") == BE_VAL_F64, "double token");
    CHECK(be_value_kind_from_type("string") == BE_VAL_STRING, "string token");
    CHECK(be_value_kind_from_type("void") == BE_VAL_VOID, "void token");
    CHECK(be_value_kind_from_type("nonsense") == BE_VAL_VOID, "unknown token");

    if (g_fail) {
        fprintf(stderr, "%d/%d checks failed\n", g_fail, g_checks);
        return 1;
    }
    printf("ok: %d value-codec checks passed\n", g_checks);
    return 0;
}
