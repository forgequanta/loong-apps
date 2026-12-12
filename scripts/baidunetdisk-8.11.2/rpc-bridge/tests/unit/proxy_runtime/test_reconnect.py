#!/usr/bin/env python3
"""T01: crash recovery + reconnect cooldown (E2E follow-up).

E2E reported: after `kill -9` of be-server the app kept returning -1019 for 152
calls with no spawn attempt, because `auto_connect_tried` latched forever.

Cases (mock be_client_lifecycle_ensure counts calls and asks this driver to
kill / restart the fake server):

  crash/restart  in test_lifecycle.py: a plain call after the crash drives one
                 ensure() and recovers (asserted < 2 s there).

  cooldown       crash -> 1 failed attempt -> 100 calls inside the cooldown
                 return NOT_CONNECTED immediately with ZERO ensure calls ->
                 after the cooldown exactly one more attempt.

  explicit path  crash -> the call reconnects by retrying connect() only,
                 ensure() is never called (no spawn possible).
"""

from __future__ import annotations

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


def case_cooldown(tmp: pathlib.Path, harness: str) -> None:
    sock = str(tmp / "cooldown.sock")
    log = tmp / "cooldown.log"
    phase = tmp / "cooldown-phase"
    phase.mkdir(exist_ok=True)
    failfile = tmp / "ensure-fail"
    for p in (phase / "k1", phase / "killed", failfile):
        try:
            p.unlink()
        except FileNotFoundError:
            pass

    srv = F.FakeServer(sock).start()
    servers = {"cur": srv}

    def driver() -> None:
        if not wait_for(lambda: (phase / "k1").exists(), 20):
            return
        servers["cur"].stop()               # kill the server
        failfile.write_text("fail")         # ensure() now fails immediately
        (phase / "killed").write_text("killed")

    th = threading.Thread(target=driver, name="t01-cooldown-driver", daemon=True)
    th.start()
    try:
        proc = F.run_harness(
            harness, ["reconnect-cooldown", str(phase)],
            env={"BE_HARNESS_SOCK": sock,
                 "BE_HARNESS_ENSURE_LOG": str(log),
                 "BE_HARNESS_ENSURE_FAIL_FILE": str(failfile)},
            timeout=90)
        th.join(10)
        assert "harness: PASS" in proc.stdout, proc.stdout + proc.stderr
        m = re.search(r"ensure_calls=(\d+) burst_ms=(\d+)", proc.stdout)
        assert m, proc.stdout
        calls, burst_ms = int(m.group(1)), int(m.group(2))
        # initial connect + one post-crash attempt + one post-cooldown attempt
        assert calls == 3, f"expected 3 ensure calls, got {calls}"
        assert burst_ms < 500, f"100 cooldown calls took {burst_ms} ms"
        assert ensure_calls(log) == 3, ensure_calls(log)
        print(f"  ok: 100 cooldown calls in {burst_ms} ms, "
              f"1 spawn attempt per window")
    finally:
        servers["cur"].stop()


def case_explicit(tmp: pathlib.Path, harness: str) -> None:
    sock = str(tmp / "explicit.sock")
    log = tmp / "explicit.log"
    phase = tmp / "explicit-phase"
    phase.mkdir(exist_ok=True)
    for name in ("k1", "killed"):
        try:
            (phase / name).unlink()
        except FileNotFoundError:
            pass

    srv = F.FakeServer(sock).start()
    servers = {"cur": srv}

    def driver() -> None:
        if not wait_for(lambda: (phase / "k1").exists(), 20):
            return
        servers["cur"].stop()
        (phase / "killed").write_text("killed")
        time.sleep(0.3)
        servers["cur"] = F.FakeServer(sock).start()

    th = threading.Thread(target=driver, name="t01-explicit-driver", daemon=True)
    th.start()
    try:
        proc = F.run_harness(
            harness, ["reconnect-explicit", sock, str(phase)],
            env={"BE_HARNESS_SOCK": sock,
                 "BE_HARNESS_ENSURE_LOG": str(log)},
            timeout=90)
        th.join(10)
        assert "harness: PASS" in proc.stdout, proc.stdout + proc.stderr
        assert "ensure_calls=0" in proc.stdout, proc.stdout
        assert ensure_calls(log) == 0, "explicit path must never spawn"
        print("  ok: explicit path reconnected by connect() retry, ensure=0")
    finally:
        servers["cur"].stop()


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    harness = F.build_harness(mock_lifecycle=True)

    case_explicit(tmp, harness)
    case_cooldown(tmp, harness)

    print("PASS reconnect: crash recovery via ensure, cooldown bounds spawns")
    return 0


if __name__ == "__main__":
    sys.exit(main())
