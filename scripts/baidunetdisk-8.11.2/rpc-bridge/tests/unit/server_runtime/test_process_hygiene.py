#!/usr/bin/env python3
"""T02: process hygiene — child reaping, fd CLOEXEC, parent-death robustness.

1. The server forks/execs a long-lived helper after accept (test hook
   BE_SERVER_TEST_SPAWN_CHILD, mimicking the library's netdisk_service).
   - a short helper must be reaped (no <defunct> child left behind);
   - while the helper is still alive, closing the client must still make the
     server exit promptly (helper cannot hold the connection fd open).
2. A separate wrapper process spawns be-server and hands a duplicate of the
   client socket fd to a grandchild.  The wrapper (be-server's parent) is
   SIGKILLed; the server must still exit within a bounded time via
   PR_SET_PDEATHSIG / reparent detection even though the grandchild keeps the
   connection open (so EOF never arrives).
"""

from __future__ import annotations

import json
import os
import pathlib
import signal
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
        [
            "zig", "cc", "-target", "x86_64-linux-gnu.2.28", "-shared",
            "-fPIC", "-O2", str(MOCK_SRC), "-o", str(out),
        ],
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


def children_of(pid: int) -> str:
    res = subprocess.run(
        ["ps", "-o", "pid=,stat=,comm=", "--ppid", str(pid)],
        capture_output=True, text=True,
    )
    return res.stdout


def helper_pid(log: pathlib.Path):
    for line in log.read_text(errors="replace").splitlines():
        if "spawned helper pid=" in line:
            part = line.split("spawned helper pid=", 1)[1].split()[0]
            return int(part)
    return None


def wait_dead(pid: int, timeout: float) -> bool:
    deadline = time.time() + timeout
    while time.time() < deadline:
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return True
        try:
            stat = pathlib.Path(f"/proc/{pid}/stat").read_text()
            state = stat.rsplit(")", 1)[1].split()[0]
            if state == "Z":  # terminated; reaper (init) may not have collected
                return True
        except (OSError, IndexError):
            return True
        time.sleep(0.05)
    return False


def case_no_zombie_and_eof(server, tmp, mock) -> None:
    log = tmp / "run" / "zombie.log"
    env = base_env(tmp, mock, BE_SERVER_TEST_SPAWN_CHILD="1")
    sp = W.ServerProcess(server, tmp / "run" / "zombie.sock", env_extra=env)
    try:
        sp.wait_ready()
        c = W.Client(sp.sock_path)
        c.handshake()
        assert c.ping() == 0
        # auto-init is off by default: this call must not initialise.
        assert c.request(W.MOCK_INIT_COUNT)[1].value == 0
        assert "browser_engine_global_init(" not in sp.log_text()
        time.sleep(2.5)  # short helper has exited
        out = children_of(sp.proc.pid)
        assert "Z" not in out and "defunct" not in out, (
            f"helper became a zombie despite SIGCHLD reaper:\n{out}\n"
            f"{sp.log_text()}"
        )
        t0 = time.time()
        c.close()
        rc = sp.proc.wait(timeout=10)
        elapsed = time.time() - t0
        assert rc == 0, f"server exit {rc}\n{sp.log_text()}"
        assert elapsed < 5.0, f"server took {elapsed:.1f}s to exit after EOF"
        assert not sp.sock_path.exists(), "socket not unlinked"
    finally:
        if sp.proc.poll() is None:
            sp.stop()
        log.write_text(sp.log_text())  # keep evidence


def case_helper_alive_at_eof(server, tmp, mock) -> None:
    env = base_env(tmp, mock, BE_SERVER_TEST_SPAWN_CHILD="30")
    sp = W.ServerProcess(server, tmp / "run" / "alive.sock", env_extra=env)
    helper = None
    try:
        sp.wait_ready()
        c = W.Client(sp.sock_path)
        c.handshake()
        c.ping()
        deadline = time.time() + 5
        while time.time() < deadline and helper is None:
            helper = helper_pid(sp.log_path)
            time.sleep(0.05)
        assert helper, f"test helper was not spawned:\n{sp.log_text()}"
        t0 = time.time()
        c.close()  # helper still holds a running process, but must not hold fd
        rc = sp.proc.wait(timeout=10)
        elapsed = time.time() - t0
        assert rc == 0, f"server exit {rc}\n{sp.log_text()}"
        assert elapsed < 5.0, (
            f"server took {elapsed:.1f}s to exit while helper {helper} was "
            f"alive (connection fd leaked?)\n{sp.log_text()}"
        )
        assert not sp.sock_path.exists(), "socket not unlinked"
    finally:
        if helper:
            try:
                os.kill(helper, signal.SIGKILL)
            except ProcessLookupError:
                pass
        if sp.proc.poll() is None:
            sp.stop()


def case_parent_death(server, tmp, mock) -> None:
    sock = tmp / "run" / "pd.sock"
    pidfile = tmp / "run" / "pd.json"
    srvlog = tmp / "run" / "pd-server.log"
    env = base_env(tmp, mock)
    wrapper_src = tmp / "run" / "wrapper.py"
    wrapper_src.write_text(
        "import json,os,socket,subprocess,sys,time\n"
        f"server={str(server)!r}\n"
        f"sock={str(sock)!r}\n"
        f"env={env!r}\n"
        f"pidfile={str(pidfile)!r}\n"
        f"logpath={str(srvlog)!r}\n"
        "log=open(logpath,'ab',0)\n"
        "p=subprocess.Popen([server,'--socket',sock,'--no-pdeathsig'],env=env,"
        "stdout=log,stderr=subprocess.STDOUT,stdin=subprocess.DEVNULL)\n"
        "deadline=time.time()+30\n"
        "while time.time()<deadline and not os.path.exists(sock):\n"
        "    time.sleep(0.02)\n"
        "c=socket.socket(socket.AF_UNIX)\n"
        "c.connect(sock)\n"
        "kid=subprocess.Popen([sys.executable,'-c',"
        "'import time;time.sleep(60)'],pass_fds=(c.fileno(),))\n"
        "json.dump({'server':p.pid,'kid':kid.pid},open(pidfile,'w'))\n"
        "time.sleep(120)\n"
    )
    wrapper = subprocess.Popen([sys.executable, str(wrapper_src)])
    server_pid = kid_pid = None
    try:
        deadline = time.time() + 40
        while time.time() < deadline and not pidfile.exists():
            if wrapper.poll() is not None:
                raise AssertionError("wrapper exited before reporting pids")
            time.sleep(0.05)
        assert pidfile.exists(), "wrapper did not report pids"
        info = json.loads(pidfile.read_text())
        server_pid, kid_pid = int(info["server"]), int(info["kid"])
        # Wait until the server accepted the wrapper's client connection.
        deadline = time.time() + 10
        while time.time() < deadline:
            if "client connected" in srvlog.read_text(errors="replace"):
                break
            time.sleep(0.05)
        # Kill the server's parent while the grandchild keeps the connection.
        os.kill(wrapper.pid, signal.SIGKILL)
        wrapper.wait(timeout=5)
        # --no-pdeathsig: only the 1 s parent watchdog can stop it.
        assert wait_dead(server_pid, 3.5), (
            f"be-server {server_pid} survived its parent's death >3.5s\n"
            f"{srvlog.read_text(errors='replace')}"
        )
        text = srvlog.read_text(errors="replace")
        assert "parent watchdog" in text or "shutdown reason=parent-gone" in text, (
            f"server did not run the watchdog shutdown path:\n{text}"
        )
    finally:
        if wrapper.poll() is None:
            wrapper.kill()
            wrapper.wait(timeout=5)
        if kid_pid:
            try:
                os.kill(kid_pid, signal.SIGKILL)
            except ProcessLookupError:
                pass
        if server_pid:
            try:
                os.kill(server_pid, signal.SIGKILL)
            except ProcessLookupError:
                pass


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
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="t02-hyg-", dir="/tmp/opencode"))
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / "run").mkdir(exist_ok=True)
    mock = build_mock(tmp)

    case_no_zombie_and_eof(server, tmp, mock)
    case_helper_alive_at_eof(server, tmp, mock)
    case_parent_death(server, tmp, mock)

    print("ok: reaped helpers, CLOEXEC connection, parent-death shutdown")
    return 0


if __name__ == "__main__":
    sys.exit(main())
