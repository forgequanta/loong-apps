#!/usr/bin/env python3
"""T03: verify the generated bridge glue against common/api.json.

Owner: T03.  Read-only: this script never writes generated/*.

Checks
------
1. `generated/fn_ids.h` defines exactly one `BE_FN_*` per API function with the
   frozen fn_id, and one `BE_PROTO_*` per proto (ids unique, non-reserved).
2. `generated/callbacks.h` has exactly one typedef per proto and every proto
   referenced by a function callback argument exists.
3. `generated/proxy_exports.c` contains exactly one definition of each of the
   385 `browser_engine_*` functions, no duplicates and no extra names, plus one
   `be_generated_callback_invoke` case per proto.
4. `generated/server_dispatch.c` has one `case 0x<fn_id>` dispatch arm and one
   per-fn helper, plus 385 name-table entries and 143 proto-name entries.
5. When a linked proxy `.so` exists (`build/*/libbrowserengine-proxy.so`,
   `--so PATH`, or `$BE_PROXY_SO`), `nm -D` must expose >= 385
   `browser_engine_*` dynamic symbols.

Usage
-----
    python3 tools/check_symbols.py
    python3 tools/check_symbols.py --so build/T03/libbrowserengine-proxy.so
    python3 tools/check_symbols.py --json
Exit codes: 0 ok, 1 mismatch, 2 usage/IO error.
"""

from __future__ import annotations

import argparse
import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
from typing import Any

HERE = pathlib.Path(__file__).resolve().parent
ROOT = HERE.parent
DEFAULT_API = ROOT / "common" / "api.json"
DEFAULT_GENERATED = ROOT / "generated"

EXPECTED_FUNCS = 385
EXPECTED_PROTOS = 143
RESERVED_MASK = 0xF0000000

# signature line at column 0, then "{" on the next line (our generated shape)
FUNC_DEF_RE = re.compile(
    r"(?m)^[A-Za-z_][A-Za-z0-9_ \t\*]*\b(browser_engine_[A-Za-z0-9_]+)"
    r"\s*\([^;{}]*\)\s*\n\{")
FN_DEFINE_RE = re.compile(r"(?m)^#define\s+(BE_FN_[A-Z0-9_]+)\s+(0x[0-9A-Fa-f]{8})u\s*$")
PROTO_DEFINE_RE = re.compile(r"(?m)^#define\s+(BE_PROTO_[A-Z0-9_]+)\s+(0x[0-9A-Fa-f]{8})u\s*$")
CB_TYPEDEF_RE = re.compile(
    r"(?m)^typedef\s+[^;]*\(\*\s*(be_cb_[A-Z0-9_]+)\s*\)\s*\([^;]*\)\s*;")
DISPATCH_CASE_RE = re.compile(
    r"(?m)^\s*case\s+0x([0-9A-Fa-f]{8})u:\s*rc\s*=\s*"
    r"(be_gen_call_0x[0-9a-f]{8})\s*\(")
HELPER_DEF_RE = re.compile(r"(?m)^static int (be_gen_call_0x[0-9a-f]{8})\(")
NAME_ENTRY_RE = re.compile(r'(?m)^\s*case BE_FN_[A-Z0-9_]+: return "([a-z0-9_]+)";')
PROTO_NAME_ENTRY_RE = re.compile(
    r'(?m)^\s*case BE_PROTO_[A-Z0-9_]+: return "([A-Za-z0-9_]+)";')
CB_CASE_RE = re.compile(r"(?m)^\s*case BE_PROTO_[A-Z0-9_]+:")


class Report:
    def __init__(self) -> None:
        self.errors: list[str] = []
        self.lines: list[str] = []
        self.data: dict[str, Any] = {}

    def ok(self, msg: str) -> None:
        self.lines.append("check_symbols: " + msg)

    def error(self, msg: str) -> None:
        self.errors.append(msg)
        self.lines.append("check_symbols: ERROR: " + msg)


def macro_suffix(name: str) -> str:
    return re.sub(r"[^A-Za-z0-9_]", "_", name).upper()


def read_text(path: pathlib.Path, rep: Report) -> str:
    try:
        return path.read_text(encoding="utf-8")
    except FileNotFoundError:
        rep.error(f"{path}: not found (run python3 tools/gen_api.py)")
    except OSError as exc:
        rep.error(f"{path}: {exc}")
    return ""


def check_ids(api: dict[str, Any], fn_ids_text: str, rep: Report) -> dict[str, int]:
    fn_expected = {"BE_FN_" + macro_suffix(f["name"]): int(f["fn_id"])
                   for f in api["funcs"]}
    proto_expected = {"BE_PROTO_" + macro_suffix(p["name"]): int(p["proto_id"])
                      for p in api["protos"]}

    fn_actual: dict[str, int] = {}
    for macro, value in FN_DEFINE_RE.findall(fn_ids_text):
        fid = int(value, 16)
        if macro in fn_actual:
            rep.error(f"fn_ids.h: duplicate macro {macro}")
        fn_actual[macro] = fid
    proto_actual: dict[str, int] = {}
    for macro, value in PROTO_DEFINE_RE.findall(fn_ids_text):
        pid = int(value, 16)
        if macro in proto_actual:
            rep.error(f"fn_ids.h: duplicate macro {macro}")
        proto_actual[macro] = pid

    # ids unique
    if len(set(fn_actual.values())) != len(fn_actual):
        rep.error("fn_ids.h: duplicate fn_id values")
    if len(set(proto_actual.values())) != len(proto_actual):
        rep.error("fn_ids.h: duplicate proto_id values")
    for name, value in list(fn_actual.items()) + list(proto_actual.items()):
        if value & RESERVED_MASK == RESERVED_MASK:
            rep.error(f"fn_ids.h: {name} uses reserved id 0x{value:08X}")

    missing = sorted(set(fn_expected) - set(fn_actual))
    extra = sorted(set(fn_actual) - set(fn_expected))
    bad = sorted(k for k in set(fn_expected) & set(fn_actual)
                 if fn_expected[k] != fn_actual[k])
    for k in missing[:10]:
        rep.error(f"fn_ids.h: missing {k}")
    for k in extra[:10]:
        rep.error(f"fn_ids.h: unexpected {k}")
    for k in bad[:10]:
        rep.error(f"fn_ids.h: {k}=0x{fn_actual[k]:08X}, "
                  f"api.json says 0x{fn_expected[k]:08X}")
    rep.ok(f"fn_ids.h: {len(fn_actual)}/{EXPECTED_FUNCS} fn ids "
           f"({len(set(fn_actual.values()))} unique), "
           f"{len(proto_actual)}/{EXPECTED_PROTOS} proto ids")
    if len(fn_actual) != EXPECTED_FUNCS:
        rep.error(f"fn_ids.h: expected {EXPECTED_FUNCS} fn ids, got {len(fn_actual)}")
    if len(proto_actual) != EXPECTED_PROTOS:
        rep.error(f"fn_ids.h: expected {EXPECTED_PROTOS} proto ids, "
                  f"got {len(proto_actual)}")

    rep.data["func_ids"] = len(fn_actual)
    rep.data["proto_ids"] = len(proto_actual)
    return fn_actual


def check_callbacks(api: dict[str, Any], callbacks_text: str, rep: Report) -> int:
    expected = {macro_suffix(p["name"]) for p in api["protos"]}
    typedefs = CB_TYPEDEF_RE.findall(callbacks_text)
    actual = {"".join(m[len("be_cb_"):].split()) for m in typedefs}
    seen: set[str] = set()
    for name in actual:
        if name in seen:
            rep.error(f"callbacks.h: duplicate typedef be_cb_{name}")
        seen.add(name)
    missing = sorted(expected - seen)
    extra = sorted(seen - expected)
    for k in missing[:10]:
        rep.error(f"callbacks.h: missing typedef be_cb_{k}")
    for k in extra[:10]:
        rep.error(f"callbacks.h: unexpected typedef be_cb_{k}")
    if len(seen) != EXPECTED_PROTOS:
        rep.error(f"callbacks.h: expected {EXPECTED_PROTOS} typedefs, "
                  f"got {len(seen)}")

    # every callback argument of every function must resolve to a typedef
    referenced = set()
    for f in api["funcs"]:
        for arg in f["args"]:
            if arg.get("kind") == "callback":
                referenced.add(macro_suffix(arg["proto_name"]))
    unresolved = sorted(referenced - seen)
    for name in unresolved[:10]:
        rep.error(f"callbacks.h: function references proto {name} "
                  "but no typedef exists")
    rep.ok(f"callbacks.h: {len(seen)}/{EXPECTED_PROTOS} typedefs, "
           f"{len(referenced)} referenced protos resolved")
    rep.data["proto_typedefs"] = len(seen)
    return len(seen)


def check_proxy_exports(api: dict[str, Any], text: str, rep: Report) -> int:
    names = FUNC_DEF_RE.findall(text)
    counts: dict[str, int] = {}
    for name in names:
        counts[name] = counts.get(name, 0) + 1
    expected = {f["name"] for f in api["funcs"]}

    dup = sorted(n for n, c in counts.items() if c > 1)
    for name in dup[:10]:
        rep.error(f"proxy_exports.c: {name} defined {counts[name]} times")
    missing = sorted(expected - set(counts))
    extra = sorted(set(counts) - expected)
    for name in missing[:10]:
        rep.error(f"proxy_exports.c: missing definition {name}")
    for name in extra[:10]:
        rep.error(f"proxy_exports.c: unexpected definition {name}")

    # callback invoker coverage
    marker = text.find("int be_generated_callback_invoke(")
    cb_cases = 0
    if marker < 0:
        rep.error("proxy_exports.c: be_generated_callback_invoke is missing")
    else:
        cb_cases = len(CB_CASE_RE.findall(text[marker:]))
        if cb_cases != EXPECTED_PROTOS:
            rep.error(f"proxy_exports.c: be_generated_callback_invoke has "
                      f"{cb_cases} proto cases, expected {EXPECTED_PROTOS}")

    if len(counts) != EXPECTED_FUNCS:
        rep.error(f"proxy_exports.c: expected {EXPECTED_FUNCS} definitions, "
                  f"got {len(counts)}")
    rep.ok(f"proxy_exports.c: {len(counts)}/{EXPECTED_FUNCS} definitions "
           f"({len(dup)} duplicate, {len(extra)} unexpected), "
           f"{cb_cases}/{EXPECTED_PROTOS} callback invokers")
    rep.data["proxy_definitions"] = len(counts)
    rep.data["callback_invokers"] = cb_cases
    return len(counts)


def check_server_dispatch(api: dict[str, Any], text: str, rep: Report) -> int:
    cases = DISPATCH_CASE_RE.findall(text)
    ids = [int(c[0], 16) for c in cases]
    helpers = HELPER_DEF_RE.findall(text)
    expected_ids = {int(f["fn_id"]) for f in api["funcs"]}

    if len(ids) != len(set(ids)):
        rep.error("server_dispatch.c: duplicate dispatch fn_id cases")
    missing = sorted(expected_ids - set(ids))
    extra = sorted(set(ids) - expected_ids)
    for fid in missing[:10]:
        rep.error(f"server_dispatch.c: missing dispatch case 0x{fid:08X}")
    for fid in extra[:10]:
        rep.error(f"server_dispatch.c: unexpected dispatch case 0x{fid:08X}")
    if len(set(helpers)) != len(helpers):
        rep.error("server_dispatch.c: duplicate per-function helpers")
    for fid, helper in cases:
        want = f"be_gen_call_0x{int(fid, 16):08x}"
        if helper != want:
            rep.error(f"server_dispatch.c: case 0x{fid} calls {helper}, "
                      f"expected {want}")

    name_entries = NAME_ENTRY_RE.findall(text)
    fn_names = {f["name"] for f in api["funcs"]}
    if len(name_entries) != EXPECTED_FUNCS:
        rep.error(f"server_dispatch.c: {len(name_entries)} fn name entries, "
                  f"expected {EXPECTED_FUNCS}")
    if set(name_entries) != fn_names:
        rep.error("server_dispatch.c: fn name table does not match api.json")

    marker = text.find("be_generated_proto_name(")
    proto_entries = 0
    if marker < 0:
        rep.error("server_dispatch.c: be_generated_proto_name is missing")
    else:
        proto_entries = len(PROTO_NAME_ENTRY_RE.findall(text[marker:]))
        if proto_entries != EXPECTED_PROTOS:
            rep.error(f"server_dispatch.c: {proto_entries} proto name entries, "
                      f"expected {EXPECTED_PROTOS}")

    if len(cases) != EXPECTED_FUNCS:
        rep.error(f"server_dispatch.c: expected {EXPECTED_FUNCS} dispatch "
                  f"cases, got {len(cases)}")

    # Trace hygiene (INTERFACES.md §8): T02 emits the single server-c line; the
    # generated dispatcher only annotates it.
    if "be_trace_call" in text or "BE_TRACE_CALL" in text:
        rep.error("server_dispatch.c emits server-c trace itself "
                  "(T02 owns the single server-c line)")
    if "be_server_call_info_set" not in text:
        rep.error("server_dispatch.c does not annotate T02's server-c line "
                  "via be_server_call_info_set")
    rep.ok(f"server_dispatch.c: {len(cases)}/{EXPECTED_FUNCS} dispatch cases, "
           f"{len(set(helpers))} helpers, {len(name_entries)} fn names, "
           f"{proto_entries} proto names")
    rep.data["dispatch_cases"] = len(cases)
    rep.data["dispatch_helpers"] = len(set(helpers))
    return len(cases)


def find_proxy_so(explicit: str | None) -> pathlib.Path | None:
    if explicit:
        path = pathlib.Path(explicit)
        return path if path.is_file() else None
    env = os.environ.get("BE_PROXY_SO")
    if env:
        path = pathlib.Path(env)
        return path if path.is_file() else None
    # Only look at this task's / the integration output.  Other tasks' build/Txx
    # directories contain --runtime-only proxies that legitimately have no
    # generated exports, so a repo-wide glob would produce false failures.
    candidates = [
        ROOT / "build" / "T03" / "libbrowserengine-proxy.so",
        ROOT / "build" / "libbrowserengine-proxy.so",
        ROOT / "build" / "integration" / "libbrowserengine-proxy.so",
    ]
    for path in candidates:
        if path.is_file():
            return path
    return None


def check_so(path: pathlib.Path, rep: Report) -> int | None:
    nm = shutil.which("nm")
    if not nm:
        rep.ok(f"proxy .so: {path} (nm not available; symbol check skipped)")
        return None
    proc = subprocess.run([nm, "-D", "--defined-only", str(path)],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        rep.error(f"proxy .so: nm failed: {proc.stderr.strip()}")
        return None
    names: set[str] = set()
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) < 2:
            continue
        sym_type, name = parts[-2], parts[-1]
        if name.startswith("browser_engine_") and sym_type in ("T", "W", "t", "i"):
            names.add(name)
    if len(names) < EXPECTED_FUNCS:
        rep.error(f"proxy .so: {len(names)} browser_engine_* dynamic symbols, "
                  f"expected >= {EXPECTED_FUNCS}")
    else:
        rep.ok(f"proxy .so: {path}: {len(names)} browser_engine_* exports "
               f"(need >= {EXPECTED_FUNCS})")
    rep.data["so_exports"] = len(names)
    rep.data["so_path"] = str(path)
    return len(names)


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--api", default=str(DEFAULT_API))
    ap.add_argument("--generated", default=str(DEFAULT_GENERATED))
    ap.add_argument("--so", default=None,
                    help="proxy .so to check with nm (default: newest under build/)")
    ap.add_argument("--json", action="store_true", help="machine-readable result")
    ap.add_argument("--quiet", action="store_true", help="only print failures")
    args = ap.parse_args(argv)

    api_path = pathlib.Path(args.api)
    gen = pathlib.Path(args.generated)
    try:
        api = json.loads(api_path.read_text(encoding="utf-8"))
    except (OSError, json.JSONDecodeError) as exc:
        print(f"check_symbols: cannot read {api_path}: {exc}", file=sys.stderr)
        return 2
    if len(api.get("funcs", [])) != EXPECTED_FUNCS or \
            len(api.get("protos", [])) != EXPECTED_PROTOS:
        print(f"check_symbols: api.json has {len(api.get('funcs', []))} funcs / "
              f"{len(api.get('protos', []))} protos, expected "
              f"{EXPECTED_FUNCS}/{EXPECTED_PROTOS}", file=sys.stderr)
        return 2

    rep = Report()
    rep.ok(f"api.json: {len(api['funcs'])} funcs / {len(api['protos'])} protos")

    fn_ids_text = read_text(gen / "fn_ids.h", rep)
    callbacks_text = read_text(gen / "callbacks.h", rep)
    proxy_text = read_text(gen / "proxy_exports.c", rep)
    server_text = read_text(gen / "server_dispatch.c", rep)

    if fn_ids_text:
        check_ids(api, fn_ids_text, rep)
    if callbacks_text:
        check_callbacks(api, callbacks_text, rep)
    if proxy_text:
        check_proxy_exports(api, proxy_text, rep)
    if server_text:
        check_server_dispatch(api, server_text, rep)

    so = find_proxy_so(args.so)
    if so:
        check_so(so, rep)
    else:
        rep.ok("proxy .so: not found "
               "(build --codegen-only does not link; symbol table check skipped)")

    rep.data["errors"] = rep.errors
    rep.data["expected_funcs"] = EXPECTED_FUNCS
    rep.data["expected_protos"] = EXPECTED_PROTOS

    if args.json:
        print(json.dumps(rep.data, indent=2, sort_keys=True))
    elif not args.quiet or rep.errors:
        for line in rep.lines:
            print(line)
        if rep.errors:
            print(f"check_symbols: FAILED ({len(rep.errors)} problem(s))")
        else:
            print("check_symbols: ok")
    return 1 if rep.errors else 0


if __name__ == "__main__":
    try:
        sys.exit(main(sys.argv[1:]))
    except OSError as exc:
        print(f"check_symbols: {exc}", file=sys.stderr)
        sys.exit(2)
