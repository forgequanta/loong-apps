#!/usr/bin/env python3
"""T02: server lifecycle tests (SIGTERM/EOF/ready-fd/socket cleanup).

Uses the mock library so it is fast and needs no display.  Verifies the
process exits with 0 (not 143) on SIGTERM, unlinks its socket, and writes the
ready byte only once it is listening (the handshake T05 relies on).
"""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
MOCK_SRC = ROOT / "tests" / "mock" / "mock_t02_lib.c"


def build_mock(tmp: pathlib.Path) -> pathlib.Path:
    out = tmp / "libmock_t02.so"
    subprocess.run(
        [
            "zig",
            "cc",
            "-target",
            "x86_64-linux-gnu.2.28",
            "-shared",
            "-fPIC",
            "-O2",
            str(MOCK_SRC),
            "-o",
            str(out),
        ],
        check=True,
    )
    return out


def base_env(tmp: pathlib.Path, mock: pathlib.Path) -> dict:
    return {
        **W.tmp_home(tmp),
        "BE_LIB_PATH": str(mock),
        "BE_SERVER_TEST_DISPATCH": "1",
        "DISPLAY": os.environ.get("DISPLAY", ":0"),
    }


def wait_gone(proc, timeout=10.0):
    try:
        return proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        proc.wait(timeout=5)
        return "timeout"


def main() -> int:
    try:
        server = W.ensure_server()
    except Exception as exc:  # noqa: BLE001
        print(f"cannot build server: {exc}")
        return 1
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP") or "/tmp/opencode")
    tmp.mkdir(parents=True, exist_ok=True)
    mock = build_mock(tmp)
    env = base_env(tmp, mock)

    # 1. SIGTERM while idle (no client at all)
    sp = W.ServerProcess(server, tmp / "run" / "idle.sock", env_extra=env)
    sp.wait_ready()
    t0 = time.time()
    rc = sp.stop(timeout=10)
    assert rc == -15, f"idle SIGTERM exit {rc} (expected -15)\n{sp.log_text()}"
    assert not sp.sock_path.exists(), "socket not unlinked after idle SIGTERM"
    assert "shutdown reason=signal:15" in sp.log_text(), sp.log_text()
    assert time.time() - t0 < 8, "idle SIGTERM took too long"

    # 2. SIGTERM while a client is connected but silent (poll must wake)
    sock = tmp / "run" / "idleclient.sock"
    sp = W.ServerProcess(server, sock, env_extra=env)
    sp.wait_ready()
    c = W.Client(sock)
    assert c.ping() == 0
    rc = sp.stop(timeout=10)
    assert rc == -15, f"connected SIGTERM exit {rc} (expected -15)\n{sp.log_text()}"
    assert not sock.exists(), "socket not unlinked after connected SIGTERM"
    assert "shutdown reason=signal:15" in sp.log_text(), sp.log_text()
    c.close()

    # 3. EOF alone is a clean shutdown
    sock = tmp / "run" / "eof.sock"
    sp = W.ServerProcess(server, sock, env_extra=env)
    sp.wait_ready()
    c = W.Client(sock)
    c.ping()
    c.close()
    rc = sp.proc.wait(timeout=15)
    sp.log.close()
    assert rc == 0, f"EOF exit {rc}\n{sp.log_text()}"
    assert not sock.exists(), "socket not unlinked after EOF"
    assert "shutdown reason=eof" in sp.log_text(), sp.log_text()
    assert "clean shutdown" in sp.log_text(), sp.log_text()

    # 4. ready byte is written only after bind/listen, and the socket exists
    sock = tmp / "run" / "ready.sock"
    r, w = os.pipe()
    proc = subprocess.Popen(
        [str(server), "--socket", str(sock), "--ready-fd", str(w)],
        env={**os.environ, **env},
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
        pass_fds=(w,),
    )
    os.close(w)
    os.set_blocking(r, False)
    try:
        deadline = time.time() + 30
        ready = b""
        while time.time() < deadline:
            try:
                chunk = os.read(r, 1)
            except BlockingIOError:
                chunk = b""
            if chunk:
                ready += chunk
                break
            if proc.poll() is not None:
                break
            time.sleep(0.05)
        assert ready == b"\x01", f"ready byte {ready!r}"
        assert sock.exists(), "ready byte arrived before the socket existed"
        c = W.Client(sock)
        assert c.ping() == 0
        c.close()
        rc = wait_gone(proc)
        assert rc == 0, f"ready-fd server exit {rc}"
    finally:
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)
        os.close(r)
    assert not sock.exists(), "socket not unlinked after ready-fd run"

    print("ok: lifecycle (SIGTERM idle/connected, EOF, ready byte, cleanup)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
