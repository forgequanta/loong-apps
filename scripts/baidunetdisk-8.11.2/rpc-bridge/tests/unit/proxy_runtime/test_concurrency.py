#!/usr/bin/env python3
"""T01: 8 threads x 1000 concurrent calls, no fd leak, no deadlock.

The harness reports /proc/self/fd before and after; the numbers must match.
The reader thread is the only consumer of the socket, so this also proves the
pending table + condvar hand-off has no lost/wrong wakeups.
"""

from __future__ import annotations

import re
import sys
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402

THREADS = 8
ITERS = 1000


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    sock = str(tmp / "sock")
    harness = F.build_harness()

    with F.FakeServer(sock) as srv:
        proc = F.run_harness(harness, ["concurrency", sock, THREADS, ITERS],
                             timeout=180)
        m = re.search(r"fd_before=(\d+) fd_after=(\d+) calls=(\d+)", proc.stdout)
        assert m, f"missing fd counters in output:\n{proc.stdout}"
        before, after, calls = (int(x) for x in m.groups())
        assert before == after, f"fd leak: {before} -> {after}"
        assert calls == THREADS * ITERS
        assert "harness: PASS" in proc.stdout, proc.stdout

    assert len(srv.requests) == THREADS * ITERS, len(srv.requests)
    # every response echoed the per-thread unique value: no cross-talk between
    # waiters is only visible client-side, which the harness already checks.
    ids = [r["request_id"] for r in srv.requests]
    assert len(ids) == len(set(ids)), "request_id was reused"
    assert not srv.errors, srv.errors
    print(f"PASS concurrency: {THREADS}x{ITERS} calls, fds {before}=={after}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
