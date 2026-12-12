#!/usr/bin/env python3
"""Generate rpcprobe cases for every api.json function and callback proto.

T18 phase 1 owns tests/cases/T18/*.json.  This generator is the only writer;
it derives everything from common/api.json (no hand-written API tables).

Case catalogue
--------------
function case            <fn_name>__<n>.json
callback-focused case    <fn_name>__cb<arg_index>.json
callback-proto case      proto__<proto_name>__0.json     (all 143 protos)

The callback-proto cases cover the two protos that no function references
(`browserEngineBackupDirStateCallback`, `sestonDragCallback`) as well as
giving every proto a direct callback-signature case.

Usage
-----
    python3 tools/gen_cases.py --out tests/cases/T18
    python3 tools/gen_cases.py --check
    python3 tools/gen_cases.py --stats
"""

from __future__ import annotations

import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_API = ROOT / "common" / "api.json"
DEFAULT_OUT = ROOT / "tests" / "cases" / "T18"

SCHEMA_VERSION = 1
GENERATOR = "tools/gen_cases.py"

# Boundary value palettes.  Values rotate per argument index and case index,
# so a function with several arguments sees several boundary values without
# materialising the full cross product.
PALETTES = {
    "i32": [0, -1, 2147483647, -2147483648, 42, -123456789],
    "int": [0, -1, 2147483647, -2147483648, 42, -123456789],
    "u32": [0, 1, 4294967295, 2147483648, 1234567890],
    "i64": [0, -1, 9223372036854775807, -9223372036854775808,
            42, -1234567890123],
    "u64": [0, 1, 18446744073709551615, 9223372036854775808,
            12345678901234567890],
    "bool": [False, True],
    # NaN/Inf are encoded as the strings "nan"/"inf"/"-inf" in JSON; the
    # reader maps them back to IEEE-754 values.  -0.0 stays a JSON number.
    "f32": [0.0, -0.0, 1.5, "nan", "inf", "-inf",
            3.4028234663852886e38, -1.1754943508222875e-38],
    "f64": [0.0, -0.0, 1.5, "nan", "inf", "-inf",
            1.7976931348623157e308, 5e-324],
}

STRINGS = [
    "",
    "a",
    "hello world",
    "中文-UTF-8-测试/路径",
    "nul\u0000inside",                       # C ABI truncates at the NUL
    "x" * 320,                                # long
    "/tmp/目录 with space?x=1&y=%20&z=😀",
    "\U0001F600\U00020000 ümlaut",           # non-BMP + combining
]

STRING_ARRAYS = [
    [],
    ["a"],
    ["a", "bb", "ccc"],
    ["中文", ""],
    ["x" * 200, "nul\u0000tail", "last"],
]


def load_api(path: Path) -> dict:
    with path.open("r", encoding="utf-8") as fh:
        return json.load(fh)


def safe_name(name: str) -> str:
    return re.sub(r"[^A-Za-z0-9_.-]", "_", name)


def types_in(fn: dict) -> set[str]:
    types: set[str] = set()
    for a in fn["args"]:
        if a["kind"] in ("value", "inout"):
            types.add(a["type"])
    return types


def cases_per_function(fn: dict) -> int:
    types = types_in(fn)
    n = 3
    if types & {"f32", "f64"}:
        n = 8  # cover the full float palette incl. NaN/Inf/-0
    elif types & {"i64", "u64"}:
        n = 4
    if any(a["kind"] == "string_array" for a in fn["args"]):
        n = max(n, len(STRING_ARRAYS))
    return n


def scalar_value(type_name: str, case_idx: int, arg_idx: int):
    palette = PALETTES[type_name]
    return palette[(case_idx * 3 + arg_idx) % len(palette)]


def arg_descriptor(fn: dict, arg_idx: int, case_idx: int, case_count: int) -> dict:
    a = fn["args"][arg_idx]
    kind = a["kind"]

    if kind == "value":
        t = a["type"]
        if t == "string":
            value = STRINGS[(case_idx * 3 + arg_idx) % len(STRINGS)]
        else:
            value = scalar_value(t, case_idx, arg_idx)
        return {"kind": "value", "type": t, "value": value}

    if kind == "inout":
        t = a["type"]
        init = scalar_value(t, case_idx, arg_idx)
        return {"kind": "inout", "type": t, "init": init}

    if kind == "string_array":
        values = STRING_ARRAYS[(case_idx * 2 + arg_idx) % len(STRING_ARRAYS)]
        return {
            "kind": "string_array",
            "count_arg": a["count_arg"],
            "values": values,
        }

    if kind == "ptr":
        # INTERFACES.md §4.5: void* is always null on the wire.
        return {"kind": "ptr", "value": None}

    if kind == "callback":
        return {
            "kind": "callback",
            "proto": a["proto"],
            "proto_name": a["proto_name"],
            "invoke": True,
        }

    raise SystemExit(f"{fn['name']}: unsupported arg kind {kind!r}")


def build_args(fn: dict, case_idx: int, case_count: int) -> list[dict]:
    args = [arg_descriptor(fn, i, case_idx, case_count) for i in range(len(fn["args"]))]
    # The string-array length argument must agree with the array contents.
    for i, a in enumerate(fn["args"]):
        if a["kind"] != "string_array":
            continue
        count = len(args[i]["values"])
        ci = a["count_arg"]
        # The count arg is always a plain value (validated below).
        if fn["args"][ci]["kind"] != "value":
            raise SystemExit(f"{fn['name']}: string_array count_arg is not a value")
        args[ci] = {
            "kind": "value",
            "type": fn["args"][ci]["type"],
            "value": count,
        }
    return args


def function_case(fn: dict, case_idx: int) -> dict:
    n = cases_per_function(fn)
    return {
        "schema": SCHEMA_VERSION,
        "generator": GENERATOR,
        "kind": "function",
        "fn": fn["name"],
        "fn_id": fn["fn_id"],
        "case": str(case_idx),
        "args": build_args(fn, case_idx, n),
    }


def callback_focus_case(fn: dict, arg_idx: int) -> dict:
    # Use the last (edge-heavy) palette index for callback cases.
    n = cases_per_function(fn)
    case = function_case(fn, n - 1)
    case["case"] = f"cb{arg_idx}"
    case["focus"] = "callback"
    case["callback_arg"] = arg_idx
    for i, a in enumerate(fn["args"]):
        if a["kind"] == "callback" and i == arg_idx:
            case["args"][i]["invoke"] = True
    return case


def proto_case(proto: dict, case_idx: int = 0) -> dict:
    args: list[dict] = []
    for i, a in enumerate(proto["args"]):
        kind = a["kind"]
        if kind == "value":
            t = a["type"]
            if t == "string":
                value = STRINGS[(case_idx * 5 + i) % len(STRINGS)]
            else:
                value = scalar_value(t, case_idx, i)
            args.append({"kind": "value", "type": t, "value": value})
        elif kind == "ptr":
            args.append({"kind": "ptr", "value": None})
        else:
            raise SystemExit(f"{proto['name']}: unsupported proto arg kind {kind!r}")
    return {
        "schema": SCHEMA_VERSION,
        "generator": GENERATOR,
        "kind": "callback_proto",
        "proto": proto["proto_id"],
        "proto_name": proto["name"],
        "case": str(case_idx),
        "args": args,
    }


def encode(obj: dict) -> str:
    return json.dumps(obj, indent=2, ensure_ascii=False, sort_keys=True) + "\n"


def generate(api: dict) -> dict[str, str]:
    files: dict[str, str] = {}

    for fn in api["funcs"]:
        n = cases_per_function(fn)
        for i in range(n):
            name = f"{fn['name']}__{i}.json"
            files[name] = encode(function_case(fn, i))
        for i, a in enumerate(fn["args"]):
            if a["kind"] == "callback":
                name = f"{fn['name']}__cb{i}.json"
                files[name] = encode(callback_focus_case(fn, i))

    for proto in api["protos"]:
        name = f"proto__{safe_name(proto['name'])}__0.json"
        if name in files:
            raise SystemExit(f"proto case filename collision: {name}")
        files[name] = encode(proto_case(proto, 0))

    return dict(sorted(files.items()))


def coverage(files: dict[str, str]) -> dict:
    funcs: set[str] = set()
    protos: set[int] = set()
    cb_cases = 0
    for name, text in files.items():
        obj = json.loads(text)
        if obj["kind"] == "function":
            funcs.add(obj["fn"])
            if any(a["kind"] == "callback" for a in obj["args"]):
                cb_cases += 1
                for a in obj["args"]:
                    if a["kind"] == "callback":
                        protos.add(a["proto"])
        elif obj["kind"] == "callback_proto":
            cb_cases += 1
            protos.add(obj["proto"])
    return {
        "cases": len(files),
        "functions": len(funcs),
        "protos": len(protos),
        "callback_cases": cb_cases,
    }


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--api", type=Path, default=DEFAULT_API)
    ap.add_argument("--out", type=Path, default=DEFAULT_OUT)
    ap.add_argument("--check", action="store_true",
                    help="verify the case directory exactly matches the generator")
    ap.add_argument("--stats", action="store_true",
                    help="print counts without writing")
    args = ap.parse_args(argv)

    api = load_api(args.api)
    files = generate(api)
    stats = coverage(files)
    stats["functions_expected"] = len(api["funcs"])
    stats["protos_expected"] = len(api["protos"])

    if stats["functions"] != stats["functions_expected"]:
        print("gen_cases: internal error: not every function is covered", file=sys.stderr)
        return 2
    if stats["protos"] != stats["protos_expected"]:
        print("gen_cases: internal error: not every proto is covered", file=sys.stderr)
        return 2

    if args.stats:
        print(json.dumps(stats, sort_keys=True))
        return 0

    if args.check:
        if not args.out.is_dir():
            print(f"gen_cases: missing case directory {args.out}", file=sys.stderr)
            return 1
        actual = {p.name for p in args.out.glob("*.json")}
        expected = set(files)
        missing = sorted(expected - actual)
        extra = sorted(actual - expected)
        bad: list[str] = []
        for name in sorted(expected & actual):
            if (args.out / name).read_text(encoding="utf-8") != files[name]:
                bad.append(name)
        if missing or extra or bad:
            for name in missing[:20]:
                print(f"gen_cases: missing {name}", file=sys.stderr)
            for name in extra[:20]:
                print(f"gen_cases: stale {name}", file=sys.stderr)
            for name in bad[:20]:
                print(f"gen_cases: differs {name}", file=sys.stderr)
            print("gen_cases: case directory is stale; rerun with --out", file=sys.stderr)
            return 1
        print(
            "gen_cases: ok: "
            f"{stats['cases']} cases, {stats['functions']} funcs, "
            f"{stats['protos']} protos, {stats['callback_cases']} callback cases"
        )
        return 0

    args.out.mkdir(parents=True, exist_ok=True)
    written = 0
    for name, text in files.items():
        path = args.out / name
        if path.exists() and path.read_text(encoding="utf-8") == text:
            continue
        tmp = path.with_name(path.name + ".tmp")
        tmp.write_text(text, encoding="utf-8")
        tmp.replace(path)
        written += 1

    stale = 0
    for path in args.out.glob("*.json"):
        if path.name not in files:
            path.unlink()
            stale += 1

    print(
        f"gen_cases: wrote {written} changed, removed {stale} stale; "
        f"{stats['cases']} cases total "
        f"({stats['functions']}/{stats['functions_expected']} funcs, "
        f"{stats['protos']}/{stats['protos_expected']} protos, "
        f"{stats['callback_cases']} callback cases)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
