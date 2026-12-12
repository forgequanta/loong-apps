#!/usr/bin/env python3
"""Generate tests/mock/mock_abi.c from common/api.json (T18, phase 1).

The generated library is a *pure ABI* mock for the closed-source x86_64
libbrowserengine:

  * one exported ``browser_engine_*`` symbol per api.json func, with the exact
    C signature implied by api.json;
  * deterministic output derived only from the arguments and fn_id;
  * callbacks are actually called through their C function pointer, with
    deterministic arguments derived from the same hash;
  * FreeStr results are malloc()ed, plain ``string`` results live in a
    thread-local buffer (never free), like the real library contract;
  * inout pointers are updated deterministically.

It is intentionally not a business-logic emulator.  It only exists so the
direct x86 call path and the RPC bridge can be compared byte-for-byte.

Usage:
    python3 tools/gen_mock_abi.py                 # write mock_abi.c
    python3 tools/gen_mock_abi.py --check         # fail if file is stale
    python3 tools/gen_mock_abi.py --out PATH
    python3 tools/gen_mock_abi.py --stats
"""

from __future__ import annotations

import argparse
import hashlib
import json
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_API = ROOT / "common" / "api.json"
DEFAULT_OUT = ROOT / "tests" / "mock" / "mock_abi.c"

# api.json scalar type -> C type.  "int" is koffi's spelling for int32.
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

# Inout uses a pointer to the scalar; string inout only occurs as the special
# callback return and is handled by callback_ret_ctype().
INOUT_C_TYPES = {
    "i32": "int32_t *",
    "int": "int32_t *",
    "u32": "uint32_t *",
    "i64": "int64_t *",
    "u64": "uint64_t *",
    "bool": "bool *",
    "f32": "float *",
    "f64": "double *",
}

FNV_PRIME = "1099511628211ull"
NULL_MARK = "0x9e3779b97f4a7c15ull"


def load_api(path: Path) -> dict:
    with path.open("r", encoding="utf-8") as fh:
        api = json.load(fh)
    funcs = api["funcs"]
    protos = api["protos"]
    if len(funcs) != len({f["name"] for f in funcs}):
        raise SystemExit("api.json has duplicate func names")
    if len(protos) != len({p["name"] for p in protos}):
        raise SystemExit("api.json has duplicate proto names")
    return api


def value_ctype(desc: dict) -> str:
    kind = desc["kind"]
    if kind == "value":
        t = desc["type"]
        if t not in C_TYPES:
            raise SystemExit(f"unsupported value type: {t!r}")
        return C_TYPES[t]
    if kind == "ptr":
        return "void *"
    if kind == "string_array":
        return "const char **"
    if kind == "callback":
        return f"be_cb_{desc['proto']}"
    if kind == "inout":
        t = desc["type"]
        if t not in INOUT_C_TYPES:
            raise SystemExit(f"unsupported inout type: {t!r}")
        return INOUT_C_TYPES[t]
    raise SystemExit(f"unsupported argument kind: {kind!r}")


def ret_ctype(ret: dict) -> str:
    kind = ret["kind"]
    if kind == "void":
        return "void"
    if kind == "value":
        t = ret["type"]
        if t not in C_TYPES:
            raise SystemExit(f"unsupported return type: {t!r}")
        return C_TYPES[t]
    if kind == "free_str":
        return "char *"
    if kind == "inout":
        # Only browserEnginePlayerBufCallback: koffi "inout(string)" return.
        # The C ABI is a returned NUL-terminated char pointer.
        if ret.get("type") == "string":
            return "const char *"
        raise SystemExit(f"unsupported inout return: {ret!r}")
    raise SystemExit(f"unsupported return kind: {kind!r}")


def proto_typedef(proto: dict) -> str:
    params = ", ".join(value_ctype(a) for a in proto["args"])
    if not params:
        params = "void"
    return f"typedef {ret_ctype(proto['ret'])} (*be_cb_{proto['proto_id']})({params});"


def fn_signature(fn: dict) -> str:
    parts = [f"{value_ctype(a)} arg{i}" for i, a in enumerate(fn["args"])]
    params = ", ".join(parts) if parts else "void"
    return f"MOCK_EXPORT {ret_ctype(fn['ret'])} {fn['name']}({params})"


def hash_arg_expr(arg: dict, var: str) -> str | None:
    """C expression hashing one value argument, or None for special kinds."""
    kind = arg["kind"]
    if kind != "value":
        return None
    t = arg["type"]
    if t in ("i32", "int", "i64"):
        return f"mock_hash_i64(h, (int64_t){var})"
    if t in ("u32", "u64"):
        return f"mock_hash_u64(h, (uint64_t){var})"
    if t == "bool":
        return f"mock_hash_u64(h, {var} ? 1ull : 0ull)"
    if t == "f32":
        return f"mock_hash_f32(h, {var})"
    if t == "f64":
        return f"mock_hash_f64(h, {var})"
    if t == "string":
        return f"mock_hash_bytes(h, {var})"
    raise SystemExit(f"unsupported hash type {t!r}")


def inout_hash_expr(arg: dict, var: str) -> str:
    t = arg["type"]
    if t in ("i32", "int", "i64"):
        return f"({var} ? mock_hash_i64(h, (int64_t)*{var}) : mock_hash_u64(h, {NULL_MARK}))"
    if t in ("u32", "u64"):
        return f"({var} ? mock_hash_u64(h, (uint64_t)*{var}) : mock_hash_u64(h, {NULL_MARK}))"
    if t == "bool":
        return f"({var} ? mock_hash_u64(h, *{var} ? 1ull : 0ull) : mock_hash_u64(h, {NULL_MARK}))"
    if t == "f32":
        return f"({var} ? mock_hash_f32(h, *{var}) : mock_hash_u64(h, {NULL_MARK}))"
    if t == "f64":
        return f"({var} ? mock_hash_f64(h, *{var}) : mock_hash_u64(h, {NULL_MARK}))"
    raise SystemExit(f"unsupported inout hash type {t!r}")


def inout_update_lines(arg: dict, var: str, seed: str) -> list[str]:
    """Deterministic inout write-back.  Unsigned arithmetic avoids signed UB."""
    t = arg["type"]
    lines: list[str] = []
    if t in ("i32", "int"):
        lines += [
            f"    if ({var}) {{",
            f"        uint32_t nv = (uint32_t)*{var};",
            f"        nv += (uint32_t)(({seed}) % 2001ull) - 1000u;",
            f"        *{var} = (int32_t)nv;",
            f"        h = mock_hash_i64(h, (int64_t)*{var});",
            "    }",
        ]
    elif t == "u32":
        lines += [
            f"    if ({var}) {{",
            f"        uint32_t nv = (uint32_t)*{var};",
            f"        nv += (uint32_t)(({seed}) % 2001ull);",
            f"        *{var} = nv;",
            f"        h = mock_hash_u64(h, (uint64_t)*{var});",
            "    }",
        ]
    elif t == "i64":
        lines += [
            f"    if ({var}) {{",
            f"        uint64_t nv = (uint64_t)*{var};",
            f"        nv += (({seed}) % 2000001ull) - 1000000ull;",
            f"        *{var} = (int64_t)nv;",
            f"        h = mock_hash_i64(h, (int64_t)*{var});",
            "    }",
        ]
    elif t == "u64":
        lines += [
            f"    if ({var}) {{",
            f"        uint64_t nv = (uint64_t)*{var};",
            f"        nv += (({seed}) % 2000001ull);",
            f"        *{var} = nv;",
            f"        h = mock_hash_u64(h, (uint64_t)*{var});",
            "    }",
        ]
    elif t == "bool":
        lines += [
            f"    if ({var}) {{",
            f"        *{var} = !*{var};",
            f"        h = mock_hash_u64(h, *{var} ? 1ull : 0ull);",
            "    }",
        ]
    elif t == "f32":
        lines += [
            f"    if ({var}) {{",
            f"        *{var} = (*{var} != *{var}) ? -0.0f : (*{var} + 1.25f);",
            f"        h = mock_hash_f32(h, *{var});",
            "    }",
        ]
    elif t == "f64":
        lines += [
            f"    if ({var}) {{",
            f"        *{var} = (*{var} != *{var}) ? -0.0 : (*{var} + 1.25);",
            f"        h = mock_hash_f64(h, *{var});",
            "    }",
        ]
    else:
        raise SystemExit(f"unsupported inout update type {t!r}")
    return lines


def callback_arg_expr(arg: dict, cb_idx: int, arg_idx: int, proto_id: int) -> str:
    """Expression for one callback argument value."""
    t = arg.get("type")
    shift = (arg_idx * 7) % 48
    if t in ("i32", "int"):
        return f"(int32_t)(ch >> {shift})"
    if t == "u32":
        return f"(uint32_t)(ch >> {shift})"
    if t == "i64":
        return f"(int64_t)(ch ^ ((uint64_t){arg_idx} << 40))"
    if t == "u64":
        return f"(uint64_t)(ch ^ ((uint64_t){arg_idx} << 40))"
    if t == "bool":
        return f"((((ch >> {shift}) & 1ull) != 0) ? true : false)"
    if t == "f32":
        return f"(float)((int32_t)((ch >> {shift}) & 0xffffu) - 32768) / 128.0f"
    if t == "f64":
        return f"(double)((int64_t)((ch >> {shift}) & 0xffffffu) - 8388608) / 1024.0"
    if t == "string":
        return f"mock_cb_{cb_idx}_{arg_idx}_buf"
    if arg["kind"] == "ptr":
        return "(void *)0"
    raise SystemExit(f"unsupported callback arg type {arg!r}")


def generate_callback_block(fn: dict, arg_idx: int, proto: dict, repetitions: int) -> list[str]:
    var = f"arg{arg_idx}"
    pid = proto["proto_id"]
    lines: list[str] = []
    lines.append(f"    /* callback {arg_idx}: {proto['name']} */")
    lines.append(f"    if ({var}) {{")
    lines.append(f"        for (int mock_rep = 0; mock_rep < {repetitions}; ++mock_rep) {{")
    lines.append(
        f"            uint64_t ch = h ^ 0x{pid:08x}ull ^ "
        f"((uint64_t)mock_rep * 0x9e3779b97f4a7c15ull);"
    )
    # Declare string buffers before the call.
    for j, a in enumerate(proto["args"]):
        if a.get("type") == "string":
            lines.append(f"            char mock_cb_{arg_idx}_{j}_buf[160];")
            lines.append(
                f"            snprintf(mock_cb_{arg_idx}_{j}_buf, "
                f"sizeof(mock_cb_{arg_idx}_{j}_buf), "
                f"\"mock-cb:{pid}:%d:%016\" PRIx64, mock_rep, ch);"
            )
    exprs = [callback_arg_expr(a, arg_idx, j, pid) for j, a in enumerate(proto["args"])]
    call = f"{var}({', '.join(exprs)})" if exprs else f"{var}()"
    ret_kind = proto["ret"]["kind"]
    if ret_kind == "void":
        lines.append(f"            {call};")
    else:
        lines.append(f"            const char *mock_cbret = {call};")
        lines.append("            h = mock_hash_bytes(h, mock_cbret);")
    lines.append("            h = mock_hash_u64(h, ch);")
    for j, a in enumerate(proto["args"]):
        if a.get("type") == "string":
            lines.append(f"            h = mock_hash_bytes(h, mock_cb_{arg_idx}_{j}_buf);")
    lines.append("        }")
    lines.append("    }")
    return lines


def callback_repetitions(fn_name: str) -> int:
    # Multi-page style APIs are exercised twice to prove ordering and
    # per-invocation values; everything else once.
    markers = ("file_list", "get_list", "search", "scan", "dirsize", "page")
    return 2 if any(m in fn_name for m in markers) else 1


def generate_function(fn: dict, protos: dict[int, dict]) -> list[str]:
    lines = [fn_signature(fn) + " {", "    uint64_t h = mock_hash_start(0x%08xu);" % fn["fn_id"]]

    first_string_var: str | None = None
    for i, a in enumerate(fn["args"]):
        var = f"arg{i}"
        if a["kind"] == "value":
            if a["type"] == "string" and first_string_var is None:
                first_string_var = var
            lines.append(f"    h = {hash_arg_expr(a, var)};")
        elif a["kind"] == "inout":
            lines.append(f"    h = {inout_hash_expr(a, var)};")
        elif a["kind"] == "string_array":
            count_var = f"arg{a['count_arg']}"
            lines.append(f"    {{")
            lines.append(f"        int32_t mock_n = (int32_t){count_var};")
            lines.append("        if (mock_n < 0) mock_n = 0;")
            lines.append("        if (mock_n > 4096) mock_n = 4096;")
            lines.append("        h = mock_hash_u64(h, (uint64_t)mock_n);")
            lines.append(f"        for (int32_t mock_i = 0; mock_i < mock_n; ++mock_i)")
            lines.append(f"            h = mock_hash_bytes(h, {var} ? {var}[mock_i] : NULL);")
            lines.append("    }")
        elif a["kind"] == "ptr":
            lines.append(f"    h = mock_hash_u64(h, {NULL_MARK}); /* void* is opaque */")
        elif a["kind"] == "callback":
            proto = protos.get(a["proto"])
            if proto is None:
                raise SystemExit(f"{fn['name']}: callback proto {a['proto']} not defined")
            lines.extend(generate_callback_block(fn, i, proto, callback_repetitions(fn["name"])))
        else:
            raise SystemExit(f"{fn['name']}: unsupported arg kind {a['kind']!r}")

    # Inout write-back uses a seed independent of the evolving h for the
    # first argument, then evolves; still fully deterministic.
    for i in fn.get("inout", []):
        a = fn["args"][i]
        lines.extend(inout_update_lines(a, f"arg{i}", f"h ^ 0x{fn['fn_id']:08x}ull"))

    ret = fn["ret"]
    kind = ret["kind"]
    if kind == "void":
        pass
    elif kind == "free_str":
        first = first_string_var if first_string_var else "NULL"
        lines.append(
            f'    return mock_make_heap_string("mock-freestr", "{fn["name"]}", h, {first});'
        )
    elif kind == "value":
        t = ret["type"]
        if t in ("i32", "int"):
            lines.append("    return (int32_t)(h ^ (h >> 32));")
        elif t == "u32":
            lines.append("    return (uint32_t)(h ^ (h >> 32));")
        elif t == "i64":
            lines.append("    return (int64_t)h;")
        elif t == "u64":
            lines.append("    return (uint64_t)h;")
        elif t == "bool":
            lines.append("    return (h & 1ull) != 0;")
        elif t == "f32":
            lines.append("    return (float)((int32_t)(h & 0xffffu) - 32768) / 128.0f;")
        elif t == "f64":
            lines.append(
                "    return (double)((int64_t)(h & 0xffffffu) - 8388608) / 1024.0;"
            )
        elif t == "string":
            first = first_string_var if first_string_var else "NULL"
            lines.append(
                f'    return mock_make_static_string("mock-string", "{fn["name"]}", h, {first});'
            )
        else:
            raise SystemExit(f"{fn['name']}: unsupported return type {t!r}")
    else:
        raise SystemExit(f"{fn['name']}: unsupported return kind {kind!r}")

    lines.append("}")
    lines.append("")
    return lines


def generate(api: dict) -> str:
    protos = {p["proto_id"]: p for p in api["protos"]}
    out: list[str] = []
    out += [
        "/*",
        " * AUTO-GENERATED by tools/gen_mock_abi.py -- DO NOT EDIT.",
        " *",
        f" * Source: common/api.json ({len(api['funcs'])} funcs, "
        f"{len(api['protos'])} protos)",
        " * Target: x86_64 shared library (tests/mock/mock_abi_build.sh).",
        " *",
        " * Behaviour contract (T18 phase 1):",
        " *   - every result is a pure function of (fn_id, argument values,",
        " *     initial inout values, mock callback return values);",
        " *   - no global state, no environment, no time, no randomness;",
        " *   - FreeStr returns are malloc()ed; plain string returns use a",
        " *     thread-local buffer and must never be free()d;",
        " *   - inout pointers are written back deterministically;",
        " *   - each callback pointer is called once, or twice for multi-page",
        " *     list/search/scan/dirsize APIs; string-returning callbacks are",
        " *     called with the proto signature and their result is folded into",
        " *     the return hash but never freed (the callback owns it).",
        " */",
        "",
        "#include <stdint.h>",
        "#include <stdbool.h>",
        "#include <stddef.h>",
        "#include <stdlib.h>",
        "#include <string.h>",
        "#include <stdio.h>",
        "#include <inttypes.h>",
        "",
        "#if defined(__GNUC__)",
        '# define MOCK_EXPORT __attribute__((visibility("default")))',
        "#else",
        "# define MOCK_EXPORT",
        "#endif",
        "",
        f"#define MOCK_NULL_MARK {NULL_MARK}",
        "",
        "static uint64_t mock_hash_start(uint32_t fn_id)",
        "{",
        "    uint64_t h = 1469598103934665603ull;",
        "    h ^= (uint64_t)fn_id;",
        f"    h *= {FNV_PRIME};",
        "    return h;",
        "}",
        "",
        "static uint64_t mock_hash_u64(uint64_t h, uint64_t v)",
        "{",
        "    for (int i = 0; i < 8; ++i) {",
        "        h ^= (unsigned char)((v >> (i * 8)) & 0xffu);",
        f"        h *= {FNV_PRIME};",
        "    }",
        "    return h;",
        "}",
        "",
        "static uint64_t mock_hash_i64(uint64_t h, int64_t v)",
        "{",
        "    return mock_hash_u64(h, (uint64_t)v);",
        "}",
        "",
        "static uint64_t mock_hash_f32(uint64_t h, float v)",
        "{",
        "    uint32_t bits = 0;",
        "    memcpy(&bits, &v, sizeof(bits));",
        "    return mock_hash_u64(h, (uint64_t)bits);",
        "}",
        "",
        "static uint64_t mock_hash_f64(uint64_t h, double v)",
        "{",
        "    uint64_t bits = 0;",
        "    memcpy(&bits, &v, sizeof(bits));",
        "    return mock_hash_u64(h, bits);",
        "}",
        "",
        "static uint64_t mock_hash_bytes(uint64_t h, const char *s)",
        "{",
        "    if (!s) {",
        f"        return mock_hash_u64(h, {NULL_MARK});",
        "    }",
        "    size_t n = strlen(s);",
        "    h = mock_hash_u64(h, (uint64_t)n);",
        "    for (size_t i = 0; i < n; ++i) {",
        "        h ^= (unsigned char)s[i];",
        f"        h *= {FNV_PRIME};",
        "    }",
        "    return h;",
        "}",
        "",
        "static void mock_append_suffix(char *dst, size_t cap, const char *first)",
        "{",
        "    size_t n = 0;",
        "    if (first) {",
        "        n = strlen(first);",
        "        if (n > 96) n = 96;",
        "    }",
        "    if (n == 0) {",
        "        dst[0] = '\\0';",
        "        return;",
        "    }",
        "    if (n + 2 > cap) n = cap > 2 ? cap - 2 : 0;",
        "    dst[0] = ':';",
        "    memcpy(dst + 1, first, n);",
        "    dst[n + 1] = '\\0';",
        "}",
        "",
        "static char *mock_make_heap_string(const char *kind, const char *name,",
        "                                   uint64_t h, const char *first)",
        "{",
        "    char suffix[104];",
        "    mock_append_suffix(suffix, sizeof(suffix), first);",
        "    size_t cap = strlen(kind) + strlen(name) + strlen(suffix) + 64;",
        "    char *out = (char *)malloc(cap);",
        "    if (!out) return NULL;",
        '    snprintf(out, cap, "%s:%s:%016" PRIx64 "%s", kind, name, h, suffix);',
        "    return out;",
        "}",
        "",
        "static const char *mock_make_static_string(const char *kind, const char *name,",
        "                                           uint64_t h, const char *first)",
        "{",
        "    static _Thread_local char buf[1024];",
        "    char suffix[104];",
        "    mock_append_suffix(suffix, sizeof(suffix), first);",
        '    snprintf(buf, sizeof(buf), "%s:%s:%016" PRIx64 "%s",',
        "             kind, name, h, suffix);",
        "    return buf;",
        "}",
        "",
        "/* ------------------------------------------------------------------ */",
        "/* callback proto typedefs                                             */",
        "/* ------------------------------------------------------------------ */",
        "",
    ]
    for p in api["protos"]:
        out.append(proto_typedef(p))
    out.append("")
    out.append("/* ------------------------------------------------------------------ */")
    out.append("/* exported functions                                                 */")
    out.append("/* ------------------------------------------------------------------ */")
    out.append("")
    for f in api["funcs"]:
        out.extend(generate_function(f, protos))

    return "\n".join(out)


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--api", type=Path, default=DEFAULT_API)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--check", action="store_true", help="fail if output is stale")
    ap.add_argument("--stats", action="store_true", help="print counts and exit")
    args = ap.parse_args(argv)

    api = load_api(args.api)
    text = generate(api)
    digest = hashlib.sha256(text.encode("utf-8")).hexdigest()
    stats = {
        "funcs": len(api["funcs"]),
        "protos": len(api["protos"]),
        "callback_funcs": sum(1 for f in api["funcs"] if f.get("callbacks")),
        "callback_args": sum(
            1 for f in api["funcs"] for a in f["args"] if a["kind"] == "callback"
        ),
        "free_str_returns": sum(1 for f in api["funcs"] if f["ret"]["kind"] == "free_str"),
        "sha256": digest,
        "bytes": len(text.encode("utf-8")),
    }
    if args.stats:
        print(json.dumps(stats, sort_keys=True))
        return 0

    if args.check:
        if not args.out.exists():
            print(f"gen_mock_abi: missing {args.out}", file=sys.stderr)
            return 1
        old = args.out.read_text(encoding="utf-8")
        if old != text:
            print(
                f"gen_mock_abi: {args.out} is stale; run tools/gen_mock_abi.py",
                file=sys.stderr,
            )
            return 1
        print(
            f"gen_mock_abi: ok ({stats['funcs']} funcs, {stats['protos']} protos, "
            f"sha256 {digest[:16]}...)"
        )
        return 0

    args.out.parent.mkdir(parents=True, exist_ok=True)
    tmp = args.out.with_name(args.out.name + ".tmp")
    tmp.write_text(text, encoding="utf-8")
    tmp.replace(args.out)
    print(
        f"gen_mock_abi: wrote {args.out} "
        f"({stats['funcs']} funcs, {stats['protos']} protos, {stats['bytes']} bytes)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
