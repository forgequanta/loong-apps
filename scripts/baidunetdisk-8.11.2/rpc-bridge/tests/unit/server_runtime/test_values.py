#!/usr/bin/env python3
"""T02: value codec unit test (server/values.c) on the x86_64 target.

Compiles tests/unit/server_runtime/test_values_t02.c together with
server/values.c for x86_64-linux-gnu.2.28 and runs it (natively through
binfmt/LATX on loong64).  No real library is involved.
"""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
CASE = pathlib.Path(__file__).resolve().parent / "test_values_t02.c"


def main() -> int:
    if not CASE.exists():
        print(f"missing {CASE}")
        return 1
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP") or "/tmp/opencode")
    tmp.mkdir(parents=True, exist_ok=True)
    exe = tmp / "test_values_t02"
    cmd = [
        "zig",
        "cc",
        "-target",
        "x86_64-linux-gnu.2.28",
        "-std=c11",
        "-O1",
        "-g",
        "-Wall",
        "-Wextra",
        "-Werror",
        "-I",
        str(ROOT),
        str(CASE),
        str(ROOT / "server" / "values.c"),
        "-pthread",
        "-lm",
        "-o",
        str(exe),
    ]
    subprocess.run(cmd, check=True)
    res = subprocess.run([str(exe)], capture_output=True, text=True, timeout=120)
    sys.stdout.write(res.stdout)
    sys.stderr.write(res.stderr)
    if res.returncode != 0:
        print(f"test_values_t02 exited {res.returncode}")
        return 1
    print("ok: values codec")
    return 0


if __name__ == "__main__":
    sys.exit(main())
