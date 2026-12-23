#!/usr/bin/env python3
"""Generate the loong64 Weft shim (libbrowserengine.so) from common/api.json.

The generated C file exports the exact 385 browser_engine_* names Koffi binds,
then forwards every call through a Weft wrapper stub in the same process.
There is no wire protocol, no server process and no value serialization.

Determinism: functions sorted by fn_id, protos sorted by proto_id, no
timestamps; output is byte-identical for identical api.json.
"""
from __future__ import annotations

import argparse
import fcntl
import json
import os
import pathlib
import re
import sys
from typing import Any

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_API = ROOT.parent / "rpc-bridge" / "common" / "api.json"
DEFAULT_OUT = ROOT / "generated"
EXPECTED_FUNCS = 385
EXPECTED_PROTOS = 143

VALUE_CTYPE = {
    "i32": "int32_t",
    "u32": "uint32_t",
    "i64": "int64_t",
    "u64": "uint64_t",
    "bool": "bool",
    "f32": "float",
    "f64": "double",
    "string": "const char *",
}
INOUT_CTYPE = {
    "i32": "int32_t *",
    "u32": "uint32_t *",
    "i64": "int64_t *",
    "u64": "uint64_t *",
    "bool": "bool *",
    "f32": "float *",
    "f64": "double *",
    "string": "const char *",
    "void": "void *",
}
WEFT_LETTER = {
    "i32": "i",
    "u32": "I",
    "i64": "l",
    "u64": "L",
    "bool": "B",
    "f32": "f",
    "f64": "d",
    "string": "p",
}


def macro_suffix(name: str) -> str:
    out = re.sub(r"[^A-Za-z0-9_]", "_", name).upper()
    if not out or out[0].isdigit():
        out = "_" + out
    return out


def cb_typedef_name(proto: dict[str, Any]) -> str:
    return "weft_cb_" + macro_suffix(proto["name"])


def proto_by_id(api: dict[str, Any]) -> dict[int, dict[str, Any]]:
    return {int(p["proto_id"]): p for p in api["protos"]}


def ret_ctype(ret: dict[str, Any]) -> str:
    kind = ret.get("kind")
    if kind == "void":
        return "void"
    if kind == "free_str":
        return "char *"
    if kind == "value":
        t = ret.get("type")
        if t not in VALUE_CTYPE:
            raise ValueError(f"unsupported return type {t!r}")
        return VALUE_CTYPE[t]
    if kind == "inout":
        # Only appears on a callback proto: inout(string) is a const char*.
        t = ret.get("type")
        if t == "string":
            return "const char *"
    raise ValueError(f"unsupported return kind {ret!r}")


def arg_ctype(arg: dict[str, Any], protos: dict[int, dict[str, Any]]) -> str:
    kind = arg.get("kind")
    if kind == "value":
        t = arg.get("type")
        if t not in VALUE_CTYPE:
            raise ValueError(f"unsupported arg value type {t!r}")
        return VALUE_CTYPE[t]
    if kind == "inout":
        t = arg.get("type")
        if t not in INOUT_CTYPE:
            raise ValueError(f"unsupported inout type {t!r}")
        return INOUT_CTYPE[t]
    if kind == "callback":
        pid = arg.get("proto")
        if pid not in protos:
            raise ValueError(f"unknown callback proto {pid!r}")
        return cb_typedef_name(protos[pid])
    if kind == "string_array":
        return "char **"
    if kind == "ptr":
        return "void *"
    raise ValueError(f"unsupported arg kind {arg!r}")


def weft_letter_type(t: Any) -> str:
    if t in WEFT_LETTER:
        return WEFT_LETTER[t]
    raise ValueError(f"unsupported Weft value type {t!r}")


def weft_sig_for_ret(ret: dict[str, Any]) -> str:
    kind = ret.get("kind")
    if kind == "void":
        return "v"
    if kind == "free_str":
        return "p"
    if kind == "value":
        return weft_letter_type(ret.get("type"))
    if kind == "inout" and ret.get("type") == "string":
        return "p"
    raise ValueError(f"unsupported Weft return {ret!r}")


def weft_sig_for_arg(arg: dict[str, Any]) -> str:
    kind = arg.get("kind")
    if kind == "value":
        return weft_letter_type(arg.get("type"))
    if kind == "inout":
        return "p"
    if kind == "callback":
        return "p"
    if kind in ("string_array", "ptr"):
        return "p"
    raise ValueError(f"unsupported Weft arg {arg!r}")


def func_weft_sig(fn: dict[str, Any]) -> str:
    args = "".join(weft_sig_for_arg(a) for a in fn["args"]) or "v"
    return weft_sig_for_ret(fn["ret"]) + "F" + args


def proto_weft_sig(proto: dict[str, Any]) -> str:
    args = "".join(weft_sig_for_arg(a) for a in proto["args"]) or "v"
    return weft_sig_for_ret(proto["ret"]) + "F" + args


def fallback_ret(ret: dict[str, Any]) -> str:
    if ret.get("kind") == "void":
        return "return;"
    if ret.get("kind") == "free_str":
        return "return NULL;"
    if ret.get("kind") == "value" and ret.get("type") == "string":
        return 'return "";'
    if ret.get("kind") == "value" and ret.get("type") == "bool":
        return "return false;"
    return "return 0;"


def render(api: dict[str, Any]) -> str:
    funcs = sorted(api["funcs"], key=lambda f: int(f["fn_id"]))
    protos = sorted(api["protos"], key=lambda p: int(p["proto_id"]))
    pmap = proto_by_id(api)
    if len(funcs) != EXPECTED_FUNCS or len(protos) != EXPECTED_PROTOS:
        raise ValueError(
            f"expected {EXPECTED_FUNCS} funcs/{EXPECTED_PROTOS} protos, "
            f"got {len(funcs)}/{len(protos)}")

    L: list[str] = []
    L.append("/* AUTO-GENERATED by tools/gen_shim.py; DO NOT EDIT. */")
    L.append(f"/* {len(funcs)} browser_engine_* exports, {len(protos)} callback protos. */")
    L.append("")
    L.append("#define _GNU_SOURCE 1")
    L.append("#include <stdbool.h>")
    L.append("#include <stdint.h>")
    L.append("#include <stddef.h>")
    L.append("#include <string.h>")
    L.append('#include "runtime/weft_runtime.h"')
    L.append("")
    L.append("/* ---- callback prototypes ------------------------------------- */")
    for p in protos:
        ret = ret_ctype(p["ret"])
        args = ", ".join(arg_ctype(a, pmap) for a in p["args"]) or "void"
        L.append(f"typedef {ret} (*{cb_typedef_name(p)})({args});")
    L.append("")
    L.append("/* ---- callback proto id -> Weft signature ---------------------- */")
    L.append("typedef struct { uint32_t id; const char *sig; } weft_cb_desc;")
    L.append("static const weft_cb_desc g_cb_descs[] = {")
    for p in protos:
        pid = int(p["proto_id"])
        sig = proto_weft_sig(p)
        L.append(f'    {{ 0x{pid:08X}u, "{sig}" }}, /* {p["name"]} */')
    L.append("};")
    L.append("")
    L.append("const char *weft_generated_cb_sig(uint32_t proto_id) {")
    L.append("    for (size_t i = 0; i < sizeof(g_cb_descs) / sizeof(g_cb_descs[0]); i++) {")
    L.append("        if (g_cb_descs[i].id == proto_id) return g_cb_descs[i].sig;")
    L.append("    }")
    L.append("    return NULL;")
    L.append("}")
    L.append("")
    L.append("/* ---- wrappers ------------------------------------------------- */")
    for f in funcs:
        name = f["name"]
        sig = func_weft_sig(f)
        ret = ret_ctype(f["ret"])
        args = f["args"]
        arg_decls = ", ".join(
            f"{arg_ctype(a, pmap)} arg{i}" for i, a in enumerate(args)) or "void"
        fn_type_name = "weft_fn_" + macro_suffix(name)
        arg_types = ", ".join(arg_ctype(a, pmap) for a in args) or "void"
        L.append("")
        L.append(f"/* {name}: Weft signature {sig} */")
        L.append(f"typedef {ret} (*{fn_type_name})({arg_types});")
        L.append('__attribute__((visibility("default")))')
        L.append(f"{ret} {name}({arg_decls})")
        L.append("{")
        L.append("    if (!weft_rt_ensure()) {")
        L.append(f"        {fallback_ret(f['ret'])}")
        L.append("    }")
        for i, a in enumerate(args):
            if a.get("kind") != "callback":
                continue
            pid = int(a["proto"])
            proto = pmap[pid]
            csig = proto_weft_sig(proto)
            L.append("    {")
            L.append("        void *cbp = NULL;")
            L.append("        _Static_assert(sizeof(cbp) == sizeof(arg%d)," % i)
            L.append('                       "callback pointer size mismatch");')
            L.append(f"        memcpy(&cbp, &arg{i}, sizeof cbp);")
            L.append(f"        if (cbp) weft_rt_register_cb(cbp, 0x{pid:08X}u, \"{csig}\");")
            L.append("    }")
        L.append("    static void *stub = NULL;")
        L.append("    if (!stub) {")
        L.append(f"        void *p = weft_rt_resolve(\"{name}\", \"{sig}\");")
        L.append("        if (!p) {")
        L.append(f"            {fallback_ret(f['ret'])}")
        L.append("        }")
        L.append("        __atomic_store_n(&stub, p, __ATOMIC_RELEASE);")
        L.append("    }")
        L.append("    void *p = __atomic_load_n(&stub, __ATOMIC_ACQUIRE);")
        call_args = ", ".join(f"arg{i}" for i in range(len(args)))
        if ret == "void":
            L.append(f"    (({fn_type_name})p)({call_args});")
        else:
            L.append(f"    return (({fn_type_name})p)({call_args});")
        L.append("}")
    L.append("")
    return "\n".join(L)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--api", default=str(DEFAULT_API))
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--check", action="store_true")
    args = ap.parse_args()

    api = json.loads(pathlib.Path(args.api).read_text())
    text = render(api)
    out = pathlib.Path(args.out)
    out.mkdir(parents=True, exist_ok=True)
    target = out / "weft_shim.c"
    if args.check:
        if not target.exists() or target.read_text() != text:
            print("gen_shim: generated/weft_shim.c is out of date", file=sys.stderr)
            return 1
        print("gen_shim: up to date")
        return 0
    lock = out / ".gen_shim.lock"
    with open(lock, "w") as lf:
        fcntl.flock(lf, fcntl.LOCK_EX)
        tmp = out / f"weft_shim.c.tmp.{os.getpid()}"
        tmp.write_text(text)
        os.replace(tmp, target)
    print(f"gen_shim: wrote {target} ({len(text.splitlines())} lines)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
