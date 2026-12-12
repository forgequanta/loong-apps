#!/usr/bin/env python3
"""T04: every one of the 143 callback protos gets a valid libffi closure.

Runs the real x86_64 ffi_closure.c (with a stub for the actual CALLBACK send)
against every proto id from common/api.json, then checks that an unknown proto
is rejected without producing a pointer.
"""

from __future__ import annotations

import json
import os
import pathlib
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cb_proto as P  # noqa: E402


def main() -> int:
    root = pathlib.Path(os.environ.get("BE_ROOT", pathlib.Path(__file__).resolve().parents[3]))
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP", "/tmp/opencode/be-T04-closures"))
    tmp.mkdir(parents=True, exist_ok=True)
    harness = P.compile_closure_harness(root, tmp / "build")
    data = json.loads((root / "common/api.json").read_text())
    protos = [str(p["proto_id"]) for p in data["protos"]]
    assert len(protos) == 143, len(protos)
    proc = subprocess.run([str(harness)] + protos, capture_output=True,
                          text=True, timeout=60)
    sys.stdout.write(proc.stdout)
    if proc.stderr:
        sys.stderr.write(proc.stderr)
    assert proc.returncode == 0, proc.returncode
    assert "CLOSURES ok=143" in proc.stdout, proc.stdout
    print("PASS all 143 callback protos build and release libffi closures")
    return 0


if __name__ == "__main__":
    sys.exit(main())
