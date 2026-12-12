#!/usr/bin/env python3
"""T18 phase 1 substrate check: build the x86_64 ABI mock and exercise it.

This test never needs the real libbrowserengine or Electron.  It proves:

  1. tests/mock/mock_abi.c is generated from common/api.json and current;
  2. tests/mock/mock_abi_build.sh produces an x86-64 ELF shared object;
  3. exactly the 385 api.json functions are exported as browser_engine_*;
  4. an x86_64 dlopen harness can call representative functions across every
     value kind, including callback ordering, a string-returning callback,
     FreeStr free, string arrays, void*, and inout;
  5. two separate processes produce an identical transcript (determinism).
"""

from __future__ import annotations

import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

ROOT = Path(os.environ.get("BE_ROOT") or Path(__file__).resolve().parents[2])
TMP = Path(os.environ.get("BE_TEST_TMP") or "/tmp/opencode/t18-substrate")
API = ROOT / "common" / "api.json"
MOCK_SRC = ROOT / "tests" / "mock" / "mock_abi.c"
MOCK_LIB = ROOT / "tests" / "mock" / "build" / "libmockabi.so"
HARNESS_SRC = ROOT / "tests" / "rpc_equivalence" / "direct_selftest.c"


def run(cmd: list[str], *, timeout: int = 180, env: dict | None = None) -> subprocess.CompletedProcess:
    print("+ " + " ".join(cmd), flush=True)
    return subprocess.run(
        cmd,
        cwd=ROOT,
        text=True,
        capture_output=True,
        timeout=timeout,
        env=env,
    )


def fail(msg: str, proc: subprocess.CompletedProcess | None = None) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)
    if proc is not None:
        if proc.stdout:
            print("--- stdout ---", file=sys.stderr)
            print(proc.stdout, file=sys.stderr)
        if proc.stderr:
            print("--- stderr ---", file=sys.stderr)
            print(proc.stderr, file=sys.stderr)
    raise SystemExit(1)


def main() -> int:
    TMP.mkdir(parents=True, exist_ok=True)

    if shutil.which("zig") is None:
        print("SKIP: zig not found")
        return 77

    api = json.loads(API.read_text(encoding="utf-8"))
    expected = sorted(f["name"] for f in api["funcs"])

    # 1. generator freshness -------------------------------------------------
    p = run([sys.executable, "tools/gen_mock_abi.py", "--check"])
    if p.returncode != 0:
        fail("mock_abi.c is not generated from the current api.json", p)

    # 2. build ---------------------------------------------------------------
    p = run(["bash", "tests/mock/mock_abi_build.sh"])
    if p.returncode != 0:
        fail("mock_abi_build.sh failed", p)
    if not MOCK_LIB.is_file():
        fail(f"missing mock library {MOCK_LIB}")

    fout = run(["file", str(MOCK_LIB)]).stdout
    if "x86-64" not in fout or "shared object" not in fout:
        fail(f"mock library is not an x86-64 shared object: {fout.strip()}")

    # 3. exported symbols ----------------------------------------------------
    p = run(["nm", "-D", "--defined-only", str(MOCK_LIB)])
    if p.returncode != 0:
        fail("nm failed on the mock library", p)
    exported: list[str] = []
    for line in p.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[-1].startswith("browser_engine_"):
            if parts[-2] != "T":
                fail(f"browser_engine symbol is not a global text symbol: {line}")
            exported.append(parts[-1])
    exported.sort()
    if exported != expected:
        missing = sorted(set(expected) - set(exported))
        extra = sorted(set(exported) - set(expected))
        fail(
            f"exported browser_engine_* set mismatch: {len(exported)} != "
            f"{len(expected)}; missing={missing[:10]} extra={extra[:10]}"
        )
    all_defined = [
        line for line in p.stdout.splitlines()
        if line.strip() and not line.strip().endswith(":")
    ]
    if len(all_defined) != len(expected):
        fail(
            f"mock library exports {len(all_defined)} defined dynamic symbols, "
            f"expected exactly {len(expected)} (no helper exports)"
        )

    # No browser_engine_* may be left undefined (it would need the real lib).
    p = run(["nm", "-D", "--undefined-only", str(MOCK_LIB)])
    undef = [
        line.split()[-1]
        for line in p.stdout.splitlines()
        if line.split() and line.split()[-1].startswith("browser_engine_")
    ]
    if undef:
        fail(f"mock library has undefined browser_engine symbols: {undef[:10]}")

    # 4. compile and run the x86_64 direct harness ---------------------------
    exe = TMP / "direct_selftest"
    p = run([
        "zig", "cc", "-target", "x86_64-linux-gnu.2.28", "-O2",
        "-Wall", "-Wextra", "-o", str(exe), str(HARNESS_SRC), "-ldl",
    ])
    if p.returncode != 0:
        fail("could not compile direct_selftest.c for x86_64", p)

    run1 = run([str(exe), str(MOCK_LIB)])
    if run1.returncode != 0:
        fail("direct_selftest failed", run1)
    if "SELFTEST PASS" not in run1.stdout:
        fail("direct_selftest did not report SELFTEST PASS", run1)

    run2 = run([str(exe), str(MOCK_LIB)])
    if run2.returncode != 0:
        fail("direct_selftest failed on the second run", run2)
    if run1.stdout != run2.stdout:
        fail("direct_selftest transcript is not deterministic across processes",
             run2)

    # Sanity-check a few transcript facts so a broken mock cannot simply
    # print a constant PASS line.
    for needle in (
        "mock-string:browser_engine_get_version:",
        "mock-freestr:browser_engine_get_param_by_id:",
        "mock-freestr:browser_engine_backup_append_dirs:",
        "mock-cb:3174877388:",
        "mock-cb:892530934:",
        "mock-cb:3267872898:",
        "media_get_frame_rate: ret=",
        "inout=2.75",
        "inout_scalars: bool=1",
        "SELFTEST PASS",
    ):
        if needle not in run1.stdout:
            fail(f"direct_selftest transcript missing {needle!r}", run1)

    print(
        f"PASS: x86_64 mock: {len(exported)} symbols; "
        f"direct transcript deterministic ({len(run1.stdout.splitlines())} lines)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
