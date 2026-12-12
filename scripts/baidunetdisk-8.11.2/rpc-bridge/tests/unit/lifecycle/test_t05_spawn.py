#!/usr/bin/env python3
"""T05 lifecycle: path discovery, spawn/ready, ping, idempotence, shutdown.

Uses tests/mock/mock_t05_server.py so the suite does not depend on T01/T02.
"""

import os
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lifecycle_common as lc


def test_paths(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root)
    c = lc.Cleanup()
    try:
        # (a) APP_DIR derived from dladdr(self): start without BE_APP_DIR.
        env = lc.base_env(app, sock_dir, BE_APP_DIR=None,
                          BE_SERVER_PATH=None)
        p = c.probe(probe_bin, env)
        kv = p.ok("paths")
        probe_dir = os.path.dirname(os.path.abspath(probe_bin))
        assert kv["app"] == probe_dir, \
            "dladdr APP_DIR=%r, expected %r" % (kv["app"], probe_dir)
        assert kv["server"] == os.path.join(probe_dir, "be-server"), kv
        assert kv["lib"] == os.path.join(
            probe_dir, "libbrowserengine-x86_64.so"), kv
        assert kv["x86"] == os.path.join(probe_dir, "x86_64"), kv
        assert kv["from_env"] == "0" and kv["from_dladdr"] == "1", kv
        p.close()

        # (b) BE_APP_DIR wins over dladdr.
        env = lc.base_env(app, sock_dir, BE_SERVER_PATH=None)
        p = c.probe(probe_bin, env)
        kv = p.ok("paths")
        assert kv["app"] == app and kv["from_env"] == "1", kv
        assert kv["server"] == os.path.join(app, "be-server"), kv
        assert kv["lib"] == os.path.join(
            app, "libbrowserengine-x86_64.so"), kv
        assert kv["x86"] == os.path.join(app, "x86_64"), kv
        p.close()

        # (c) missing be-server: clear error, no crash, fast.
        missing = os.path.join(root, "no-such-server")
        env = lc.base_env(app, sock_dir, BE_SERVER_PATH=missing)
        p = c.probe(probe_bin, env)
        started = time.time()
        kv = p.err("ensure", rc=-1016)
        elapsed = time.time() - started
        assert "be-server not found" in kv.get("msg", ""), kv
        assert elapsed < 3.0, "missing-server error took %.1fs" % elapsed
        assert p.ok("paths")["app"] == app, "probe must still be alive"
    finally:
        c.close()


def test_spawn_flow(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root)
    c = lc.Cleanup()
    try:
        # DISPLAY/XDG_* must be inherited; LD_PRELOAD (a loong64 object would
        # poison the x86 child) must not be.
        env = lc.base_env(app, sock_dir, DISPLAY=":77", BE_TRACE="1",
                          LD_PRELOAD="/nonexistent/libloong64-evil.so")
        p = c.probe(probe_bin, env)
        kv = p.ok("ensure")
        pid = int(kv["pid"])
        path = kv["path"]
        lc.log("spawned pid=%d socket=%s" % (pid, path))
        assert kv["spawns"] == "1" and kv["attached"] == "0", kv
        assert pid > 0 and lc.pid_alive(pid), "server not alive"
        assert lc.is_socket(path), "socket inode missing"
        assert lc.sock_mode(path) == 0o600, \
            "socket mode %o != 0600" % lc.sock_mode(path)
        assert os.stat(os.path.dirname(path)).st_mode & 0o077 == 0, \
            "socket dir is not 0700"
        assert path.startswith(os.path.dirname(path) + "/")
        assert os.path.basename(path).startswith("be-"), path

        # argv/env contract visible in the child's cmdline.  The mock is a
        # #! script, so the kernel prepends the interpreter: be-server
        # itself would see exactly [server, socket].
        with open("/proc/%d/cmdline" % pid, "rb") as fh:
            argv = fh.read().split(b"\0")
        assert lc.MOCK.encode() in argv[:2], argv
        assert path.encode() in argv, argv
        assert argv[1] == lc.MOCK.encode(), argv
        with open("/proc/%d/environ" % pid, "rb") as fh:
            envblob = fh.read().split(b"\0")
        envd = {}
        for item in envblob:
            if b"=" in item:
                k, _, v = item.partition(b"=")
                envd[k.decode()] = v.decode()
        assert envd.get("BE_SOCKET_PATH") == path, "BE_SOCKET_PATH missing"
        assert envd.get("BE_APP_DIR") == app, envd.get("BE_APP_DIR")
        assert envd.get("BE_LIB_PATH") == os.path.join(
            app, "libbrowserengine-x86_64.so"), envd.get("BE_LIB_PATH")
        assert envd.get("LD_LIBRARY_PATH", "").startswith(
            os.path.join(app, "x86_64") + ":" + app), envd.get("LD_LIBRARY_PATH")
        assert "|" in envd.get("BE_CLIENT_CMDLINE", ""), \
            envd.get("BE_CLIENT_CMDLINE")
        assert envd.get("BE_CLIENT_CMDLINE", "").startswith(
            os.path.abspath(probe_bin)), envd.get("BE_CLIENT_CMDLINE")
        assert envd.get("DISPLAY") == ":77", "DISPLAY not inherited"
        assert envd.get("BE_TRACE") == "1", "BE_TRACE not inherited"
        assert "LD_PRELOAD" not in envd, "LD_PRELOAD leaked into x86 server"
        if os.environ.get("XDG_RUNTIME_DIR"):
            assert "XDG_RUNTIME_DIR" in envd, "XDG_* not inherited"

        # Round trip through the real socket (PING).
        p.ok("ping " + path)

        # Idempotent ensure: same pid, no second spawn.
        kv2 = p.ok("ensure")
        assert kv2["pid"] == str(pid), kv2
        assert kv2["spawns"] == "1", "second ensure spawned again: %s" % kv2

        # Shutdown: SIGTERM, reap, unlink.
        p.ok("shutdown")
        assert lc.wait_gone(pid, 5), "server survived shutdown"
        assert not os.path.exists(path), "socket not unlinked by shutdown"
        kv = p.ok("status")
        assert kv["pid"] == "0" and kv["exists"] == "0", kv

        # Restart after shutdown.
        kv = p.ok("ensure")
        pid2 = int(kv["pid"])
        assert pid2 != pid and kv["spawns"] == "2", kv
        assert lc.pid_alive(pid2)
        p.ok("ping " + kv["path"])

        # Two clients -> two servers (different generated paths).
        env2 = lc.base_env(app, sock_dir)
        p2 = c.probe(probe_bin, env2)
        kv_b = p2.ok("ensure")
        pid_b = int(kv_b["pid"])
        assert pid_b not in (pid, pid2), "second client reused a server"
        assert lc.pid_alive(pid2) and lc.pid_alive(pid_b)
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 2, 5,
                    "two mock servers")

        # Shutting one down must leave the other alone.
        p.ok("shutdown")
        assert lc.wait_gone(pid2, 5)
        assert lc.pid_alive(pid_b), "shutdown killed the other client's server"
        p.ok("ping " + kv_b["path"])
        p2.ok("shutdown")
        assert lc.wait_gone(pid_b, 5)

        # Server count from /proc (our own socket dir only).
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 0, 5,
                    "all mock servers gone")
    finally:
        c.close()


def test_client_eof(probe_bin, root):
    """Without MOCK_T05_LINGER the mock exits on client EOF, like the real
    single-connection server; T05 must notice and allow a restart."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "eof")
    c = lc.Cleanup()
    try:
        env = lc.base_env(app, sock_dir, MOCK_T05_LINGER=None)
        p = c.probe(probe_bin, env)
        kv = p.ok("ensure")
        pid, path = int(kv["pid"]), kv["path"]
        p.ok("ping " + path)  # closes the connection -> server exits
        assert lc.wait_gone(pid, 5), "server did not exit on client EOF"
        lc.wait_for(lambda: not os.path.exists(path), 5,
                    "socket unlinked after EOF")
        # ensure again sees no live listener and starts a fresh server.
        kv = p.ok("ensure")
        assert int(kv["pid"]) != pid and kv["spawns"] == "2", kv
        assert lc.pid_alive(int(kv["pid"]))
    finally:
        c.close()


def test_ready_fallback(probe_bin, root):
    """A be-server that does not implement BE_READY_FD must still be usable:
    readiness falls back to the socket inode + SO_ACCEPTCON in /proc/net/unix
    (with a time-graced inode check if /proc/net is unavailable)."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-noready")
    c = lc.Cleanup()
    try:
        env = lc.base_env(app, sock_dir)
        env["MOCK_T05_NO_READY"] = "1"
        p = c.probe(probe_bin, env)
        kv = p.ok("ensure", timeout=60)
        pid, path = int(kv["pid"]), kv["path"]
        assert kv["spawns"] == "1" and lc.pid_alive(pid), kv
        assert lc.raw_ping(path), "server without BE_READY_FD is not usable"
        p.ok("shutdown")
        assert lc.wait_gone(pid, 5)
        assert not os.path.exists(path)
    finally:
        c.close()


def test_log_redirection(probe_bin, root):
    """Server stdio is detached; with BE_LOG_FILE it goes to a 0600 log."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-log")
    log = os.path.join(root, "be-server.log")
    c = lc.Cleanup()
    try:
        env = lc.base_env(app, sock_dir, BE_LOG_FILE=log, MOCK_T05_QUIET=None)
        p = c.probe(probe_bin, env)
        kv = p.ok("ensure")
        pid = int(kv["pid"])
        lc.wait_for(lambda: os.path.exists(log) and
                    "ready pid=%d" % pid in open(log).read(), 5,
                    "server log line in %s" % log)
        assert lc.sock_mode(log) == 0o600, \
            "log mode %o" % lc.sock_mode(log)
        assert "socket=%s" % kv["path"] in open(log).read()
        p.ok("shutdown")
        assert lc.wait_gone(pid, 5)
    finally:
        c.close()


def main():
    root = lc.newdir("spawn")
    probe_bin = lc.build_probe(root)
    test_paths(probe_bin, root)
    test_spawn_flow(probe_bin, root)
    test_client_eof(probe_bin, root)
    test_ready_fallback(probe_bin, root)
    test_log_redirection(probe_bin, root)
    lc.log("PASS spawn/path/ping/shutdown")
    return 0


if __name__ == "__main__":
    sys.exit(main())
