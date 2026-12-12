#!/usr/bin/env python3
"""T02: signal diagnostics, SIGPIPE immunity, shutdown-reason logging.

(a) raise(SIGTERM) after ready -> one diagnostic line + backtrace-free fatal
    line, graceful cleanup, then the process dies with the *same* signal.
(b) a client that resets the connection (SO_LINGER 0) must not kill the server
    via SIGPIPE; it logs a client-error/eof shutdown and exits 0.
(d) EOF shutdown logs reason=eof and "clean shutdown".
(c) the parent watchdog lives in test_process_hygiene.py.
"""

from __future__ import annotations

import os
import pathlib
import select
import socket
import struct
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
MOCK_SRC = ROOT / "tests" / "mock" / "mock_t02_lib.c"


def build_mock(tmp: pathlib.Path) -> pathlib.Path:
    out = tmp / "libmock_t02.so"
    subprocess.run(
        ["zig", "cc", "-target", "x86_64-linux-gnu.2.28", "-shared", "-fPIC",
         "-O2", str(MOCK_SRC), "-o", str(out)],
        check=True,
    )
    return out


def base_env(tmp: pathlib.Path, mock: pathlib.Path, **extra) -> dict:
    env = {
        **W.tmp_home(tmp),
        "BE_LIB_PATH": str(mock),
        "BE_SERVER_TEST_DISPATCH": "1",
        "BE_CLIENT_CMDLINE": "baidunetdisk|--no-sandbox",
        "DISPLAY": os.environ.get("DISPLAY", ":0"),
    }
    env.update({k: str(v) for k, v in extra.items()})
    return env


def case_raise(server, tmp, mock) -> None:
    sock = tmp / "run" / "raise.sock"
    log = tmp / "run" / "raise.log"
    r, w = os.pipe()
    env = base_env(tmp, mock, BE_SERVER_TEST_RAISE="15", BE_READY_FD=str(w))
    with open(log, "wb") as fp:
        proc = subprocess.Popen(
            [str(server), "--socket", str(sock), "--ready-fd", str(w)],
            env=env, stdout=fp, stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL, pass_fds=(w,),
        )
    os.close(w)
    try:
        os.set_blocking(r, False)
        deadline = time.time() + 20
        ready = b""
        while time.time() < deadline and not ready:
            try:
                ready = os.read(r, 1)
            except BlockingIOError:
                ready = b""
            if not ready:
                time.sleep(0.02)
        assert ready == b"\x01", f"no ready byte; rc={proc.poll()}"
        rc = proc.wait(timeout=15)
        assert rc == -15, f"raise(SIGTERM) exit {rc} (expected -15)"
        text = log.read_text(errors="replace")
        assert "fatal signal 15 (SIGTERM)" in text, text
        assert "shutdown reason=signal:15" in text, text
        assert "re-raising signal 15" in text, text
        assert not sock.exists(), "socket not unlinked on signal shutdown"
    finally:
        os.close(r)
        if proc.poll() is None:
            proc.kill()
            proc.wait(timeout=5)


def case_sigpipe(server, tmp, mock) -> None:
    sock = tmp / "run" / "pipe.sock"
    sp = W.ServerProcess(server, sock, env_extra=base_env(tmp, mock))
    try:
        sp.wait_ready()
        c = W.Client(sock)
        c.handshake()
        # Send a request, then reset the connection so the server's response
        # write hits EPIPE/ECONNRESET instead of SIGPIPE killing it.
        c.sock.setsockopt(socket.SOL_SOCKET, socket.SO_LINGER,
                          struct.pack("ii", 1, 0))
        c.send(W.MSG_REQUEST, W.MOCK_ADD,
               W.enc_values([W.enc_u32(1), W.enc_u32(2)]))
        c.sock.close()
        rc = sp.proc.wait(timeout=10)
        text = sp.log_text()
        assert rc == 0, f"SIGPIPE/reset killed the server: rc={rc}\n{text}"
        assert "shutdown reason=client-error" in text or "shutdown reason=eof" in text, text
        assert "SIGPIPE" not in text and "fatal signal 13" not in text, text
        assert not sock.exists(), "socket not unlinked after client reset"
    finally:
        if sp.proc.poll() is None:
            sp.stop()


def case_eof(server, tmp, mock) -> None:
    sock = tmp / "run" / "eof.sock"
    sp = W.ServerProcess(server, sock, env_extra=base_env(tmp, mock))
    try:
        sp.wait_ready()
        c = W.Client(sock)
        c.handshake()
        c.close()
        rc = sp.proc.wait(timeout=10)
        text = sp.log_text()
        assert rc == 0, f"EOF exit {rc}\n{text}"
        assert "shutdown reason=eof" in text, text
        assert "clean shutdown" in text, text
        assert not sock.exists()
    finally:
        if sp.proc.poll() is None:
            sp.stop()


def main() -> int:
    try:
        server = W.ensure_server()
    except Exception as exc:  # noqa: BLE001
        print(f"cannot build server: {exc}")
        return 1
    tmp_env = os.environ.get("BE_TEST_TMP")
    if tmp_env:
        tmp = pathlib.Path(tmp_env)
    else:
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="t02-sig-", dir="/tmp/opencode"))
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / "run").mkdir(exist_ok=True)
    mock = build_mock(tmp)

    case_raise(server, tmp, mock)
    case_sigpipe(server, tmp, mock)
    case_eof(server, tmp, mock)

    print("ok: signal diagnostics, SIGPIPE immunity, shutdown reasons")
    return 0


if __name__ == "__main__":
    sys.exit(main())
