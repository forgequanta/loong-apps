#!/usr/bin/env python3
"""T03: determinism + structural checks for generated/*.

Positive
  * running the generator twice yields byte-identical output;
  * the committed generated/ tree matches the generator (no drift);
  * `gen_api.py --check` passes;
  * 385 function ids / 143 proto ids, all unique and non-reserved;
  * 385 exported definitions in proxy_exports.c, 385 dispatch cases in
    server_dispatch.c, 143 callback typedefs + invokers;
  * no abort()/exit()/assert() anywhere in generated sources;
  * `tools/check_symbols.py` passes.

Negative (the checker must not be a rubber stamp)
  * a corrupted id table is rejected;
  * a missing wrapper is rejected;
  * `gen_api.py --check` reports a stale tree.
"""

from __future__ import annotations

import json
import os
import pathlib
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]  # rpc-bridge/
GEN = ROOT / "generated"
API = ROOT / "common" / "api.json"
GEN_API = ROOT / "tools" / "gen_api.py"
CHECK_SYMBOLS = ROOT / "tools" / "check_symbols.py"

FILES = ("fn_ids.h", "callbacks.h", "proxy_exports.c", "server_dispatch.c")

FUNC_DEF_RE = re.compile(
    r"(?m)^[A-Za-z_][A-Za-z0-9_ \t\*]*\b(browser_engine_[A-Za-z0-9_]+)"
    r"\s*\([^;{}]*\)\s*\n\{")
DISPATCH_CASE_RE = re.compile(r"(?m)^\s*case 0x[0-9A-Fa-f]{8}u: rc = be_gen_call_")
FN_DEFINE_RE = re.compile(r"(?m)^#define BE_FN_[A-Z0-9_]+ 0x([0-9A-Fa-f]{8})u$")
PROTO_DEFINE_RE = re.compile(r"(?m)^#define BE_PROTO_[A-Z0-9_]+ 0x([0-9A-Fa-f]{8})u$")
CB_TYPEDEF_RE = re.compile(r"(?m)^typedef [^;]*\(\*be_cb_[A-Z0-9_]+\)\s*\([^;]*\)\s*;")
CB_CASE_RE = re.compile(r"(?m)^\s*case BE_PROTO_[A-Z0-9_]+:")


def run(cmd: list[str]) -> subprocess.CompletedProcess:
    return subprocess.run(cmd, cwd=str(ROOT), capture_output=True, text=True)


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def main() -> int:
    own_tmp = os.environ.get("BE_TEST_TMP")
    if own_tmp:
        tmp = pathlib.Path(own_tmp)
    else:
        base = os.environ.get("TMPDIR") or "/tmp/opencode"
        os.makedirs(base, exist_ok=True)
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="be-T03-gen-", dir=base))
    try:
        return run_all_checks(tmp)
    finally:
        if not own_tmp:
            shutil.rmtree(tmp, ignore_errors=True)


def run_all_checks(tmp: pathlib.Path) -> int:
    api = json.loads(API.read_text(encoding="utf-8"))
    assert len(api["funcs"]) == 385 and len(api["protos"]) == 143

    # ---- 1. deterministic, no drift ---------------------------------
    out1 = tmp / "g1" / "generated"
    out2 = tmp / "g2" / "generated"
    for out in (out1, out2):
        r = run([sys.executable, str(GEN_API), "--out", str(out)])
        if r.returncode != 0:
            fail(f"gen_api failed for {out}:\n{r.stdout}\n{r.stderr}")
    for name in FILES:
        a = (out1 / name).read_bytes()
        b = (out2 / name).read_bytes()
        if a != b:
            fail(f"{name}: two runs are not byte-identical")
        committed = (GEN / name).read_bytes()
        if a != committed:
            fail(f"{name}: committed generated/ is stale "
                 "(run python3 tools/gen_api.py)")
    print("generate: deterministic and matches committed generated/")

    r = run([sys.executable, str(GEN_API), "--check"])
    if r.returncode != 0:
        fail(f"gen_api --check failed:\n{r.stdout}\n{r.stderr}")
    print("generate: --check ok")

    r = run([sys.executable, str(GEN_API), "--list-degraded"])
    if r.returncode != 0 or "no degraded mappings" not in r.stdout:
        fail(f"--list-degraded unexpected:\n{r.stdout}\n{r.stderr}")

    # ---- 1b. atomic write: parallel writers must never tear a file -----
    out3 = tmp / "g3" / "generated"
    procs = [subprocess.Popen([sys.executable, str(GEN_API), "--out", str(out3)],
                              cwd=str(ROOT), stdout=subprocess.DEVNULL,
                              stderr=subprocess.PIPE, text=True)
             for _ in range(3)]
    for proc in procs:
        _out, err = proc.communicate()
        if proc.returncode != 0:
            fail(f"parallel gen_api failed: {err}")
    for name in FILES:
        if (out3 / name).read_bytes() != (out1 / name).read_bytes():
            fail(f"{name}: parallel generation produced different bytes")
    print("generate: parallel writers produce identical, complete files")

    # ---- 2. structure ----------------------------------------------
    fn_ids = (GEN / "fn_ids.h").read_text(encoding="utf-8")
    cb_h = (GEN / "callbacks.h").read_text(encoding="utf-8")
    proxy = (GEN / "proxy_exports.c").read_text(encoding="utf-8")
    server = (GEN / "server_dispatch.c").read_text(encoding="utf-8")

    fn_vals = [int(v, 16) for v in FN_DEFINE_RE.findall(fn_ids)]
    proto_vals = [int(v, 16) for v in PROTO_DEFINE_RE.findall(fn_ids)]
    if len(fn_vals) != 385 or len(set(fn_vals)) != 385:
        fail(f"fn_ids.h: {len(fn_vals)} fn ids ({len(set(fn_vals))} unique)")
    if len(proto_vals) != 143 or len(set(proto_vals)) != 143:
        fail(f"fn_ids.h: {len(proto_vals)} proto ids ({len(set(proto_vals))} unique)")
    for v in fn_vals + proto_vals:
        if v & 0xF0000000 == 0xF0000000:
            fail(f"reserved id 0x{v:08X} in fn_ids.h")
    if 1374384645 not in fn_vals:
        fail("expected fn id 0x51EB7205 (browser_engine_action_message) missing")

    defs = FUNC_DEF_RE.findall(proxy)
    if len(defs) != 385 or len(set(defs)) != 385:
        fail(f"proxy_exports.c: {len(defs)} definitions ({len(set(defs))} unique)")
    expected_names = {f["name"] for f in api["funcs"]}
    if set(defs) != expected_names:
        fail("proxy_exports.c definitions do not match api.json names")

    cases = len(DISPATCH_CASE_RE.findall(server))
    if cases != 385:
        fail(f"server_dispatch.c: {cases} dispatch cases, expected 385")

    # server-c trace is owned by T02: the dispatcher must only annotate it.
    if "be_server_call_info_set" not in server:
        fail("server_dispatch.c does not annotate T02's server-c line")
    for bad in ("be_trace_call", "BE_TRACE_CALL", "BE_GEN_TRACE"):
        if bad in server:
            fail(f"server_dispatch.c must not emit server-c trace ({bad})")
    if "BE_TRACE_CALL(" not in proxy:
        fail("proxy_exports.c lost the proxy-c trace call")

    typedefs = len(CB_TYPEDEF_RE.findall(cb_h))
    if typedefs != 143:
        fail(f"callbacks.h: {typedefs} typedefs, expected 143")

    marker = proxy.find("int be_generated_callback_invoke(")
    if marker < 0:
        fail("be_generated_callback_invoke missing")
    invokers = len(CB_CASE_RE.findall(proxy[marker:]))
    if invokers != 143:
        fail(f"be_generated_callback_invoke: {invokers} cases, expected 143")

    # ---- 3. no abort/exit/assert, no accidental crashes ------------
    for name in FILES:
        text = (GEN / name).read_text(encoding="utf-8")
        for bad in ("abort(", "exit(", "assert(", "_Exit(", "quick_exit("):
            if re.search(r"(?<![A-Za-z0-9_])" + re.escape(bad), text):
                fail(f"{name} contains {bad}")
        if not text.endswith("\n"):
            fail(f"{name} does not end with a newline")
    print("structure: ok (385 defs, 385 dispatch cases, 143 typedefs/invokers)")

    # ---- 3b. an unmappable-but-valid kind degrades, never drops -----
    mut = json.loads(json.dumps(api))
    target = next(f for f in mut["funcs"]
                  if f["name"] == "browser_engine_action_message")
    target["args"][0] = {"kind": "value", "type": "bytes", "raw": "bytes"}
    mut_path = tmp / "api_degraded.json"
    mut_path.write_text(json.dumps(mut), encoding="utf-8")
    deg_out = tmp / "deg" / "generated"
    r = run([sys.executable, str(GEN_API), "--api", str(mut_path),
             "--out", str(deg_out), "--list-degraded"])
    if r.returncode != 0:
        fail(f"--list-degraded failed:\n{r.stdout}\n{r.stderr}")
    if "browser_engine_action_message" not in r.stdout:
        fail("--list-degraded did not report the degraded function")
    r = run([sys.executable, str(GEN_API), "--api", str(mut_path),
             "--out", str(deg_out)])
    if r.returncode != 0:
        fail(f"degraded generation failed:\n{r.stdout}\n{r.stderr}")
    deg_proxy = (deg_out / "proxy_exports.c").read_text(encoding="utf-8")
    if len(FUNC_DEF_RE.findall(deg_proxy)) != 385:
        fail("degraded generation silently dropped functions")
    if deg_proxy.count("DEGRADED (fn_id") != 1:
        fail("degraded generation emitted the wrong number of fallbacks")
    idx = deg_proxy.find("uint32_t browser_engine_action_message(")
    if idx < 0 or "BE_BROWSER_ERROR_UNSUPPORTED" not in deg_proxy[idx:idx + 900]:
        fail("degraded wrapper does not return BE_BROWSER_ERROR_UNSUPPORTED")
    deg_server = (deg_out / "server_dispatch.c").read_text(encoding="utf-8")
    if len(DISPATCH_CASE_RE.findall(deg_server)) != 385:
        fail("degraded server dispatch dropped cases")
    print("degraded mapping: documented fallback keeps all 385 functions")

    # ---- 4. check_symbols ------------------------------------------
    r = run([sys.executable, str(CHECK_SYMBOLS)])
    if r.returncode != 0:
        fail(f"check_symbols failed:\n{r.stdout}\n{r.stderr}")
    print("check_symbols: ok")

    # ---- 5. negative: stale/corrupted trees must be rejected -------
    bad = tmp / "bad" / "generated"
    shutil.copytree(GEN, bad)

    # 5a. corrupt an id
    text = (bad / "fn_ids.h").read_text(encoding="utf-8")
    text = text.replace("BE_FN_BROWSER_ENGINE_ACTION_MESSAGE 0x",
                        "BE_FN_BROWSER_ENGINE_ACTION_MESSAGE 0x0", 1)
    (bad / "fn_ids.h").write_text(text, encoding="utf-8")
    r = run([sys.executable, str(CHECK_SYMBOLS), "--generated", str(bad), "--quiet"])
    if r.returncode == 0:
        fail("check_symbols accepted a corrupted fn id")
    r = run([sys.executable, str(GEN_API), "--check", "--out", str(bad)])
    if r.returncode == 0:
        fail("gen_api --check accepted a corrupted fn_ids.h")

    # 5b. remove one wrapper definition
    shutil.copyfile(GEN / "fn_ids.h", bad / "fn_ids.h")
    text = (bad / "proxy_exports.c").read_text(encoding="utf-8")
    text = text.replace("uint32_t browser_engine_action_message(",
                        "uint32_t browser_engine_action_message_gone(", 1)
    (bad / "proxy_exports.c").write_text(text, encoding="utf-8")
    r = run([sys.executable, str(CHECK_SYMBOLS), "--generated", str(bad), "--quiet"])
    if r.returncode == 0:
        fail("check_symbols accepted a missing wrapper")

    # 5c. a missing output tree must fail --check (not silently "ok")
    empty = tmp / "empty" / "generated"
    r = run([sys.executable, str(GEN_API), "--check", "--out", str(empty)])
    if r.returncode == 0:
        fail("gen_api --check accepted a missing output tree")
    print("negative: corrupted/stale/missing trees rejected")

    print("test_generate: ok")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"FAIL: {exc}", file=sys.stderr)
        sys.exit(1)
