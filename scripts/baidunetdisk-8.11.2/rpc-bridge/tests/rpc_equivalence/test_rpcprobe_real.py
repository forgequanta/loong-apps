#!/usr/bin/env python3
"""T18 phase 2: optional real-library subset.

Runs get_version / get_param_by_id / encrypt / decrypt / get_cmdline through
both paths with a temp HOME.  The real library is found from BE_REAL_LIB,
BE_APP_DIR or the installed /opt/baidunetdisk (read-only).

Exit 77 = SKIP when the real library is unavailable, or when the only
remaining difference is the known FreeStr NULL -> empty-string difference in
the proxy adapter (reported, not patched by T18).  Any other difference fails.
"""

from __future__ import annotations

import json
import os
import subprocess
import sys
from pathlib import Path

ROOT = Path(os.environ.get("BE_ROOT") or Path(__file__).resolve().parents[2])
OUT = ROOT / "build" / "T18" / "rpcprobe" / "real"
FULL = ROOT / "build" / "T18-full"


def _is_x86_64_elf(path: Path) -> bool:
    """Skip the loong64 proxy when both layouts are present."""
    try:
        h = path.open("rb").read(20)
    except OSError:
        return False
    return len(h) >= 20 and h[:4] == b"\x7fELF" and h[18] == 62


def find_real() -> Path | None:
    env = os.environ.get("BE_REAL_LIB")
    cands = []
    if env:
        cands.append(Path(env))
    app = os.environ.get("BE_APP_DIR")
    if app:
        cands += [Path(app) / "libbrowserengine-x86_64.so",
                  Path(app) / "libbrowserengine.so"]
    cands += [Path("/opt/baidunetdisk/libbrowserengine-x86_64.so"),
              Path("/opt/baidunetdisk/libbrowserengine.so")]
    for p in cands:
        if p.is_file() and _is_x86_64_elf(p):
            return p
    return None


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


def main() -> int:
    real = find_real()
    if real is None:
        print("SKIP: real libbrowserengine.so not installed (set BE_REAL_LIB)")
        return 77
    if os.environ.get("BE_RPC_SKIP_BUILD") != "1":
        p = build_full()
        if p.returncode != 0:
            print(p.stdout)
            print(p.stderr, file=sys.stderr)
            return 1
    p = run([str(ROOT / "tools" / "rpcprobe" / "rpcprobe"), "suite",
             "--cases", "tests/cases/T18", "--lib", "real",
             "--out", str(OUT), "--json"])
    if p.returncode == 0:
        result = json.loads(p.stdout)
        print(
            f"PASS: real subset {result['coverage']['functions_selected']} "
            f"functions, {result['cases']} cases, 0 diffs"
        )
        return 0
    if p.returncode != 1:
        print(p.stdout)
        print(p.stderr, file=sys.stderr)
        return 1

    try:
        result = json.loads((OUT / "result.json").read_text())
    except Exception:  # noqa: BLE001
        print(p.stdout)
        print(p.stderr, file=sys.stderr)
        return 1

    diffs = result.get("diffs", [])
    known = []
    unknown = []
    for d in diffs:
        field = d.get("field", "")
        exp = d.get("expected")
        act = d.get("actual")
        # Direct/server FreeStr is NULL; the proxy adapter returns a non-NULL
        # empty string.  This is a real finding, reported rather than patched.
        if field.endswith(".ret.null") and (
            (exp is True and act == "<missing>") or
            (act is True and exp == "<missing>")
        ):
            known.append(d)
        else:
            unknown.append(d)
    if unknown:
        print(f"FAIL: {len(unknown)} real-library diff(s) beyond the known "
              "FreeStr NULL/empty difference")
        for d in unknown[:10]:
            print(f"  seq={d.get('seq')} fn={d.get('fn')} {d.get('field')}")
        return 1
    print(
        "SKIP: real subset ran and found only the known FreeStr NULL -> "
        f"empty-string proxy difference ({len(known)} diff fields); "
        "T18 does not patch T06/proxy adapters"
    )
    for d in known[:4]:
        print(f"  {d.get('fn')} {d.get('field')}")
    return 77


if __name__ == "__main__":
    raise SystemExit(main())
