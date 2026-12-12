#!/usr/bin/env python3
"""T01: fork()/zygote guard (cross-task hazard reported by T05).

Chromium creates renderer processes with fork() and no exec(), so the child
inherits the proxy's socket fd and the parent's be-server stream.  Writing
there would interleave with the parent's protocol and waiting would block
until the call timeout.

The harness connects, forks, and the child calls be_client_call /
be_client_connect / be_client_close plus a fresh client under the simulated
T05 fork marker.  Requirements:

  * every child-side entry point returns BE_ERR_NOT_CONNECTED in <100 ms;
  * the inherited fd is neither written nor closed by the child;
  * the parent's connection and protocol stream keep working (ping + call);
  * the child opens no second connection (server sees exactly one).
"""

from __future__ import annotations

import sys
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    sock = str(tmp / "fork.sock")
    harness = F.build_harness()

    with F.FakeServer(sock) as srv:
        proc = F.run_harness(harness, ["fork-child", sock], timeout=60)
        assert "harness: PASS fork-child" in proc.stdout, proc.stdout + proc.stderr
        assert srv.connections == 1, f"child opened a connection: {srv.connections}"
        assert not srv.errors, srv.errors
        assert not srv.notes, srv.notes

    # Exactly the parent's three messages: call(1), ping, call(11).  A child
    # that wrote to the inherited fd would add call(7) here.
    fns = [(r["fn_id"], r["args"][0]["v"] if r["args"] else None)
           for r in srv.requests]
    assert fns == [(F.FN_ECHO_U32, 1), (F.FN_PING, None),
                   (F.FN_ECHO_U32, 11)], fns

    print("PASS fork: child fails fast in <100 ms, parent stream intact, "
          "fd not closed, no extra connection")
    return 0


if __name__ == "__main__":
    sys.exit(main())
