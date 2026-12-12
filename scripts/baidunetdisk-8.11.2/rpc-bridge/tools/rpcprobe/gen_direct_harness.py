#!/usr/bin/env python3
"""Generate the x86_64 direct-call harness for rpcprobe (T18 phase 2).

The generated C program:

  * dlopen()s a library (normally tests/mock/build/libmockabi.so, or the real
    x86_64 libbrowserengine.so for the real subset);
  * contains one typed call site per selected case, so the C compiler enforces
    the exact api.json signature (no libffi / no hand-written prototypes);
  * contains one callback trampoline per proto, with the exact proto
    signature, recording ordered callback events;
  * writes canonical JSONL: one "call" line per case and one "callback" line
    per callback invocation.

Strings are recorded as exact bytes in hex (UTF-8 byte + length semantics),
floats as IEEE bit patterns, pointers as null/non-null.  This is the same
canonical value schema tools/compare_trace.py uses for the bridge side.

Usage:
    python3 tools/rpcprobe/gen_direct_harness.py \
        --cases tests/cases/T18 --out build/T18/rpcprobe/direct_harness.c \
        [--only fn1,fn2] [--exclude-case name.json] [--first-fn NAME]
"""

from __future__ import annotations

import argparse
import json
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
DEFAULT_API = ROOT / "common" / "api.json"

C_TYPES = {
    "i32": "int32_t",
    "int": "int32_t",
    "u32": "uint32_t",
    "i64": "int64_t",
    "u64": "uint64_t",
    "bool": "bool",
    "f32": "float",
    "f64": "double",
    "string": "const char *",
}
INOUT_TYPES = {
    "i32": "int32_t *",
    "int": "int32_t *",
    "u32": "uint32_t *",
    "i64": "int64_t *",
    "u64": "uint64_t *",
    "bool": "bool *",
    "f32": "float *",
    "f64": "double *",
}


def load_api(path: Path) -> dict:
    return json.loads(path.read_text(encoding="utf-8"))


def arg_ctype(a: dict) -> str:
    k = a["kind"]
    if k == "value":
        return C_TYPES[a["type"]]
    if k == "inout":
        return INOUT_TYPES[a["type"]]
    if k == "callback":
        return f"be_cb_{a['proto']}"
    if k == "string_array":
        return "const char **"
    if k == "ptr":
        return "void *"
    raise SystemExit(f"unsupported arg kind {k!r}")


def ret_ctype(r: dict) -> str:
    k = r["kind"]
    if k == "void":
        return "void"
    if k == "value":
        return C_TYPES[r["type"]]
    if k == "free_str":
        return "char *"
    if k == "inout" and r.get("type") == "string":
        return "const char *"
    raise SystemExit(f"unsupported ret {r!r}")


def c_literal(data: bytes) -> str:
    out = ['"']
    for b in data:
        if 0x20 <= b <= 0x7E and b not in (0x22, 0x5C):
            out.append(chr(b))
        else:
            out.append("\\%03o" % b)
    out.append('"')
    return "".join(out)


def f32_bits(v) -> int:
    if isinstance(v, str):
        if v == "nan":
            return 0x7FC00000
        if v == "inf":
            return 0x7F800000
        if v == "-inf":
            return 0xFF800000
        raise SystemExit(f"bad f32 token {v!r}")
    return struct.unpack("<I", struct.pack("<f", float(v)))[0]


def f64_bits(v) -> int:
    if isinstance(v, str):
        if v == "nan":
            return 0x7FF8000000000000
        if v == "inf":
            return 0x7FF0000000000000
        if v == "-inf":
            return 0xFFF0000000000000
        raise SystemExit(f"bad f64 token {v!r}")
    return struct.unpack("<Q", struct.pack("<d", float(v)))[0]


def u32_bits(v: int) -> int:
    return v & 0xFFFFFFFF


def u64_bits(v: int) -> int:
    return v & 0xFFFFFFFFFFFFFFFF


def emit_arg_init(lines: list[str], a: dict, idx: int, value, prefix: str) -> None:
    var = f"a{idx}"
    k = a["kind"]
    if k == "value":
        t = a["type"]
        if t == "string":
            data = value.encode("utf-8")
            lines.append(f"    const char *{var} = {c_literal(data)};")
        elif t in ("i32", "int"):
            v = int(value) & 0xFFFFFFFF
            lines.append(f"    {C_TYPES[t]} {var} = ({C_TYPES[t]})0x{v:08x}u;")
        elif t == "u32":
            v = int(value) & 0xFFFFFFFF
            lines.append(f"    uint32_t {var} = 0x{v:08x}u;")
        elif t == "i64":
            v = u64_bits(int(value))
            lines.append(f"    int64_t {var} = (int64_t)(uint64_t)0x{v:016x}ull;")
        elif t == "u64":
            v = u64_bits(int(value))
            lines.append(f"    uint64_t {var} = 0x{v:016x}ull;")
        elif t == "bool":
            lines.append(f"    bool {var} = {'true' if value else 'false'};")
        elif t == "f32":
            bits = f32_bits(value)
            lines.append(f"    float {var};")
            lines.append(
                f"    {{ uint32_t be_b = 0x{bits:08x}u; memcpy(&{var}, &be_b, 4); }}"
            )
        elif t == "f64":
            bits = f64_bits(value)
            lines.append(f"    double {var};")
            lines.append(
                f"    {{ uint64_t be_b = 0x{bits:016x}ull; memcpy(&{var}, &be_b, 8); }}"
            )
        else:
            raise SystemExit(f"unsupported value type {t!r}")
    elif k == "inout":
        t = a["type"]
        local = f"in{idx}"
        val = value
        if t in ("i32", "int"):
            v = int(val) & 0xFFFFFFFF
            lines.append(f"    {C_TYPES[t]} {local} = ({C_TYPES[t]})0x{v:08x}u;")
        elif t == "u32":
            v = int(val) & 0xFFFFFFFF
            lines.append(f"    uint32_t {local} = 0x{v:08x}u;")
        elif t == "i64":
            v = u64_bits(int(val))
            lines.append(f"    int64_t {local} = (int64_t)(uint64_t)0x{v:016x}ull;")
        elif t == "u64":
            v = u64_bits(int(val))
            lines.append(f"    uint64_t {local} = 0x{v:016x}ull;")
        elif t == "bool":
            lines.append(f"    bool {local} = {'true' if val else 'false'};")
        elif t == "f32":
            bits = f32_bits(val)
            lines.append(f"    float {local};")
            lines.append(
                f"    {{ uint32_t be_b = 0x{bits:08x}u; memcpy(&{local}, &be_b, 4); }}"
            )
        elif t == "f64":
            bits = f64_bits(val)
            lines.append(f"    double {local};")
            lines.append(
                f"    {{ uint64_t be_b = 0x{bits:016x}ull; memcpy(&{local}, &be_b, 8); }}"
            )
        else:
            raise SystemExit(f"unsupported inout type {t!r}")
        lines.append(f"    {INOUT_TYPES[t]} {var} = &{local};")
    elif k == "string_array":
        items = value
        arr = f"arr{idx}"
        lines.append(f"    static const char *const {arr}[] = {{")
        for item in items:
            lines.append(f"        {c_literal(item.encode('utf-8'))},")
        lines.append("        NULL")
        lines.append("    };")
        lines.append(f"    const char **{var} = (const char **){arr};")
    elif k == "ptr":
        ptr = value
        if ptr is None:
            lines.append(f"    void *{var} = NULL;")
        else:
            lines.append(f"    void *{var} = (void *)(uintptr_t)0x{int(ptr):x}ull;")
    elif k == "callback":
        if value.get("invoke", True):
            lines.append(f"    be_cb_{a['proto']} {var} = be_cb_fn_{a['proto']};")
        else:
            lines.append(f"    be_cb_{a['proto']} {var} = NULL;")
    else:
        raise SystemExit(f"unsupported arg kind {k!r}")


def emit_arg_json(lines: list[str], a: dict, idx: int, indent: str) -> None:
    var = f"a{idx}"
    k = a["kind"]
    if k == "value":
        t = a["type"]
        if t == "string":
            lines.append(f"{indent}emit_string_value({var}, \"string\");")
        elif t in ("i32", "int"):
            lines.append(f"{indent}emit_i32_value((int32_t){var});")
        elif t == "u32":
            lines.append(f"{indent}emit_u32_value({var});")
        elif t == "i64":
            lines.append(f"{indent}emit_i64_value({var});")
        elif t == "u64":
            lines.append(f"{indent}emit_u64_value({var});")
        elif t == "bool":
            lines.append(f"{indent}emit_bool_value({var});")
        elif t == "f32":
            lines.append(f"{indent}emit_f32_value({var});")
        elif t == "f64":
            lines.append(f"{indent}emit_f64_value({var});")
    elif k == "inout":
        local = f"in{idx}"
        t = a["type"]
        if t in ("i32", "int"):
            lines.append(f"{indent}emit_i32_value({local});")
        elif t == "u32":
            lines.append(f"{indent}emit_u32_value({local});")
        elif t == "i64":
            lines.append(f"{indent}emit_i64_value({local});")
        elif t == "u64":
            lines.append(f"{indent}emit_u64_value({local});")
        elif t == "bool":
            lines.append(f"{indent}emit_bool_value({local});")
        elif t == "f32":
            lines.append(f"{indent}emit_f32_value({local});")
        elif t == "f64":
            lines.append(f"{indent}emit_f64_value({local});")
    elif k == "string_array":
        count_var = f"a{a['count_arg']}"
        lines.append(f"{indent}emit_string_array_value({var}, (int32_t){count_var});")
    elif k == "ptr":
        lines.append(f"{indent}emit_ptr_value({var});")
    elif k == "callback":
        lines.append(
            f'{indent}emit_callback_marker({a["proto"]}, "{a["proto_name"]}");'
        )


def emit_ret_json(lines: list[str], r: dict, retvar: str, indent: str, statusvar: str) -> None:
    k = r["kind"]
    if k == "void":
        lines.append(f'{indent}(void){statusvar};')
        lines.append(f'{indent}emit_void_value();')
    elif k == "free_str":
        lines.append(f"{indent}emit_free_str_value({retvar});")
    elif k == "value":
        t = r["type"]
        if t == "string":
            lines.append(f'{indent}emit_string_value({retvar}, "string");')
        elif t in ("i32", "int"):
            lines.append(f"{indent}emit_i32_value((int32_t){retvar});")
        elif t == "u32":
            lines.append(f"{indent}emit_u32_value({retvar});")
        elif t == "i64":
            lines.append(f"{indent}emit_i64_value({retvar});")
        elif t == "u64":
            lines.append(f"{indent}emit_u64_value({retvar});")
        elif t == "bool":
            lines.append(f"{indent}emit_bool_value({retvar});")
        elif t == "f32":
            lines.append(f"{indent}emit_f32_value({retvar});")
        elif t == "f64":
            lines.append(f"{indent}emit_f64_value({retvar});")
    else:
        raise SystemExit(f"unsupported ret kind {k!r}")


def generate_c(api: dict, cases: list[tuple[str, dict]], only: set[str] | None,
               first_fn: str | None) -> str:
    protos = {p["proto_id"]: p for p in api["protos"]}
    funcs = {f["fn_id"]: f for f in api["funcs"]}

    selected: list[tuple[str, dict]] = []
    for stem, case in cases:
        if case.get("kind") != "function":
            continue
        fn = case.get("fn")
        if only is not None and fn not in only:
            continue
        if case.get("fn_id") not in funcs:
            raise SystemExit(f"{stem}: unknown fn_id")
        selected.append((stem, case))
    selected.sort(key=lambda x: x[0])
    if first_fn:
        first = [x for x in selected if x[1]["fn"] == first_fn]
        rest = [x for x in selected if x[1]["fn"] != first_fn]
        selected = first + rest
    if not selected:
        raise SystemExit("no function cases selected")

    L: list[str] = []
    L += [
        "/* AUTO-GENERATED by tools/rpcprobe/gen_direct_harness.py -- DO NOT EDIT. */",
        f"/* {len(selected)} cases, x86_64 direct call sites */",
        "#define _GNU_SOURCE 1",
        "#include <stdint.h>",
        "#include <stdbool.h>",
        "#include <stddef.h>",
        "#include <stdio.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        "#include <dlfcn.h>",
        "",
        "static FILE *g_out;",
        "static void *g_lib;",
        "static uint64_t g_seq;",
        "static unsigned g_cb_index;",
        "static int g_failures;",
        "",
        "static void hex_bytes(const unsigned char *p, uint32_t n)",
        "{",
        "    static const char h[] = \"0123456789abcdef\";",
        "    uint32_t i;",
        "    for (i = 0; i < n; ++i) {",
        "        fputc(h[(p[i] >> 4) & 0xf], g_out);",
        "        fputc(h[p[i] & 0xf], g_out);",
        "    }",
        "}",
        "",
        "static void emit_string_value(const char *s, const char *kind)",
        "{",
        "    uint32_t n = s ? (uint32_t)strlen(s) : 0u;",
        '    fprintf(g_out, "{\\"kind\\":\\"%s\\",\\"len\\":%u,\\"hex\\":\\"", kind, n);',
        "    if (s && n) hex_bytes((const unsigned char *)s, n);",
        "    fputc('\"', g_out);",
        "    if (!s) fputs(\",\\\"null\\\":true\", g_out);",
        "    fputc('}', g_out);",
        "}",
        "static void emit_free_str_value(char *s) { emit_string_value(s, \"free_str\"); }",
        "static void emit_i32_value(int32_t v) { fprintf(g_out, \"{\\\"kind\\\":\\\"i32\\\",\\\"v\\\":%d}\", (int)v); }",
        "static void emit_u32_value(uint32_t v) { fprintf(g_out, \"{\\\"kind\\\":\\\"u32\\\",\\\"v\\\":%u}\", (unsigned)v); }",
        "static void emit_i64_value(int64_t v) { fprintf(g_out, \"{\\\"kind\\\":\\\"i64\\\",\\\"v\\\":%lld}\", (long long)v); }",
        "static void emit_u64_value(uint64_t v) { fprintf(g_out, \"{\\\"kind\\\":\\\"u64\\\",\\\"v\\\":%llu}\", (unsigned long long)v); }",
        "static void emit_bool_value(bool v) { fputs(v ? \"{\\\"kind\\\":\\\"bool\\\",\\\"v\\\":true}\" : \"{\\\"kind\\\":\\\"bool\\\",\\\"v\\\":false}\", g_out); }",
        "static void emit_f32_value(float v) { uint32_t b; memcpy(&b, &v, 4); fprintf(g_out, \"{\\\"kind\\\":\\\"f32\\\",\\\"bits\\\":%u}\", (unsigned)b); }",
        "static void emit_f64_value(double v) { uint64_t b; memcpy(&b, &v, 8); fprintf(g_out, \"{\\\"kind\\\":\\\"f64\\\",\\\"bits\\\":%llu}\", (unsigned long long)b); }",
        "static void emit_ptr_value(void *p) { fprintf(g_out, \"{\\\"kind\\\":\\\"ptr\\\",\\\"null\\\":%s}\", p ? \"false\" : \"true\"); }",
        "static void emit_void_value(void) { fputs(\"{\\\"kind\\\":\\\"void\\\"}\", g_out); }",
        "static void emit_callback_marker(uint32_t proto, const char *name)",
        "{",
        '    fprintf(g_out, "{\\"kind\\":\\"callback\\",\\"proto\\":%u,\\"proto_name\\":\\"%s\\"}", proto, name);',
        "}",
        "static void emit_string_array_value(const char **items, int32_t count)",
        "{",
        "    int32_t i;",
        "    if (count < 0) count = 0;",
        '    fprintf(g_out, "{\\"kind\\":\\"string_array\\",\\"count\\":%d,\\"items\\":[", (int)count);',
        "    for (i = 0; i < count; ++i) {",
        "        const char *s = items ? items[i] : NULL;",
        "        uint32_t n = s ? (uint32_t)strlen(s) : 0u;",
        "        uint32_t j;",
        "        static const char h[] = \"0123456789abcdef\";",
        "        if (i) fputc(',', g_out);",
        "        fputc('\"', g_out);",
        "        for (j = 0; j < n; ++j) { unsigned char c = (unsigned char)s[j]; fputc(h[c >> 4], g_out); fputc(h[c & 0xf], g_out); }",
        "        fputc('\"', g_out);",
        "    }",
        "    fputs(\"]}\", g_out);",
        "}",
        "",
        "static void emit_common_prefix(void)",
        "{",
        '    fprintf(g_out, "{\\"schema\\":1,\\"layer\\":\\"direct\\",\\"seq\\":%llu", (unsigned long long)g_seq);',
        "}",
        "",
    ]

    # Callback typedefs.
    for p in api["protos"]:
        params = ", ".join(arg_ctype(a) for a in p["args"]) or "void"
        L.append(f"typedef {ret_ctype(p['ret'])} (*be_cb_{p['proto_id']})({params});")
    L.append("")

    # Callback trampolines.
    for p in api["protos"]:
        pid = p["proto_id"]
        params = ", ".join(f"{arg_ctype(a)} a{i}" for i, a in enumerate(p["args"])) or "void"
        ret = ret_ctype(p["ret"])
        L.append(f"static {ret} be_cb_fn_{pid}({params})")
        L.append("{")
        L.append("    unsigned idx = g_cb_index++;")
        L.append("    emit_common_prefix();")
        L.append(
            f'    fprintf(g_out, ",\\"event\\":\\"callback\\",\\"index\\":%u,'
            f'\\"proto\\":{pid},\\"proto_name\\":\\"{p["name"]}\\",\\"args\\":[", idx);'
        )
        for i, a in enumerate(p["args"]):
            if i:
                L.append("    fputs(\",\", g_out);")
            emit_arg_json(L, a, i, "    ")
        L.append('    fputs("],\\"ret\\":", g_out);')
        if p["ret"]["kind"] == "void":
            L.append("    emit_void_value();")
            L.append('    fputs("}\\n", g_out);')
        elif p["ret"]["kind"] == "inout" and p["ret"].get("type") == "string":
            # The only string-returning callback (browserEnginePlayerBufCallback).
            L.append("    {")
            L.append("        static _Thread_local char cbr[256];")
            # Build a deterministic result from the arguments (all ints).
            fmt = "cb-player-buf:%d:%u:%d"
            args = ["a0", "a1", "a2"]
            L.append(
                "        snprintf(cbr, sizeof(cbr), \"%s\", %s);"
                % (fmt, ", ".join(args))
            )
            L.append("        emit_string_value(cbr, \"string\");")
            L.append('        fputs("}\\n", g_out);')
            L.append("        return cbr;")
            L.append("    }")
        else:
            # Not used by current api.json; fail closed but keep compiling.
            L.append("    emit_void_value();")
            L.append('    fputs("}\\n", g_out);')
            if ret != "void":
                L.append("    return 0;")
        L.append("}")
        L.append("")

    # Function pointer typedefs.
    for fn in api["funcs"]:
        params = ", ".join(arg_ctype(a) for a in fn["args"]) or "void"
        L.append(f"typedef {ret_ctype(fn['ret'])} (*rpc_fn_{fn['fn_id']})({params});")
    L.append("")

    # Global function pointers.
    for fn in api["funcs"]:
        L.append(f"static rpc_fn_{fn['fn_id']} g_fn_{fn['fn_id']};")
    L.append("")

    # Case runners.
    runner_names: list[str] = []
    for seq, (stem, case) in enumerate(selected):
        fn = funcs[case["fn_id"]]
        rname = f"run_case_{seq}"
        runner_names.append(rname)
        L.append(f"static void {rname}(void)")
        L.append("{")
        for i, (a, val) in enumerate(zip(fn["args"], case["args"])):
            if a["kind"] == "inout":
                emit_arg_init(L, a, i, val["init"], stem)
            elif a["kind"] == "value":
                emit_arg_init(L, a, i, val["value"], stem)
            elif a["kind"] == "string_array":
                emit_arg_init(L, a, i, val["values"], stem)
            elif a["kind"] == "ptr":
                emit_arg_init(L, a, i, val.get("value"), stem)
            elif a["kind"] == "callback":
                emit_arg_init(L, a, i, val, stem)
        L.append(f"    g_seq = {seq}u;")
        L.append("    g_cb_index = 0;")
        L.append(f"    if (!g_fn_{fn['fn_id']})")
        L.append(
            f"        g_fn_{fn['fn_id']} = (rpc_fn_{fn['fn_id']})dlsym(g_lib, \"{fn['name']}\");"
        )
        L.append("    {")
        L.append("        int32_t status = 0;")
        call_args = ", ".join(f"a{i}" for i in range(len(fn["args"])))
        ret = fn["ret"]
        rv = "rv"
        if ret["kind"] == "void":
            L.append(f"        if (g_fn_{fn['fn_id']}) g_fn_{fn['fn_id']}({call_args});")
            L.append("        else status = -1011;")
        else:
            # Zero/default return before call.
            if ret["kind"] == "free_str":
                L.append("        char *rv = NULL;")
            elif ret["kind"] == "value":
                t = ret["type"]
                if t == "string":
                    L.append("        const char *rv = NULL;")
                elif t in ("i32", "int"):
                    L.append("        int32_t rv = 0;")
                elif t == "u32":
                    L.append("        uint32_t rv = 0;")
                elif t == "i64":
                    L.append("        int64_t rv = 0;")
                elif t == "u64":
                    L.append("        uint64_t rv = 0;")
                elif t == "bool":
                    L.append("        bool rv = false;")
                elif t == "f32":
                    L.append("        float rv = 0.0f;")
                elif t == "f64":
                    L.append("        double rv = 0.0;")
                else:
                    raise SystemExit(f"unsupported ret {t!r}")
            else:
                raise SystemExit(f"unsupported ret {ret!r}")
            L.append(
                f"        if (g_fn_{fn['fn_id']}) rv = g_fn_{fn['fn_id']}({call_args});"
            )
            L.append("        else status = -1011;")
        L.append("        emit_common_prefix();")
        L.append(
            f'        fprintf(g_out, ",\\"event\\":\\"call\\",\\"case\\":\\"{stem}\\",'
            f'\\"fn\\":\\"{fn["name"]}\\",\\"fn_id\\":{fn["fn_id"]},\\"args\\":[");'
        )
        for i, a in enumerate(fn["args"]):
            if i:
                L.append("        fputs(\",\", g_out);")
            emit_arg_json(L, a, i, "        ")
        L.append('        fputs("],\\"ret\\":", g_out);')
        emit_ret_json(L, ret, rv, "        ", "status")
        L.append('        fprintf(g_out, ",\\"status\\":%d}\\n", (int)status);')
        if ret["kind"] == "free_str":
            L.append("        free(rv);")
        L.append("        if (status != 0) g_failures++;")
        L.append("    }")
        L.append("}")
        L.append("")

    L.append("typedef void (*runner_fn)(void);")
    L.append("static runner_fn g_runners[] = {")
    for name in runner_names:
        L.append(f"    {name},")
    L.append("};")
    L.append("")
    L += [
        "int main(int argc, char **argv)",
        "{",
        "    size_t i;",
        '    if (argc != 3) { fprintf(stderr, "usage: %s LIB TRACE.jsonl\\n", argv[0]); return 2; }',
        '    g_lib = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL);',
        '    if (!g_lib) { fprintf(stderr, "dlopen(%s): %s\\n", argv[1], dlerror()); return 2; }',
        '    g_out = fopen(argv[2], "w");',
        '    if (!g_out) { perror(argv[2]); return 2; }',
        "    for (i = 0; i < sizeof(g_runners)/sizeof(g_runners[0]); ++i)",
        "        g_runners[i]();",
        "    fclose(g_out);",
        "    dlclose(g_lib);",
        f'    fprintf(stderr, "direct: {len(selected)} cases, %d failures\\n", g_failures);',
        "    return g_failures ? 1 : 0;",
        "}",
        "",
    ]
    return "\n".join(L)


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--api", type=Path, default=DEFAULT_API)
    ap.add_argument("--cases", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--only", default="")
    ap.add_argument("--exclude-case", action="append", default=[])
    ap.add_argument("--first-fn", default="")
    args = ap.parse_args(argv)

    api = load_api(args.api)
    cases: list[tuple[str, dict]] = []
    excluded = set(args.exclude_case)
    for path in sorted(args.cases.glob("*.json")):
        if path.name in excluded:
            continue
        cases.append((path.stem, json.loads(path.read_text(encoding="utf-8"))))
    only = {x for x in args.only.split(",") if x} or None
    text = generate_c(api, cases, only, args.first_fn or None)
    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.out.with_name(args.out.name + ".tmp")
    tmp.write_text(text, encoding="utf-8")
    tmp.replace(args.out)
    print(f"gen_direct_harness: wrote {args.out} ({len(text)} bytes)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
