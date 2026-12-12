#!/usr/bin/env python3
"""T01: proxy-side special-function registry (proxy/special.h).

Registration is constructor-based and shared with T06/G1..G7; the registry
itself is implemented by T01 in proxy/runtime.c.  The C harness exercises
name registration, explicit ids, idempotent duplicates, BE_ERR_DUPLICATE,
lookup by id and by name, handler failure propagation and unregister.
"""

from __future__ import annotations

import sys
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402


def main() -> int:
    F.require_zig()
    harness = F.build_harness()
    proc = F.run_harness(harness, ["special"])
    assert "harness: PASS special" in proc.stdout, proc.stdout
    print("PASS special: registry semantics (register/id/duplicate/unregister)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
