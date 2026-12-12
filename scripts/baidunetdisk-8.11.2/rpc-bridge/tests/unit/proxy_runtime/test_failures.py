#!/usr/bin/env python3
"""T01: delayed responses, timeouts, mid-message disconnect and server restart.

Each case uses its own socket/server so a torn-down connection can never make
the next case flaky.  Everything runs in this process; no orphan children.
"""

from __future__ import annotations

import sys
import time
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402


def case_delayed(tmp, harness):
    sock = str(tmp / "sock-delayed")
    with F.FakeServer(sock) as srv:
        t0 = time.monotonic()
        F.run_harness(harness, ["delayed", sock])
        dt = time.monotonic() - t0
        assert 0.25 <= dt < 10, f"unexpected elapsed {dt}"
    assert [r["fn_id"] for r in srv.requests] == [F.FN_SLOW]


def case_timeout(tmp, harness):
    sock = str(tmp / "sock-timeout")
    with F.FakeServer(sock) as srv:
        # harness: FN_NO_REPLY with a 300 ms timeout, then a normal call on the
        # same connection (which must still work: no stuck reader).
        F.run_harness(harness, ["timeout", sock])
    fns = [r["fn_id"] for r in srv.requests]
    assert fns == [F.FN_NO_REPLY, F.FN_ECHO_U32], fns


def case_disconnect(tmp, harness):
    sock = str(tmp / "sock-disconnect")
    with F.FakeServer(sock) as srv:
        # harness asserts BE_ERR_DISCONNECTED, is_connected()==0, fd==-1 and
        # that the following call lazily reconnects (the server is still
        # listening) and succeeds again.
        F.run_harness(harness, ["disconnect", sock])
    assert [r["fn_id"] for r in srv.requests] == [F.FN_PARTIAL, F.FN_ECHO_U32]
    assert srv.connections == 2, f"expected one lazy reconnect, got {srv.connections}"


def case_reconnect(tmp, harness):
    sock = str(tmp / "sock-reconnect")
    with F.FakeServer(sock) as srv:
        # harness: call, server closes, reconnect, call again
        F.run_harness(harness, ["reconnect", sock])
        for _ in range(100):
            if srv.connections >= 2:
                break
            time.sleep(0.02)
    fns = [r["fn_id"] for r in srv.requests]
    assert fns == [F.FN_ECHO_U32, F.FN_CLOSE_AFTER, F.FN_ECHO_U32], fns
    assert srv.connections == 2, f"expected a reconnect, got {srv.connections}"
    assert not srv.errors, srv.errors


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    harness = F.build_harness()

    case_delayed(tmp, harness)
    case_timeout(tmp, harness)
    case_disconnect(tmp, harness)
    case_reconnect(tmp, harness)

    print("PASS failures: delayed, timeout, mid-message EOF, reconnect")
    return 0


if __name__ == "__main__":
    sys.exit(main())
