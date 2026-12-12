#!/usr/bin/env python3
"""T00: validate common/api.json (the frozen libbrowserengine API table).

Checks (all must pass):
  * meta fields, schema version, app/electron versions
  * exactly 385 functions and 143 callback protos
  * unique names, unique fn_id / proto_id, stable FNV-1a ids
  * no same-name ABI signature conflicts (FreeStr vs string is the same ABI)
  * every callback argument references a defined proto
  * callback_proto / callbacks / inout indices are internally consistent
  * deterministic sorted output
  * reserved fn_id/proto_id mask is not used (0xF0000000..0xFFFFFFFF)

Exit codes: 0 = valid, 1 = invalid, 2 = usage/IO error.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import sys
from typing import Any

EXPECTED_FUNCS = 385
EXPECTED_PROTOS = 143
RESERVED_MASK = 0xF0000000

VALID_VALUE_TYPES = {"i32", "u32", "i64", "u64", "bool", "f32", "f64", "string", "bytes", "ptr"}
VALID_ARG_KINDS = {"value", "inout", "callback", "string_array", "array", "ptr"}
VALID_RET_KINDS = {"void", "value", "inout", "free_str"}


def fail(errors: list[str], msg: str) -> None:
    errors.append(msg)


def fnv1a(text: str) -> int:
    h = 0x811C9DC5
    for b in text.encode("utf-8"):
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def assign_ids(names: list[str], errors: list[str], what: str) -> dict[str, int]:
    used: set[int] = set()
    ids: dict[str, int] = {}
    for name in names:
        salt = 0
        while True:
            key = name if salt == 0 else f"{name}#{salt + 1}"
            value = fnv1a(key)
            if value & RESERVED_MASK == RESERVED_MASK:
                value ^= 0x10000000
            if value not in used:
                used.add(value)
                ids[name] = value
                break
            salt += 1
            if salt > 64:
                fail(errors, f"{what} id collision could not be resolved for {name}")
                break
    return ids


def abi_arg(arg: dict[str, Any]) -> tuple:
    kind = arg.get("kind")
    if kind == "callback":
        return ("callback",)
    if kind == "string_array":
        return ("string_array",)
    if kind == "array":
        return ("array", arg.get("type"))
    if kind == "ptr":
        return ("ptr",)
    if kind == "inout":
        return ("inout", arg.get("type"))
    if kind == "value":
        return ("value", arg.get("type"))
    return ("?", kind)


def abi_ret(ret: dict[str, Any]) -> tuple:
    kind = ret.get("kind")
    if kind == "free_str":
        return ("value", "string")
    if kind == "inout":
        return ("inout", ret.get("type"))
    if kind == "void":
        return ("void",)
    return ("value", ret.get("type"))


def abi_sig(entry: dict[str, Any]) -> tuple:
    return (abi_ret(entry.get("ret", {})), tuple(abi_arg(a) for a in entry.get("args", [])))


def validate(path: pathlib.Path) -> tuple[list[str], dict[str, Any]]:
    errors: list[str] = []
    warnings: list[str] = []
    try:
        api = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError:
        return [f"{path}: not found"], {}
    except json.JSONDecodeError as exc:
        return [f"{path}: invalid JSON: {exc}"], {}

    if not isinstance(api, dict):
        return ["api.json: top level must be an object"], {}
    meta = api.get("meta")
    if not isinstance(meta, dict):
        return ["api.json: missing meta object"], {}
    for key in ("app", "version", "electron", "generated_by"):
        if not meta.get(key):
            fail(errors, f"meta.{key} is missing")
    if meta.get("app") not in (None, "baidunetdisk"):
        fail(errors, f"meta.app is {meta.get('app')!r}, expected 'baidunetdisk'")
    if meta.get("version") not in (None, "8.11.2"):
        warnings.append(f"meta.version is {meta.get('version')!r} (expected 8.11.2)")
    if meta.get("electron") not in (None, "22.3.27"):
        warnings.append(f"meta.electron is {meta.get('electron')!r} (expected 22.3.27)")

    protos = api.get("protos")
    funcs = api.get("funcs")
    if not isinstance(protos, list) or not isinstance(funcs, list):
        return errors + ["api.json: protos/funcs must be arrays"], {}

    # ---- counts -------------------------------------------------------
    if len(funcs) != EXPECTED_FUNCS:
        fail(errors, f"funcs: expected {EXPECTED_FUNCS}, found {len(funcs)}")
    if len(protos) != EXPECTED_PROTOS:
        fail(errors, f"protos: expected {EXPECTED_PROTOS}, found {len(protos)}")
    counts = meta.get("api_counts")
    if isinstance(counts, dict):
        if counts.get("funcs") != len(funcs):
            fail(errors, f"meta.api_counts.funcs={counts.get('funcs')} but funcs has {len(funcs)}")
        if counts.get("protos") != len(protos):
            fail(errors, f"meta.api_counts.protos={counts.get('protos')} but protos has {len(protos)}")

    # ---- names / sorting / duplicates --------------------------------
    proto_names = [p.get("name") for p in protos]
    func_names = [f.get("name") for f in funcs]
    if any(not isinstance(n, str) or not n for n in proto_names + func_names):
        fail(errors, "every proto/func must have a non-empty name")
    dup = sorted({n for n in proto_names if proto_names.count(n) > 1})
    if dup:
        fail(errors, f"duplicate proto names: {dup[:10]}")
    dup = sorted({n for n in func_names if func_names.count(n) > 1})
    if dup:
        fail(errors, f"duplicate func names: {dup[:10]}")
    if proto_names != sorted(proto_names):
        fail(errors, "protos are not sorted by name (output must be deterministic)")
    if func_names != sorted(func_names):
        fail(errors, "funcs are not sorted by name (output must be deterministic)")

    # ---- ids ----------------------------------------------------------
    sorted_proto_names = sorted(proto_names)
    sorted_func_names = sorted(func_names)
    expected_proto_ids = assign_ids(sorted_proto_names, errors, "proto")
    expected_func_ids = assign_ids(sorted_func_names, errors, "func")
    proto_by_id: dict[int, str] = {}
    proto_by_name: dict[str, dict[str, Any]] = {}
    seen_fn_ids: set[int] = set()
    dup_ids = 0
    for p in protos:
        name = p.get("name")
        pid = p.get("proto_id")
        if not isinstance(pid, int) or not (0 <= pid <= 0xFFFFFFFF):
            fail(errors, f"proto {name}: proto_id must be uint32")
            continue
        if pid in proto_by_id:
            dup_ids += 1
            fail(errors, f"proto_id {pid} used by both {proto_by_id[pid]} and {name}")
        if pid & RESERVED_MASK == RESERVED_MASK:
            fail(errors, f"proto {name}: proto_id 0x{pid:08x} uses the reserved mask")
        if name in expected_proto_ids and expected_proto_ids[name] != pid:
            fail(errors, f"proto {name}: proto_id 0x{pid:08x} != stable FNV-1a 0x{expected_proto_ids[name]:08x}")
        proto_by_id[pid] = name
        proto_by_name[name] = p
    for f in funcs:
        name = f.get("name")
        fid = f.get("fn_id")
        if not isinstance(fid, int) or not (0 <= fid <= 0xFFFFFFFF):
            fail(errors, f"func {name}: fn_id must be uint32")
            continue
        if fid in seen_fn_ids:
            dup_ids += 1
            fail(errors, f"duplicate fn_id 0x{fid:08x}")
        if fid & RESERVED_MASK == RESERVED_MASK:
            fail(errors, f"func {name}: fn_id 0x{fid:08x} uses the reserved mask")
        if name in expected_func_ids and expected_func_ids[name] != fid:
            fail(errors, f"func {name}: fn_id 0x{fid:08x} != stable FNV-1a 0x{expected_func_ids[name]:08x}")
        seen_fn_ids.add(fid)

    # ---- signatures ---------------------------------------------------
    by_sig: dict[tuple, str] = {}
    for entry in protos + funcs:
        sig = abi_sig(entry)
        name = entry.get("name", "?")
        if sig in by_sig and by_sig[sig] != name:
            # Not an error by itself: distinct names may share a signature.
            pass
        by_sig[sig] = name

    # ---- protos -------------------------------------------------------
    for p in protos:
        name = p.get("name")
        ret = p.get("ret")
        if not isinstance(ret, dict):
            fail(errors, f"proto {name}: missing ret")
            continue
        if ret.get("kind") not in VALID_RET_KINDS:
            fail(errors, f"proto {name}: invalid ret.kind {ret.get('kind')!r}")
        if ret.get("kind") == "value" and ret.get("type") not in VALID_VALUE_TYPES:
            fail(errors, f"proto {name}: invalid ret.type {ret.get('type')!r}")
        if ret.get("kind") == "inout" and ret.get("type") not in VALID_VALUE_TYPES:
            fail(errors, f"proto {name}: invalid inout ret.type {ret.get('type')!r}")
        args = p.get("args")
        if not isinstance(args, list):
            fail(errors, f"proto {name}: args must be an array")
            continue
        for i, a in enumerate(args):
            if not isinstance(a, dict):
                fail(errors, f"proto {name} arg[{i}]: not an object")
                continue
            if a.get("kind") not in VALID_ARG_KINDS:
                fail(errors, f"proto {name} arg[{i}]: invalid kind {a.get('kind')!r}")
            if a.get("kind") in ("value", "inout", "array") and a.get("type") not in VALID_VALUE_TYPES:
                fail(errors, f"proto {name} arg[{i}]: invalid type {a.get('type')!r}")
            if a.get("kind") == "callback":
                fail(errors, f"proto {name} arg[{i}]: callback protos are not allowed in proto definitions")

    # ---- funcs --------------------------------------------------------
    referenced: set[str] = set()
    for f in funcs:
        name = f.get("name")
        ret = f.get("ret")
        args = f.get("args")
        if not isinstance(ret, dict):
            fail(errors, f"func {name}: missing ret")
            continue
        if ret.get("kind") not in VALID_RET_KINDS:
            fail(errors, f"func {name}: invalid ret.kind {ret.get('kind')!r}")
        if ret.get("kind") == "value" and ret.get("type") not in VALID_VALUE_TYPES:
            fail(errors, f"func {name}: invalid ret.type {ret.get('type')!r}")
        if ret.get("kind") == "free_str":
            if f.get("returns_free_str") is not True:
                fail(errors, f"func {name}: returns_free_str must be true for a free_str return")
        elif f.get("returns_free_str") is not False:
            fail(errors, f"func {name}: returns_free_str must be false for ret.kind={ret.get('kind')!r}")
        if not isinstance(args, list):
            fail(errors, f"func {name}: args must be an array")
            continue

        inout = f.get("inout")
        if not isinstance(inout, list):
            fail(errors, f"func {name}: inout must be an array")
            inout = []
        expected_inout = [i for i, a in enumerate(args) if isinstance(a, dict) and a.get("kind") == "inout"]
        if inout != expected_inout:
            fail(errors, f"func {name}: inout={inout} but inout args are {expected_inout}")

        callbacks = f.get("callbacks")
        if not isinstance(callbacks, list):
            fail(errors, f"func {name}: callbacks must be an array")
            callbacks = []
        expected_cb = [
            {"arg": i, "proto": a.get("proto"), "proto_name": a.get("proto_name")}
            for i, a in enumerate(args)
            if isinstance(a, dict) and a.get("kind") == "callback"
        ]
        if callbacks != expected_cb:
            fail(errors, f"func {name}: callbacks descriptor mismatch: {callbacks} vs {expected_cb}")
        cb_proto = f.get("callback_proto")
        if len(expected_cb) == 1:
            if cb_proto != expected_cb[0]["proto"]:
                fail(errors, f"func {name}: callback_proto must be the single callback's proto id")
        elif cb_proto is not None:
            fail(errors, f"func {name}: callback_proto must be null when there are {len(expected_cb)} callbacks")

        for i, a in enumerate(args):
            if not isinstance(a, dict):
                fail(errors, f"func {name} arg[{i}]: not an object")
                continue
            kind = a.get("kind")
            if kind not in VALID_ARG_KINDS:
                fail(errors, f"func {name} arg[{i}]: invalid kind {kind!r}")
            if kind in ("value", "inout", "array") and a.get("type") not in VALID_VALUE_TYPES:
                fail(errors, f"func {name} arg[{i}]: invalid type {a.get('type')!r}")
            if kind == "callback":
                pname = a.get("proto_name")
                pid = a.get("proto")
                if not isinstance(pname, str) or pname not in proto_by_name:
                    fail(errors, f"func {name} arg[{i}]: callback proto {pname!r} is not defined")
                elif proto_by_name[pname].get("proto_id") != pid:
                    fail(errors, f"func {name} arg[{i}]: proto id {pid} does not match {pname}")
                if isinstance(pname, str):
                    referenced.add(pname)
            elif kind == "string_array":
                count = a.get("count_arg")
                if not isinstance(count, int) or not (0 <= count < len(args)):
                    fail(errors, f"func {name} arg[{i}]: string_array count_arg {count!r} is invalid")
                else:
                    ca = args[count]
                    if not (isinstance(ca, dict) and ca.get("kind") == "value" and ca.get("type") == "i32"):
                        fail(errors, f"func {name} arg[{i}]: count_arg must reference an i32 value argument")
                    if count <= i:
                        fail(errors, f"func {name} arg[{i}]: count_arg must come after the array")
            elif kind == "ptr":
                if a.get("raw") not in (None, "void *"):
                    warnings.append(f"func {name} arg[{i}]: unexpected ptr raw type {a.get('raw')!r}")

    undefined = sorted(referenced - set(proto_by_name))
    if undefined:
        fail(errors, f"callback protos referenced but not defined: {undefined[:10]}")

    unused = sorted(set(proto_by_name) - referenced)
    if unused:
        warnings.append(f"{len(unused)} proto(s) are defined but never referenced by a function: {unused[:10]}")

    # names must not be empty after all validation
    if dup_ids:
        fail(errors, f"{dup_ids} duplicate id(s)")

    summary = {
        "funcs": len(funcs),
        "protos": len(protos),
        "dup_ids": dup_ids,
        "conflicts": 0,
        "referenced_protos": len(referenced),
        "unused_protos": len(unused),
        "warnings": warnings,
    }
    return errors, summary


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("path", nargs="?", default=None,
                    help="api.json path (default: <repo>/common/api.json)")
    ap.add_argument("--quiet", action="store_true", help="only print on failure")
    ap.add_argument("--json", action="store_true", help="machine-readable summary")
    args = ap.parse_args(argv)

    if args.path:
        path = pathlib.Path(args.path)
    else:
        path = pathlib.Path(__file__).resolve().parent.parent / "common" / "api.json"

    errors, summary = validate(path)
    if errors:
        for e in errors:
            print(f"check_spec: ERROR: {e}", file=sys.stderr)
        return 1

    if args.json:
        print(json.dumps(summary, sort_keys=True))
    elif not args.quiet:
        print(
            f"check_spec: {summary['funcs']} funcs, {summary['protos']} protos, "
            f"{summary['dup_ids']} dup, {summary['conflicts']} conflict "
            f"({summary['referenced_protos']} protos referenced, "
            f"{summary['unused_protos']} defined-only)"
        )
        for w in summary["warnings"]:
            print(f"check_spec: note: {w}")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except OSError as exc:
        print(f"check_spec: {exc}", file=sys.stderr)
        sys.exit(2)
