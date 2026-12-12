#!/usr/bin/env python3
"""T18 phase 2: run the full rpcprobe matrix against the ABI mock.

This is the acceptance test for the shared tool:
  - builds the full bridge (proxy + x86 server) with build.sh --full;
  - runs every function case through the direct x86 harness and the RPC bridge;
  - requires 385/385 functions equivalent and zero diffs;
  - runs rpcprobe selftest, which intentionally perturbs one encoding and
    requires rpcprobe to return a mismatch with a minimal repro, then restores.

Set BE_RPC_FAST=N for a quick subset (development only; acceptance is full).
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(os.environ.get("BE_ROOT") or Path(__file__).resolve().parents[2])
OUT = ROOT / "build" / "T18" / "rpcprobe" / "run_all"
FULL = ROOT / "build" / "T18-full"


def run(cmd: list[str], timeout: int = 180) -> subprocess.CompletedProcess:
    print("+ " + " ".join(cmd), flush=True)
    return subprocess.run(cmd, cwd=ROOT, text=True, capture_output=True,
                          timeout=timeout, env=os.environ.copy())


def build_full() -> subprocess.CompletedProcess:
    """Retry briefly: another task may be mid-edit (T02/T05 fork/atexit)."""
    last = None
    for attempt in range(3):
        last = run(["./build.sh", "--full", "--out", "build/T18-full"], timeout=180)
        if last.returncode == 0:
            return last
        if attempt < 2:
            print(f"build attempt {attempt + 1} failed; retrying", file=sys.stderr)
            import time
            time.sleep(2)
    return last


def fail(msg: str, proc: subprocess.CompletedProcess | None = None) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)
    if proc is not None:
        print("--- stdout ---", file=sys.stderr)
        print(proc.stdout, file=sys.stderr)
        print("--- stderr ---", file=sys.stderr)
        print(proc.stderr, file=sys.stderr)
    raise SystemExit(1)


def main() -> int:
    if os.environ.get("BE_RPC_SKIP_BUILD") != "1":
        p = build_full()
        if p.returncode != 0:
            fail("full bridge build failed", p)

    fast = os.environ.get("BE_RPC_FAST")
    cmd = [
        str(ROOT / "tools" / "rpcprobe" / "rpcprobe"),
        "suite", "--cases", "tests/cases/T18", "--lib", "mock",
        "--out", str(OUT), "--json",
    ]
    if fast:
        cmd += ["--fast", fast]
    p = run(cmd, timeout=180)
    if p.returncode != 0:
        fail("rpcprobe mock suite reported a mismatch", p)
    result = json.loads(p.stdout)
    if not result.get("equivalent"):
        fail("result.json says not equivalent", p)

    cov = result["coverage"]
    if not fast:
        if cov["functions_selected"] != 385 or cov["functions_declared"] != 385:
            fail(f"function coverage is not 385/385: {cov}", p)
        if cov["protos_exercised"] != 141:
            fail(f"expected 141 end-to-end protos, got {cov['protos_exercised']}", p)
        if cov["protos_declared"] != 143:
            fail(f"expected 143 declared protos, got {cov['protos_declared']}", p)
        if cov["protos_unbound_names"] != [
            "browserEngineBackupDirStateCallback", "sestonDragCallback"
        ]:
            fail(f"unexpected unbound protos: {cov['protos_unbound_names']}", p)
        if result["cases"] < 1400:
            fail(f"too few cases: {result['cases']}", p)
        if result["callback_events"] < 1000:
            fail(f"too few callback events: {result['callback_events']}", p)
        if result["diffs"]:
            fail(f"{len(result['diffs'])} diffs", p)

    # Mandatory negative self-test.
    p = run([str(ROOT / "tools" / "rpcprobe" / "rpcprobe"), "selftest",
             "--out", str(ROOT / "build" / "T18" / "rpcprobe" / "selftest"),
             "--json"], timeout=120)
    if p.returncode != 0:
        fail("rpcprobe selftest failed", p)
    self_result = json.loads(p.stdout)
    if self_result.get("selftest") != "pass":
        fail(f"selftest did not pass: {self_result}", p)
    if self_result.get("perturbation_diffs", 0) <= 0:
        fail("perturbation was not detected", p)
    if self_result.get("restored_diffs", 1) != 0:
        fail("restored run still has diffs", p)

    print(
        f"PASS: rpcprobe mock matrix {cov['functions_selected']}/"
        f"{cov['functions_declared']} functions, "
        f"{result['cases']} cases, {result['callback_events']} callbacks, "
        f"0 diffs; selftest detected {self_result['perturbation_diffs']} "
        f"perturbed diffs and restored cleanly"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
