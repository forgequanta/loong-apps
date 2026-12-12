#!/usr/bin/env python3
"""T01: lifecycle latch regression (T05 integration bug).

T05 measured: connect=0 -> ping=0 -> kill server -> ping=-1019 ->
reconnect=-1016, spawns stays 1.  The proxy had latched "lifecycle_ensure was
already called" forever, so a dead server was never respawned.

This suite drives a mock be_client_lifecycle_ensure() (compiled into the
harness) that counts its calls and waits for this Python driver to (re)start
the fake server on the same socket path.  Three cases:

  crash/restart   call -> server killed -> call fails -> next connect calls
                  ensure exactly once more and recovers; a second close+connect
                  calls ensure once again (per-session latch).
  ensure failure  connect returns BE_ERR_NO_SERVER fast, once per connect
                  (no 5 s derived-path fallback) and the latch is reset.
  explicit path   BE_PROXY_SOCK / constructor path: ensure is never called.
"""

from __future__ import annotations

import os
import re
import sys
import threading
import time
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402


def ensure_calls(log: pathlib.Path) -> int:
    try:
        return len([ln for ln in log.read_text().splitlines() if "ensure" in ln])
    except FileNotFoundError:
        return 0


def wait_for(pred, timeout, step=0.02):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if pred():
            return True
        time.sleep(step)
    return False


def case_crash_restart(tmp: pathlib.Path, harness: str) -> None:
    sock = str(tmp / "lc.sock")
    log = tmp / "ensure.log"
    phase = tmp / "phase"
    phase.mkdir(exist_ok=True)
    for name in ("p1", "go"):
        try:
            (phase / name).unlink()
        except FileNotFoundError:
            pass

    srv = F.FakeServer(sock).start()
    servers = {"cur": srv}

    def driver() -> None:
        # The harness has made one successful call and is waiting for us.
        if not wait_for(lambda: (phase / "p1").exists(), 20):
            return
        servers["cur"].stop()          # server crash
        (phase / "go").write_text("go")
        # The harness's next connect calls ensure(); restart on the same path.
        if wait_for(lambda: ensure_calls(log) >= 2, 20):
            servers["cur"] = F.FakeServer(sock).start()

    th = threading.Thread(target=driver, name="t01-lifecycle-driver", daemon=True)
    th.start()
    try:
        proc = F.run_harness(harness, ["lifecycle", str(phase)],
                             env={"BE_HARNESS_SOCK": sock,
                                  "BE_HARNESS_ENSURE_LOG": str(log)},
                             timeout=90)
        th.join(20)
        assert "harness: PASS" in proc.stdout, proc.stdout + proc.stderr
        m = re.search(r"ensure_calls=(\d+)", proc.stdout)
        assert m, proc.stdout
        assert int(m.group(1)) == 3, (
            f"expected 3 ensure calls (initial, crash auto-reconnect, "
            f"close+connect), got {m.group(1)}")
        assert ensure_calls(log) == 3, ensure_calls(log)
        r = re.search(r"recover_ms=(\d+)", proc.stdout)
        assert r, proc.stdout
        # The post-crash call must recover through ensure within ~2 s.
        assert int(r.group(1)) < 2000, f"recovery took {r.group(1)} ms"
    finally:
        servers["cur"].stop()


def case_ensure_failure(tmp: pathlib.Path, harness: str) -> None:
    log = tmp / "ensure-fail.log"
    proc = F.run_harness(harness, ["lifecycle-fail"],
                         env={"BE_HARNESS_ENSURE_FAIL": "1",
                              "BE_HARNESS_ENSURE_LOG": str(log)},
                         timeout=30)
    m = re.search(r"ensure_calls=(\d+) d1=(\d+) d2=(\d+)", proc.stdout)
    assert m, proc.stdout + proc.stderr
    calls, d1, d2 = (int(x) for x in m.groups())
    assert calls == 2, f"latch not reset: ensure called {calls} times"
    # A derived-path fallback would cost BE_CONNECT_RETRIES x 100 ms (~5 s).
    assert d1 < 1500, f"first failing connect took {d1} ms (fallback path?)"
    assert d2 < 1500, f"second failing connect took {d2} ms"
    assert "harness: PASS" in proc.stdout
    print(f"  ok: ensure failure -> NO_SERVER in {d1}/{d2} ms, 2 calls")


def case_explicit(tmp: pathlib.Path, harness: str) -> None:
    sock = str(tmp / "explicit.sock")
    log = tmp / "explicit-ensure.log"
    with F.FakeServer(sock) as srv:
        proc = F.run_harness(harness, ["lifecycle-explicit", sock],
                             env={"BE_HARNESS_ENSURE_LOG": str(log),
                                  "BE_HARNESS_SOCK": str(tmp / "other.sock")},
                             timeout=30)
        assert "harness: PASS" in proc.stdout, proc.stdout + proc.stderr
        m = re.search(r"ensure_calls=(\d+)", proc.stdout)
        assert m and int(m.group(1)) == 0, (m and m.group(1), proc.stdout)
        assert srv.connections == 1
    assert ensure_calls(log) == 0, "explicit path must not consult lifecycle"
    print("  ok: explicit path -> ensure never called")


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    harness = F.build_harness(mock_lifecycle=True)

    case_explicit(tmp, harness)
    case_ensure_failure(tmp, harness)
    case_crash_restart(tmp, harness)

    print("PASS lifecycle: one ensure per reconnect after a crash, no fallback")
    return 0


if __name__ == "__main__":
    sys.exit(main())
