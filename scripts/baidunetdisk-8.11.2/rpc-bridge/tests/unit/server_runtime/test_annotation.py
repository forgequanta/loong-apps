#!/usr/bin/env python3
"""T02: compile+run the call-info annotation fallback test (x86_64)."""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
CASE = pathlib.Path(__file__).resolve().parent / "test_annotation_t02.c"


def main() -> int:
    if not CASE.exists():
        print(f"missing {CASE}")
        return 1
    tmp_env = os.environ.get("BE_TEST_TMP")
    if tmp_env:
        tmp = pathlib.Path(tmp_env)
    else:
        import tempfile

        tmp = pathlib.Path(tempfile.mkdtemp(prefix="t02-annot-", dir="/tmp/opencode"))
    tmp.mkdir(parents=True, exist_ok=True)
    exe = tmp / "test_annotation_t02"
    cmd = [
        "zig", "cc",
        "-target", "x86_64-linux-gnu.2.28",
        "-std=c11", "-O1", "-g", "-Wall", "-Wextra", "-Werror",
        "-I", str(ROOT),
        str(CASE),
        str(ROOT / "server" / "values.c"),
        str(ROOT / "server" / "library.c"),
        "-pthread", "-ldl",
        "-o", str(exe),
    ]
    subprocess.run(cmd, check=True)
    res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    sys.stdout.write(res.stdout)
    sys.stderr.write(res.stderr)
    if res.returncode != 0:
        print(f"test_annotation_t02 exited {res.returncode}")
        return 1
    print("ok: annotation test")
    return 0


if __name__ == "__main__":
    sys.exit(main())
