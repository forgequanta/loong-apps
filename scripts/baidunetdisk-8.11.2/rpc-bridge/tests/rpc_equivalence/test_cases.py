#!/usr/bin/env python3
"""T18 phase 1: validate the generated rpcprobe case catalogue.

Checks that tests/cases/T18 is exactly what tools/gen_cases.py derives from
common/api.json, that the JSON schema is respected, that every function and
every callback proto has at least one case, and that generation is stable
across two independent runs.
"""

from __future__ import annotations

import json
import math
import os
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(os.environ.get("BE_ROOT") or Path(__file__).resolve().parents[2])
TMP = Path(os.environ.get("BE_TEST_TMP") or "/tmp/opencode/t18-cases")
API = ROOT / "common" / "api.json"
CASES = ROOT / "tests" / "cases" / "T18"
GEN = ROOT / "tools" / "gen_cases.py"

SCALAR_RANGES = {
    "i32": (-(2**31), 2**31 - 1),
    "int": (-(2**31), 2**31 - 1),
    "u32": (0, 2**32 - 1),
    "i64": (-(2**63), 2**63 - 1),
    "u64": (0, 2**64 - 1),
}
FLOAT_TOKENS = {"nan", "inf", "-inf"}
SCHEMA_KEYS = {"schema", "generator", "kind", "args", "case"}


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def run(cmd: list[str], timeout: int = 120) -> subprocess.CompletedProcess:
    print("+ " + " ".join(cmd), flush=True)
    return subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True, timeout=timeout)


def check_scalar(type_name: str, value, where: str) -> None:
    if type_name in SCALAR_RANGES:
        lo, hi = SCALAR_RANGES[type_name]
        if isinstance(value, bool) or not isinstance(value, int) or not (lo <= value <= hi):
            fail(f"{where}: {type_name} out of range: {value!r}")
    elif type_name == "bool":
        if not isinstance(value, bool):
            fail(f"{where}: bool expected, got {value!r}")
    elif type_name in ("f32", "f64"):
        if isinstance(value, str):
            if value not in FLOAT_TOKENS:
                fail(f"{where}: bad float token {value!r}")
        elif isinstance(value, bool) or not isinstance(value, (int, float)):
            fail(f"{where}: float expected, got {value!r}")
    elif type_name == "string":
        if not isinstance(value, str):
            fail(f"{where}: string expected, got {value!r}")
    else:
        fail(f"{where}: unknown scalar type {type_name!r}")


def check_arg(desc: dict, api_arg: dict, where: str) -> None:
    if not isinstance(desc, dict):
        fail(f"{where}: argument is not an object")
    kind = desc.get("kind")
    if kind != api_arg["kind"]:
        fail(f"{where}: kind {kind!r} != api {api_arg['kind']!r}")

    if kind == "value":
        if desc.get("type") != api_arg["type"]:
            fail(f"{where}: type {desc.get('type')!r} != {api_arg['type']!r}")
        check_scalar(api_arg["type"], desc.get("value"), where)
    elif kind == "inout":
        if desc.get("type") != api_arg["type"]:
            fail(f"{where}: inout type {desc.get('type')!r} != {api_arg['type']!r}")
        if desc["type"] == "string":
            fail(f"{where}: string inout is not supported as a function arg")
        check_scalar(api_arg["type"], desc.get("init"), where)
    elif kind == "string_array":
        if desc.get("count_arg") != api_arg.get("count_arg"):
            fail(f"{where}: count_arg mismatch")
        values = desc.get("values")
        if not isinstance(values, list) or not all(isinstance(v, str) for v in values):
            fail(f"{where}: string_array values must be list[str]")
    elif kind == "ptr":
        if desc.get("value") is not None:
            fail(f"{where}: void* must be null (INTERFACES.md 4.5)")
    elif kind == "callback":
        if desc.get("proto") != api_arg["proto"]:
            fail(f"{where}: callback proto mismatch")
        if desc.get("proto_name") != api_arg["proto_name"]:
            fail(f"{where}: callback proto_name mismatch")
        if desc.get("invoke") is not True:
            fail(f"{where}: callback invoke must be true")
    else:
        fail(f"{where}: unknown argument kind {kind!r}")


def main() -> int:
    TMP.mkdir(parents=True, exist_ok=True)
    api = json.loads(API.read_text(encoding="utf-8"))
    funcs = {f["name"]: f for f in api["funcs"]}
    protos = {p["proto_id"]: p for p in api["protos"]}

    # 1. checked-in catalogue is current -----------------------------------
    p = run([sys.executable, "tools/gen_cases.py", "--check"])
    if p.returncode != 0:
        fail("tests/cases/T18 is stale; run tools/gen_cases.py --out tests/cases/T18")

    # 2. generation is deterministic --------------------------------------
    d1 = TMP / "run1"
    d2 = TMP / "run2"
    for d in (d1, d2):
        if d.exists():
            subprocess.run(["rm", "-rf", str(d)], check=True)
        p = run([sys.executable, "tools/gen_cases.py", "--out", str(d)])
        if p.returncode != 0:
            fail(f"generation into {d} failed: {p.stderr}")
    names1 = sorted(x.name for x in d1.glob("*.json"))
    names2 = sorted(x.name for x in d2.glob("*.json"))
    if names1 != names2:
        fail("two generator runs produced different file sets")
    for name in names1:
        if (d1 / name).read_bytes() != (d2 / name).read_bytes():
            fail(f"non-deterministic content in {name}")
    checked_in = sorted(x.name for x in CASES.glob("*.json"))
    if names1 != checked_in:
        missing = sorted(set(names1) - set(checked_in))
        extra = sorted(set(checked_in) - set(names1))
        fail(f"case directory differs from generator: missing={missing[:10]} extra={extra[:10]}")

    # 3. schema + coverage ------------------------------------------------
    covered_funcs: set[str] = set()
    covered_protos: set[int] = set()
    callback_cases = 0
    seen_names: set[str] = set()
    # Type-matrix evidence collected across all cases.
    strings_seen: set[str] = set()
    scalar_seen: dict[str, set] = {}
    float_tokens_seen: set[str] = set()
    neg_zero_seen = False
    ptr_seen = False
    array_lens_seen: set[int] = set()
    inout_types_seen: set[str] = set()
    proto_arg_counts: set[int] = set()

    def collect(desc: dict) -> None:
        nonlocal neg_zero_seen, ptr_seen
        kind = desc["kind"]
        if kind == "value":
            t = desc["type"]
            v = desc["value"]
            if t == "string":
                strings_seen.add(v)
            elif t in ("f32", "f64"):
                if isinstance(v, str):
                    float_tokens_seen.add(v)
                elif isinstance(v, float) and v == 0.0 and math.copysign(1.0, v) < 0:
                    neg_zero_seen = True
            else:
                scalar_seen.setdefault(t, set()).add(v)
        elif kind == "inout":
            t = desc["type"]
            inout_types_seen.add(t)
            v = desc["init"]
            if t in ("f32", "f64"):
                if isinstance(v, str):
                    float_tokens_seen.add(v)
                elif isinstance(v, float) and v == 0.0 and math.copysign(1.0, v) < 0:
                    neg_zero_seen = True
            else:
                scalar_seen.setdefault(t, set()).add(v)
        elif kind == "string_array":
            array_lens_seen.add(len(desc["values"]))
        elif kind == "ptr":
            ptr_seen = True
        elif kind == "callback":
            proto_arg_counts.add(len(protos[desc["proto"]]["args"]))
    for path in sorted(CASES.glob("*.json")):
        name = path.name
        if name in seen_names:
            fail(f"duplicate case filename {name}")
        seen_names.add(name)
        try:
            obj = json.loads(path.read_text(encoding="utf-8"))
        except json.JSONDecodeError as exc:
            fail(f"{name}: invalid JSON: {exc}")

        missing = SCHEMA_KEYS - set(obj)
        if missing:
            fail(f"{name}: missing keys {sorted(missing)}")
        if obj["schema"] != 1:
            fail(f"{name}: unsupported schema {obj['schema']!r}")
        if obj["generator"] != "tools/gen_cases.py":
            fail(f"{name}: bad generator field {obj['generator']!r}")

        if obj["kind"] == "function":
            fn_name = obj.get("fn")
            if fn_name not in funcs:
                fail(f"{name}: unknown function {fn_name!r}")
            fn = funcs[fn_name]
            if obj.get("fn_id") != fn["fn_id"]:
                fail(f"{name}: fn_id mismatch")
            if len(obj["args"]) != len(fn["args"]):
                fail(f"{name}: argc {len(obj['args'])} != {len(fn['args'])}")
            for i, (desc, api_arg) in enumerate(zip(obj["args"], fn["args"])):
                check_arg(desc, api_arg, f"{name} arg[{i}]")
                collect(desc)
            # string-array count agreement
            for i, desc in enumerate(obj["args"]):
                if desc["kind"] == "string_array":
                    ci = desc["count_arg"]
                    if obj["args"][ci].get("value") != len(desc["values"]):
                        fail(f"{name}: count arg {ci} does not match array length")
            if "focus" in obj:
                if obj["focus"] != "callback":
                    fail(f"{name}: unknown focus {obj['focus']!r}")
                ci = obj.get("callback_arg")
                if not isinstance(ci, int) or fn["args"][ci]["kind"] != "callback":
                    fail(f"{name}: focus case has no valid callback_arg")
            covered_funcs.add(fn_name)
            if any(a["kind"] == "callback" for a in obj["args"]):
                callback_cases += 1
                covered_protos.update(
                    a["proto"] for a in obj["args"] if a["kind"] == "callback"
                )

        elif obj["kind"] == "callback_proto":
            pid = obj.get("proto")
            if pid not in protos:
                fail(f"{name}: unknown proto {pid!r}")
            proto = protos[pid]
            if obj.get("proto_name") != proto["name"]:
                fail(f"{name}: proto_name mismatch")
            if len(obj["args"]) != len(proto["args"]):
                fail(f"{name}: proto argc mismatch")
            for i, (desc, api_arg) in enumerate(zip(obj["args"], proto["args"])):
                check_arg(desc, api_arg, f"{name} proto arg[{i}]")
                collect(desc)
            proto_arg_counts.add(len(proto["args"]))
            covered_protos.add(pid)
            callback_cases += 1
        else:
            fail(f"{name}: unknown kind {obj['kind']!r}")

    if covered_funcs != set(funcs):
        fail(f"functions not covered: {sorted(set(funcs) - covered_funcs)[:20]}")
    if covered_protos != set(protos):
        fail(f"protos not covered: {sorted(set(protos) - covered_protos)[:20]}")

    # 4. type matrix evidence ---------------------------------------------
    if "" not in strings_seen:
        fail("type matrix: no empty string case")
    if not any(len(s) >= 300 for s in strings_seen):
        fail("type matrix: no long string case")
    if not any("\x00" in s for s in strings_seen):
        fail("type matrix: no string with embedded NUL")
    if not any(any(ord(ch) > 127 for ch in s) for s in strings_seen):
        fail("type matrix: no non-ASCII UTF-8 string")

    required_scalars = {
        "i32": {-2147483648, 2147483647},
        "u32": {0, 4294967295},
        "i64": {-9223372036854775808, 9223372036854775807},
        "bool": {False, True},
    }
    for t, required in required_scalars.items():
        got = scalar_seen.get(t, set())
        if not required <= got:
            fail(f"type matrix: {t} boundary values missing: {sorted(required - got)}")
    if not {"nan", "inf", "-inf"} <= float_tokens_seen:
        fail(f"type matrix: float special values missing: {sorted({'nan','inf','-inf'} - float_tokens_seen)}")
    if not neg_zero_seen:
        fail("type matrix: no -0.0 case")
    if not ptr_seen:
        fail("type matrix: no void* case")
    if not ({0} <= array_lens_seen and any(n > 0 for n in array_lens_seen)):
        fail(f"type matrix: string array lengths incomplete: {sorted(array_lens_seen)}")
    if not {"i32", "u32", "i64", "bool", "f64"} <= inout_types_seen:
        fail(f"type matrix: inout types missing: {sorted({'i32','u32','i64','bool','f64'} - inout_types_seen)}")
    if not (0 in proto_arg_counts and any(n >= 8 for n in proto_arg_counts)):
        fail(f"type matrix: callback arg counts incomplete: {sorted(proto_arg_counts)}")

    # Stats output must agree with what we just validated.
    p = run([sys.executable, "tools/gen_cases.py", "--stats"])
    if p.returncode != 0:
        fail("gen_cases.py --stats failed")
    stats = json.loads(p.stdout)
    if stats["cases"] != len(seen_names):
        fail(f"--stats cases {stats['cases']} != {len(seen_names)}")
    if stats["functions"] != len(funcs) or stats["protos"] != len(protos):
        fail("--stats coverage mismatch")
    if stats["callback_cases"] != callback_cases:
        fail(f"--stats callback_cases {stats['callback_cases']} != {callback_cases}")

    print(
        f"PASS: {len(seen_names)} cases "
        f"({len(covered_funcs)}/{len(funcs)} funcs, "
        f"{len(covered_protos)}/{len(protos)} protos, "
        f"{callback_cases} callback cases), deterministic"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
