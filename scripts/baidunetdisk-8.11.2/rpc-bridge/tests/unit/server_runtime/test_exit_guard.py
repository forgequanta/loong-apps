#!/usr/bin/env python3
"""T02: thread-aware exit interposition.

Real-app evidence: a *library worker thread* (ExitManager path inside
libbrowserengine-x86_64.so) calls exit(0) ~5 s after global_init.  The
default policy keeps the host alive:

  BE_SERVER_EXIT_THREAD_POLICY=thread  (default):
      non-main exit -> log once per caller + backtrace, pthread_exit(NULL)
  BE_SERVER_EXIT_THREAD_POLICY=process:
      legacy behaviour -> log + exit_group(status)
  main-thread exit:
      always process semantics (log + exit_group), reason=library-exit

Tests: direct main-thread hooks, mock library worker threads calling
exit()/_exit(), survival + continued RPC, dedupe, abort still crashing, and
the process-policy opt-out.
"""

from __future__ import annotations

import os
import pathlib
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


def base_env(tmp, mock, **extra):
    env = {
        **W.tmp_home(tmp),
        "BE_LIB_PATH": str(mock),
        "BE_SERVER_TEST_DISPATCH": "1",
        "BE_CLIENT_CMDLINE": "baidunetdisk|--no-sandbox",
        "DISPLAY": os.environ.get("DISPLAY", ":0"),
    }
    env.update({k: str(v) for k, v in extra.items()})
    return env


def direct_hook(server, tmp, mock, which, expect_rc, guard=True):
    sock = tmp / "run" / f"direct-{which}-{guard}.sock"
    env = base_env(tmp, mock, BE_SERVER_TEST_INTERCEPT=which)
    if not guard:
        env["BE_SERVER_EXIT_GUARD"] = "0"
    sp = W.ServerProcess(server, sock, env_extra=env)
    try:
        sp.wait_ready()
        rc = sp.proc.wait(timeout=15)
        text = sp.log_text()
        assert rc == expect_rc, f"{which} hook exit {rc}, expected {expect_rc}\n{text}"
        if guard:
            assert f"exit intercepted: fn={which}" in text, text
            assert "process-exit" in text, text
            assert "be-server(" in text or "0x" in text, (
                f"no backtrace after {which} interception:\n{text}"
            )
            if which != "abort":
                assert "shutdown reason=library-exit" in text, text
        else:
            assert "exit intercepted" not in text, text
        return text
    finally:
        if sp.proc.poll() is None:
            sp.stop()


def park_survival(server, tmp, mock):
    sock = tmp / "run" / "park-policy.sock"
    sp = W.ServerProcess(server, sock,
                         env_extra=base_env(tmp, mock, BE_DEBUG="1"))
    try:
        sp.wait_ready()
        c = W.Client(sock)
        c.handshake()
        # exit(0) from a worker thread: thread is parked, process survives.
        c.request(W.MOCK_EXIT_THREAD, [W.enc_u32(0)])
        time.sleep(1.0)
        assert sp.proc.poll() is None, (
            f"worker exit(0) killed the process:\n{sp.log_text()}"
        )
        st, ret, _i, _m = c.request(W.MOCK_ADD, [W.enc_u32(2), W.enc_u32(3)])
        assert st == 0 and ret.value == 5, (st, ret)
        # Same caller again: deduped log, still counted.
        c.request(W.MOCK_EXIT_THREAD, [W.enc_u32(0)])
        time.sleep(0.5)
        assert sp.proc.poll() is None, "second worker exit killed the process"
        # _exit(0) from a worker thread: same park path.
        c.request(W.MOCK_EXIT_THREAD, [W.enc_u32(1)])
        time.sleep(1.0)
        assert sp.proc.poll() is None, (
            f"worker _exit(0) killed the process:\n{sp.log_text()}"
        )
        st, ret, _i, _m = c.request(W.MOCK_ADD, [W.enc_u32(4), W.enc_u32(5)])
        assert st == 0 and ret.value == 9, (st, ret)
        c.close()
        rc = sp.proc.wait(timeout=10)
        text = sp.log_text()
        assert rc == 0, f"server exit {rc}\n{text}"
        assert "thread-park" in text, text
        assert "fn=exit status=0 thread-park" in text, text
        assert "fn=_exit status=0 thread-park" in text, text
        assert " name=" in text, f"thread name missing from park log:\n{text}"
        assert "fatal signal 7" not in text and "SIGBUS" not in text, text
        # dedupe: the same caller address logs one line only
        assert text.count("fn=exit status=0 thread-park") == 1, (
            f"thread-park dedupe failed:\n{text}"
        )
        assert "intercepted thread exits=3 (parked)" in text, (
            f"park count missing/wrong:\n{text}"
        )
    finally:
        if sp.proc.poll() is None:
            sp.stop()


def thread_policy_experiment(server, tmp, mock):
    """BE_SERVER_EXIT_THREAD_POLICY=thread keeps pthread_exit available.
    (Unsafe for the real library's C++ ExitManager frames; mock threads are C.)"""
    sock = tmp / "run" / "thread-policy.sock"
    env = base_env(tmp, mock, BE_DEBUG="1",
                   BE_SERVER_EXIT_THREAD_POLICY="thread")
    sp = W.ServerProcess(server, sock, env_extra=env)
    try:
        sp.wait_ready()
        c = W.Client(sock)
        c.handshake()
        c.request(W.MOCK_EXIT_THREAD, [W.enc_u32(0)])
        time.sleep(0.5)
        assert sp.proc.poll() is None, f"thread policy killed process:\n{sp.log_text()}"
        st, ret, _i, _m = c.request(W.MOCK_ADD, [W.enc_u32(1), W.enc_u32(1)])
        assert st == 0 and ret.value == 2, (st, ret)
        c.close()
        rc = sp.proc.wait(timeout=10)
        text = sp.log_text()
        assert rc == 0 and "thread-exit" in text, text
        assert "intercepted thread exits=1 (thread-exit)" in text, text
    finally:
        if sp.proc.poll() is None:
            sp.stop()


def thread_abort(server, tmp, mock):
    sock = tmp / "run" / "thread-abort.sock"
    sp = W.ServerProcess(server, sock, env_extra=base_env(tmp, mock))
    try:
        sp.wait_ready()
        c = W.Client(sock)
        c.handshake()
        try:
            c.request(W.MOCK_EXIT_THREAD, [W.enc_u32(2)])
        except EOFError:
            pass  # abort() kills the process before the response
        rc = sp.proc.wait(timeout=15)
        text = sp.log_text()
        assert rc == -6, f"worker abort exit {rc} (expected -6)\n{text}"
        assert "exit intercepted: fn=abort" in text, text
    finally:
        if sp.proc.poll() is None:
            sp.stop()


def process_policy(server, tmp, mock):
    sock = tmp / "run" / "process-policy.sock"
    env = base_env(tmp, mock, BE_SERVER_EXIT_THREAD_POLICY="process")
    sp = W.ServerProcess(server, sock, env_extra=env)
    try:
        sp.wait_ready()
        c = W.Client(sock)
        c.handshake()
        try:
            c.request(W.MOCK_EXIT_THREAD, [W.enc_u32(0)])
        except EOFError:
            pass  # process-policy exit_group races the response
        rc = sp.proc.wait(timeout=15)
        text = sp.log_text()
        assert rc == 0, f"process-policy worker exit {rc} (expected 0)\n{text}"
        assert "process-exit" in text and "reason=library-exit" in text, text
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
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="t02-exit-", dir="/tmp/opencode"))
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / "run").mkdir(exist_ok=True)
    mock = build_mock(tmp)

    # main-thread exits keep process semantics in both policies
    direct_hook(server, tmp, mock, "exit", 0)
    direct_hook(server, tmp, mock, "_exit", 0)
    direct_hook(server, tmp, mock, "_Exit", 0)
    direct_hook(server, tmp, mock, "abort", -6)
    direct_hook(server, tmp, mock, "exit", 0, guard=False)

    # library worker threads: default park policy keeps the host alive
    park_survival(server, tmp, mock)
    thread_policy_experiment(server, tmp, mock)
    thread_abort(server, tmp, mock)
    process_policy(server, tmp, mock)

    print("ok: thread-aware exit policy (thread default / process opt-in)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
