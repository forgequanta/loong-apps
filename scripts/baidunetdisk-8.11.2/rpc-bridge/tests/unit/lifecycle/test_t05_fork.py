#!/usr/bin/env python3
"""T05 lifecycle: Chromium zygote/renderer fork semantics.

Chromium creates its child processes with fork() and (for renderers) often
without exec().  Such a child inherits the proxy's address space, including
T05's entry table and atexit handler.  A forked child must never kill the
parent's be-server, unlink its socket, or spawn a second server.

The probe drives the real proxy/spawn.c + proxy/lifecycle.c.  The last test
uses the built library (T01 + T05) and a real connected client.
"""

import ctypes
import os
import signal
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lifecycle_common as lc


def _fork_case(probe, path):
    """Parent state we require after every fork/exit variant."""
    kv = probe.ok("status " + path)
    assert kv["exists"] == "1" and kv["socket"] == "1", kv
    assert kv["mode"] == "0600", kv
    assert kv["pid"] != "0", kv
    return int(kv["pid"])


def test_fork_child_exit(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-fork-exit")
    c = lc.Cleanup()
    try:
        path = os.path.join(sock_dir, "fork.sock")
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure " + path)
        pid = int(kv["pid"])
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 1, 5,
                    "exactly one server")

        info = p.ok("info")
        assert int(info["pid"]) == p.pid(), info
        assert info["owner"] == info["pid"], info
        assert info["fork_child"] == "0", info

        # 1) child _exit(): no atexit, no state touched.
        kv = p.ok("fork-exit _exit " + path)
        assert kv["marker"] == "4" and kv["status"] == "0", kv
        assert lc.pid_alive(pid), "fork/_exit child killed the server"
        assert os.path.exists(path), "fork/_exit child unlinked the socket"
        assert p.ok("spawns")["spawns"] == "1", "fork/_exit child spawned"
        p.ok("ping " + path)

        # 2) child exit(): atexit(lc_atexit) runs inside the child.  This is
        #    the path that killed the real Electron be-server.
        kv = p.ok("fork-exit exit " + path)
        assert kv["marker"] == "3" and kv["status"] == "0", kv
        assert lc.pid_alive(pid), "fork/exit child killed the server (atexit!)"
        assert os.path.exists(path), "fork/exit child unlinked the socket"
        assert p.ok("spawns")["spawns"] == "1", "fork/exit child spawned"
        assert p.ok("ping " + path)["_raw"].startswith("OK ping")
        assert _fork_case(p, path) == pid
    finally:
        c.close()


def test_fork_child_t05_calls(probe_bin, root):
    """ensure/ensure_path/shutdown in a fork child fail fast, never act."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-fork-calls")
    c = lc.Cleanup()
    try:
        path = os.path.join(sock_dir, "calls.sock")
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure " + path)
        pid = int(kv["pid"])

        kv = p.ok("fork-exit ensure " + path)
        assert kv["rc_ensure"] == "-1012", kv  # BE_ERR_UNSUPPORTED
        assert kv["rc_path"] == "-1012", kv
        assert kv["rc_shutdown"] == "-1012", kv
        assert lc.pid_alive(pid), "child ensure killed the parent's server"
        assert os.path.exists(path)
        assert p.ok("spawns")["spawns"] == "1", "fork child spawned a server"
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 1, 5,
                    "still exactly one server")
        p.ok("ping " + path)

        # shutdown()/shutdown_path() from the child must be a no-op / error.
        kv = p.ok("fork-exit shutdown " + path)
        assert kv["rc_shutdown"] == "-1012", kv
        assert lc.pid_alive(pid), "child shutdown killed the parent's server"
        assert os.path.exists(path), "child shutdown unlinked the socket"
        assert _fork_case(p, path) == pid
        p.ok("ping " + path)
    finally:
        c.close()


def test_fork_loop(probe_bin, root):
    """20 fork+exit cycles: one server, one socket, no churn."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-fork-loop")
    c = lc.Cleanup()
    try:
        path = os.path.join(sock_dir, "loop.sock")
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure " + path)
        pid = int(kv["pid"])
        ino = os.lstat(path).st_ino
        kv = p.ok("fork-loop 20 " + path, timeout=60)
        assert kv["errors"] == "0", kv
        assert int(kv["pid"]) == pid, kv
        assert kv["spawns"] == "1", kv
        assert lc.pid_alive(pid)
        assert os.lstat(path).st_ino == ino, "socket inode churned"
        assert lc.sock_mode(path) == 0o600
        assert int(p.ok("zombies")["zombies"]) == 0, "zombie children"
        assert int(p.ok("fds")["fds"]) <= 8, "fd leak across fork cycles"
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 1, 5,
                    "one server after 20 fork/exit cycles")
        p.ok("ping " + path)
    finally:
        c.close()


def test_real_library_fork_child(root):
    """Real T01 client + T05: a forked child must not corrupt the stream.

    be_client_lifecycle_ensure() fails immediately in the child (-1012).
    A be_client_ping() (T01's be_client_call path) in the child is bounded by
    its timeout, spawns nothing, leaves the server alive, and the parent's
    next call still works.
    """
    so = lc.built_library()
    syms = lc.library_symbols(so)
    needed = {"be_client_create", "be_client_destroy", "be_client_connect",
              "be_client_ping", "be_client_fd", "be_client_socket_path",
              "be_lifecycle_server_pid", "be_lifecycle_spawn_count",
              "be_lifecycle_owner_pid", "be_lifecycle_is_fork_child"}
    if syms is None:
        lc.log("note: proxy library not built (%s); skipping real-lib fork "
               "test" % so)
        return
    missing = needed - syms
    if missing:
        lc.log("note: %s lacks %s; skipping real-lib fork test"
               % (so, ", ".join(sorted(missing))))
        return

    lib = ctypes.CDLL(so)
    lib.be_client_create.restype = ctypes.c_void_p
    lib.be_client_create.argtypes = [ctypes.c_char_p]
    lib.be_client_destroy.argtypes = [ctypes.c_void_p]
    lib.be_client_connect.argtypes = [ctypes.c_void_p]
    lib.be_client_connect.restype = ctypes.c_int
    lib.be_client_ping.argtypes = [ctypes.c_void_p, ctypes.c_uint32]
    lib.be_client_ping.restype = ctypes.c_int
    lib.be_client_fd.argtypes = [ctypes.c_void_p]
    lib.be_client_fd.restype = ctypes.c_int
    lib.be_client_socket_path.argtypes = [ctypes.c_void_p]
    lib.be_client_socket_path.restype = ctypes.c_char_p
    lib.be_client_lifecycle_ensure.argtypes = [ctypes.c_void_p]
    lib.be_client_lifecycle_ensure.restype = ctypes.c_int
    lib.be_lifecycle_server_pid.argtypes = [ctypes.c_char_p]
    lib.be_lifecycle_server_pid.restype = ctypes.c_int
    lib.be_lifecycle_spawn_count.restype = ctypes.c_ulong
    lib.be_lifecycle_owner_pid.restype = ctypes.c_int
    lib.be_lifecycle_is_fork_child.restype = ctypes.c_int

    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-lib-fork")
    env = lc.base_env(app, sock_dir)
    saved = dict(os.environ)
    os.environ.update(env)
    c = lc.Cleanup()
    try:
        client = lib.be_client_create(None)
        assert client, "be_client_create failed"
        assert lib.be_client_connect(client) == 0, "connect failed"
        path = lib.be_client_socket_path(client).decode()
        pid = lib.be_lifecycle_server_pid(path.encode())
        assert pid > 0 and lc.pid_alive(pid), "no server for %s" % path
        assert lib.be_client_ping(client, 3000) == 0
        assert lib.be_lifecycle_owner_pid() == os.getpid()
        spawns_before = lib.be_lifecycle_spawn_count()

        rfd, wfd = os.pipe()
        # Python 3.13 warns about fork() in a multi-threaded process; T01's
        # reader thread is exactly what this test wants to reproduce.
        import warnings
        with warnings.catch_warnings():
            warnings.simplefilter("ignore", DeprecationWarning)
            child = os.fork()
        if child == 0:  # ---- fork child (no exec) ----
            os.close(rfd)
            report = []
            try:
                report.append(lib.be_lifecycle_is_fork_child())
                report.append(lib.be_client_lifecycle_ensure(client))
                started = time.time()
                report.append(lib.be_client_ping(client, 500))
                report.append(int((time.time() - started) * 1000))
            except BaseException:  # noqa: BLE001 - never trap the child
                report.append(-999)
            try:
                os.write(wfd, ",".join(str(x) for x in report).encode())
                os.close(wfd)
            except OSError:
                pass
            os._exit(0)  # skip Python atexit on purpose

        os.close(wfd)
        raw = os.read(rfd, 4096).decode()
        os.close(rfd)
        status = None
        deadline = time.time() + 10
        while time.time() < deadline:
            got, st = os.waitpid(child, os.WNOHANG)
            if got == child:
                status = st
                break
            time.sleep(0.02)
        if status is None:
            os.kill(child, signal.SIGKILL)
            os.waitpid(child, 0)
            raise AssertionError("fork child hung in T05/T01 calls")

        report = [int(x) for x in raw.split(",") if x]
        assert len(report) >= 4, "child report missing: %r" % raw
        assert report[0] == 1, "atfork child handler did not fire: %r" % report
        assert report[1] == -1012, \
            "ensure in fork child returned %r (want -1012)" % report[1]
        assert report[2] != 0, "call in fork child unexpectedly succeeded"
        assert report[3] < 5000, "call in fork child was not bounded: %dms" \
            % report[3]

        # The parent's server/socket/stream must be untouched.
        assert lib.be_lifecycle_spawn_count() == spawns_before, \
            "fork child spawned a server"
        assert lc.pid_alive(pid), "fork child killed the parent's server"
        assert lc.is_socket(path) and lc.sock_mode(path) == 0o600
        assert lib.be_client_ping(client, 3000) == 0, \
            "parent's RPC stream was corrupted by the fork child"
        assert lib.be_client_ping(client, 3000) == 0

        # Client fd must be close-on-exec (T01 uses SOCK_CLOEXEC).
        import fcntl
        fd = lib.be_client_fd(client)
        flags = fcntl.fcntl(fd, fcntl.F_GETFD)
        assert flags & fcntl.FD_CLOEXEC, \
            "client fd %d is not FD_CLOEXEC" % fd

        lib.be_client_destroy(client)
        lc.wait_for(lambda: not os.path.exists(path), 5,
                    "socket removed by destroy")
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 0, 5,
                    "no servers left")
    finally:
        c.close()
        os.environ.clear()
        os.environ.update(saved)


def main():
    root = lc.newdir("fork")
    probe_bin = lc.build_probe(root)
    test_fork_child_exit(probe_bin, root)
    test_fork_child_t05_calls(probe_bin, root)
    test_fork_loop(probe_bin, root)
    test_real_library_fork_child(root)
    lc.log("PASS fork/zygote semantics")
    return 0


if __name__ == "__main__":
    sys.exit(main())
