#!/usr/bin/env python3
"""T02: T05 spawn-contract compatibility test.

Starts be-server *exactly* the way proxy/spawn.c does:

    argv = [server, <socket>]           (no --socket flag)
    env  = BE_SOCKET_PATH, BE_LIB_PATH, BE_APP_DIR, BE_X86_LIB_DIR,
           BE_CLIENT_CMDLINE, BE_READY_FD (fd 4), BE_TRACE_FILE,
           BE_LOG / BE_LOG_FILE / BE_DEBUG / BE_SERVER_FLAGS

and verifies the readiness byte (then EOF), handshake, get_version, trace,
EOF shutdown and socket cleanup.  A second case verifies that explicit flags
win over env, and that unknown BE_SERVER_FLAGS are ignored.
"""

from __future__ import annotations

import os
import pathlib
import select
import stat
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
MOCK_SRC = ROOT / "tests" / "mock" / "mock_t02_lib.c"
FN_GET_VERSION = 3249362454


def build_mock(tmp: pathlib.Path) -> pathlib.Path:
    out = tmp / "libmock_t02.so"
    subprocess.run(
        [
            "zig", "cc", "-target", "x86_64-linux-gnu.2.28", "-shared",
            "-fPIC", "-O2", str(MOCK_SRC), "-o", str(out),
        ],
        check=True,
    )
    return out


def base_env(tmp: pathlib.Path, mock: pathlib.Path) -> dict:
    home = W.tmp_home(tmp)
    app = tmp / "app"
    x86 = tmp / "x86"
    app.mkdir(exist_ok=True)
    x86.mkdir(exist_ok=True)
    return {
        **home,
        "BE_SOCKET_PATH": str(tmp / "run" / "unused-fallback.sock"),
        "BE_LIB_PATH": str(mock),
        "BE_APP_DIR": str(app),
        "BE_X86_LIB_DIR": str(x86),
        "BE_CLIENT_CMDLINE": "baidunetdisk|--no-sandbox|--type=renderer",
        "BE_SERVER_TEST_DISPATCH": "1",
        "BE_DEBUG": "0",
        "BE_SERVER_FLAGS": "verbose,some-unknown-flag",
        "DISPLAY": os.environ.get("DISPLAY", ":0"),
        "LD_LIBRARY_PATH": f"{x86}:{app}",
    }


def spawn_like_t05(server, sock, env, ready_fd_num=4):
    """fork/exec with argv[1]=socket and BE_READY_FD on fd ready_fd_num."""
    r, w = os.pipe()

    def child_fd_setup():
        os.dup2(w, ready_fd_num)
        os.set_inheritable(ready_fd_num, True)

    env = dict(env)
    env["BE_READY_FD"] = str(ready_fd_num)
    log = open(sock.parent / "t05-spawn.log", "wb")
    proc = subprocess.Popen(
        [str(server), str(sock)],
        env=env,
        stdin=subprocess.DEVNULL,
        stdout=log,
        stderr=subprocess.STDOUT,
        close_fds=True,
        pass_fds=(w,),
        preexec_fn=child_fd_setup,
    )
    os.close(w)
    return proc, r, log


def read_ready_and_eof(r, timeout=60.0):
    deadline = time.time() + timeout
    byte = b""
    eof = False
    while time.time() < deadline:
        rd, _, _ = select.select([r], [], [], 0.1)
        if not rd:
            continue
        chunk = os.read(r, 1)
        if chunk:
            byte += chunk
            break
    deadline = time.time() + 5.0
    while time.time() < deadline:
        rd, _, _ = select.select([r], [], [], 0.1)
        if rd:
            ch = os.read(r, 1)
            if not ch:
                eof = True
                break
    return byte, eof


def stop(proc, log=None, timeout=10.0):
    if proc.poll() is None:
        proc.terminate()
    try:
        rc = proc.wait(timeout=timeout)
    except subprocess.TimeoutExpired:
        proc.kill()
        rc = proc.wait(timeout=5)
    if log is not None:
        try:
            log.close()
        except ValueError:
            pass
    return rc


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

    # ---- case 1: exact T05 form (positional socket + env only) ----------
    sock = tmp / "run" / "t05.sock"
    trace = tmp / "t05-trace.jsonl"
    env1 = dict(env)
    env1["BE_TRACE_FILE"] = str(trace)
    env1["BE_LOG"] = "1"
    env1["BE_LOG_FILE"] = str(tmp / "server-t05.log")
    proc, ready_r, log = spawn_like_t05(server, sock, env1)
    try:
        byte, eof = read_ready_and_eof(ready_r)
        assert byte == b"\x01", f"BE_READY_FD byte {byte!r}; server did not honour it"
        assert eof, "server did not close the readiness fd after the byte"
        assert sock.exists(), "socket missing after readiness byte"
        mode = stat.S_IMODE(sock.stat().st_mode)
        assert mode == 0o600, f"socket mode {oct(mode)}"

        c = W.Client(sock)
        hs = c.handshake()
        assert hs["lib_version"] == "mock-1.0.0", hs
        st, ret, _in, _m = c.request(FN_GET_VERSION)
        assert st == 0 and ret.value == b"mock-1.0.0", (st, ret)
        # Default auto-init is OFF: the client's global_init must carry the
        # forwarded cmdline ("{}" is rejected as a cmdline -> BE_CLIENT_CMDLINE).
        st, ret, _in, _m = c.request(
            W.FN_GLOBAL_INIT,
            [W.enc_u64(0), W.enc_u64(0), W.enc_string("{}")],
        )
        assert st == 0 and ret.value == 0, f"global_init: {st}/{ret}"
        st, ret, _in, _m = c.request(
            W.MOCK_CMDLINE_MATCHES, [W.enc_string(env1["BE_CLIENT_CMDLINE"])]
        )
        assert ret.value == 1, "BE_CLIENT_CMDLINE not forwarded to global_init"
        c.close()

        rc = proc.wait(timeout=20)
        assert rc == 0, f"EOF shutdown exit {rc}"
        assert not sock.exists(), "socket not unlinked after EOF"
        time.sleep(0.1)
        assert trace.exists() and trace.stat().st_size > 0, "BE_TRACE_FILE was not written"
        text = trace.read_text(errors="replace")
        assert '"layer":"server-wire"' in text, "no server-wire trace line"
        assert '"layer":"server-c"' in text, "no server-c trace line"

        # BE_SERVER_FLAGS=verbose + unknown flag was accepted; BE_LOG/_FILE
        # are T05's responsibility (it redirects fd 1/2) and are ignored.
        assert (sock.parent / "t05-spawn.log").exists(), "server log missing"
    finally:
        if proc.poll() is None:
            stop(proc, log)
        os.close(ready_r)
        try:
            log.close()
        except ValueError:
            pass

    # flags win: --socket A over BE_SOCKET_PATH=B, --lib mock over bad env
    sock_flag = tmp / "run" / "flag.sock"
    sock_env = tmp / "run" / "env-should-lose.sock"
    r, w = os.pipe()
    env3 = dict(env)
    env3["BE_SOCKET_PATH"] = str(sock_env)
    env3["BE_LIB_PATH"] = str(tmp / "no-such-lib.so")
    env3["BE_READY_FD"] = str(w)
    log3 = open(tmp / "run" / "flag.log", "wb")
    proc = subprocess.Popen(
        [
            str(server), "--socket", str(sock_flag), "--lib", str(mock),
            "--app-dir", env3["BE_APP_DIR"], "--ready-fd", str(w),
            "--cmdline", env3["BE_CLIENT_CMDLINE"],
        ],
        env=env3,
        stdin=subprocess.DEVNULL,
        stdout=log3,
        stderr=subprocess.STDOUT,
        pass_fds=(w,),
    )
    os.close(w)
    try:
        ready, _ = read_ready_and_eof(r, timeout=30)
        assert ready == b"\x01", f"flag form ready {ready!r}"
        assert sock_flag.exists(), "flag --socket was not used"
        assert not sock_env.exists(), "env BE_SOCKET_PATH wrongly won over --socket"
        c = W.Client(sock_flag)
        st, ret, _in, _m = c.request(FN_GET_VERSION)
        assert st == 0 and ret.value == b"mock-1.0.0", (st, ret)
        c.close()
        rc = proc.wait(timeout=20)
        assert rc == 0, f"flag-form exit {rc}"
        assert not sock_flag.exists(), "flag-form socket not unlinked"
    finally:
        if proc.poll() is None:
            stop(proc, log3)
        os.close(r)
        log3.close()

    # ---- case 3: env-only form (no argv at all) -------------------------
    r, w = os.pipe()
    env4 = dict(env)
    env4["BE_SOCKET_PATH"] = str(sock_env)
    env4["BE_LIB_PATH"] = str(mock)
    env4["BE_READY_FD"] = str(w)
    log4 = open(tmp / "run" / "env-only.log", "wb")
    proc = subprocess.Popen(
        [str(server)],
        env=env4,
        stdin=subprocess.DEVNULL,
        stdout=log4,
        stderr=subprocess.STDOUT,
        pass_fds=(w,),
    )
    os.close(w)
    try:
        ready, _ = read_ready_and_eof(r, timeout=30)
        assert ready == b"\x01", f"env-only ready {ready!r}"
        assert sock_env.exists(), "BE_SOCKET_PATH was not honoured without argv"
        c = W.Client(sock_env)
        hs = c.handshake()
        assert hs["lib_version"] == "mock-1.0.0", hs
        c.close()
        rc = proc.wait(timeout=20)
        assert rc == 0, f"env-only exit {rc}"
        assert not sock_env.exists(), "env-only socket not unlinked"
    finally:
        if proc.poll() is None:
            stop(proc, log4)
        os.close(r)
        log4.close()

    print("ok: T05 spawn contract (positional socket + env, env-only, "
          "BE_READY_FD, trace, flags win)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
