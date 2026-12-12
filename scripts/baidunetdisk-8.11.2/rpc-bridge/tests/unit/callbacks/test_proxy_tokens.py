#!/usr/bin/env python3
"""T04: proxy token registry semantics and register/unregister races."""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cb_proto as P  # noqa: E402


def main() -> int:
    root = pathlib.Path(os.environ.get("BE_ROOT", pathlib.Path(__file__).resolve().parents[3]))
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP", "/tmp/opencode/be-T04-tokens"))
    tmp.mkdir(parents=True, exist_ok=True)
    harness = P.compile_proxy_harness(root, tmp / "build")
    proc = subprocess.run([str(harness), "tokens"], capture_output=True, text=True,
                          timeout=60)
    sys.stdout.write(proc.stdout)
    if proc.stderr:
        sys.stderr.write(proc.stderr)
    assert proc.returncode == 0, f"harness rc={proc.returncode}"
    assert "OK tokens ok=1" in proc.stdout, proc.stdout
    print("PASS proxy token registry: reuse, generation, reset, 8-thread races")
    return 0


if __name__ == "__main__":
    sys.exit(main())
