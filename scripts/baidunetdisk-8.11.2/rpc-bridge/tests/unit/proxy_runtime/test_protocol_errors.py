#!/usr/bin/env python3
"""T01: corrupt magic / version / payload_len must fail cleanly.

The server deliberately answers with a broken frame.  The proxy must return a
precise negative BE_ERR_* to the caller, mark the connection dead and never
crash, abort or allocate 2 GiB.
"""

from __future__ import annotations

import sys
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402

CASES = [
    # (subcommand argument, expected ERROR status the proxy reports upstream)
    ("magic", -1002, "bad magic -> BE_ERR_BAD_MAGIC"),
    ("version", -1003, "version 8 -> BE_ERR_VERSION"),
    ("len", -1004, "payload_len 16 MiB + 1 -> BE_ERR_MSG_TOO_LARGE"),
]


def run_case(tmp, harness, name, expect_status):
    sock = str(tmp / f"sock-{name}")
    with F.FakeServer(sock) as srv:
        # rc==0 means the harness saw exactly the expected BE_ERR_*: it asserts
        # the precise status internally (BE_ERR_BAD_MAGIC / BE_ERR_VERSION /
        # BE_ERR_MSG_TOO_LARGE) and that the client disconnected.
        proc = F.run_harness(harness, ["corrupt", sock, name])
        assert "harness: PASS" in proc.stdout, proc.stdout
        # The proxy tries to report the protocol problem back to the peer before
        # closing.  That frame is best-effort (the server may already be gone),
        # but when it arrives it must carry the precise status.
        for err in srv.errors:
            assert err["status"] == expect_status, err
    return srv


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    harness = F.build_harness()

    for name, expect_status, desc in CASES:
        run_case(tmp, harness, name, expect_status)
        print(f"  ok: {desc}")

    # A version below ours is only a warning: the call must still succeed.
    sock = str(tmp / "sock-mismatch")
    with F.FakeServer(sock) as srv:
        proc = F.run_harness(harness, ["mismatch", sock])
        assert "harness: PASS" in proc.stdout, proc.stdout
        assert "differs" in proc.stderr, proc.stderr
        assert not srv.errors, srv.errors
    print("  ok: older version -> warning, call still served")

    # The process must not have died from a signal: run_harness raises on a
    # non-zero exit, and every case above exited 0 after asserting the status.
    print("PASS protocol errors: clean BE_ERR_* without a crash")
    return 0


if __name__ == "__main__":
    sys.exit(main())
