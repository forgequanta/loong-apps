#!/usr/bin/env python3
"""T05 lifecycle: crash recovery, stale sockets, attach/detach, churn.

Only PIDs this test created are signalled (server pids returned by T05, plus
mocks it starts itself).  No pkill/killall.
"""

import os
import signal
import socket
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lifecycle_common as lc


def test_crash_and_restart(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-crash")
    c = lc.Cleanup()
    try:
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure")
        pid, path = int(kv["pid"]), kv["path"]
        p.ok("ping " + path)

        # Kill the server outright; the socket inode survives (SIGKILL).
        os.kill(pid, signal.SIGKILL)
        assert lc.wait_gone(pid, 5), "server did not die after SIGKILL"
        assert os.path.exists(path), "expected a stale socket after SIGKILL"

        # A call must fail with a clear, bounded error (no hang).
        started = time.time()
        kv = p.err("ping " + path)
        elapsed = time.time() - started
        assert elapsed < 8.0, "crash error took %.1fs" % elapsed
        assert kv["msg"], "no error detail for crashed server"

        # ensure() reaps the dead child, drops the stale socket and respawns.
        kv = p.ok("ensure")
        pid2 = int(kv["pid"])
        assert pid2 != pid and kv["spawns"] == "2", kv
        assert lc.pid_alive(pid2)
        assert os.path.exists(kv["path"]) and lc.sock_mode(kv["path"]) == 0o600
        p.ok("ping " + kv["path"])

        # shutdown is idempotent.
        p.ok("shutdown")
        assert lc.wait_gone(pid2, 5)
        p.ok("shutdown")
        p.ok("shutdown")
    finally:
        c.close()


def test_stale_recovery(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-stale")
    c = lc.Cleanup()
    try:
        path = os.path.join(sock_dir, "stale-explicit.sock")
        lc.make_stale_socket(path)
        old_ino = os.lstat(path).st_ino
        assert not lc.raw_ping(path), "stale socket unexpectedly answers"

        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure " + path)
        pid = int(kv["pid"])
        assert kv["spawns"] == "1" and kv["attached"] == "0", kv
        assert lc.pid_alive(pid)
        # The inode number is not a reliable marker: after unlink+bind the
        # filesystem may reuse the just-freed inode.  "A freshly spawned server
        # answers on this path" is the property that matters (spawns/attached
        # above already prove it did not attach to the stale listener).
        assert lc.sock_mode(path) == 0o600
        assert lc.raw_ping(path), "new server does not answer on the path"
        p.ok("shutdown " + path)
        assert lc.wait_gone(pid, 5)
        assert not os.path.exists(path)

        # A regular file at the socket path must be refused, not silently
        # deleted (it could be anything).
        bad = os.path.join(sock_dir, "regular-file.sock")
        with open(bad, "w") as fh:
            fh.write("not a socket\n")
        kv = p.err("ensure " + bad, rc=-1017)
        assert "not a socket" in kv["msg"], kv
        assert os.path.exists(bad), "T05 deleted an unrelated file"
        os.unlink(bad)
    finally:
        c.close()


def test_attach_and_detach(probe_bin, root):
    """A server started by somebody else is adopted, never killed."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-attach")
    c = lc.Cleanup()
    try:
        path = os.path.join(sock_dir, "shared.sock")
        mock = c.mock(path, app)
        assert lc.raw_ping(path)

        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure " + path)
        assert kv["attached"] == "1", kv
        assert kv["pid"] == "0", kv
        assert kv["spawns"] == "0", "attaching spawned a second server: %s" % kv
        assert lc.pid_alive(mock.pid), "attach killed the existing server"
        assert os.path.exists(path)

        p.ok("shutdown " + path)
        assert lc.pid_alive(mock.pid), "detach killed somebody else's server"
        assert os.path.exists(path), "detach unlinked somebody else's socket"

        # Re-attach after detach works.
        kv = p.ok("ensure " + path)
        assert kv["attached"] == "1" and kv["spawns"] == "0", kv
        p.ok("shutdown " + path)
    finally:
        c.close()


def test_churn(probe_bin, root):
    """Repeated ensure/shutdown cycles: no fd leak, no zombie, no leftovers."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-churn")
    c = lc.Cleanup()
    try:
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        path = os.path.join(sock_dir, "churn.sock")
        p.ok("ensure " + path)
        before = int(p.ok("fds")["fds"])
        kv = p.ok("cycle 20 " + path)
        assert kv["errors"] == "0", kv
        # 1 eager ensure above + 19 more (the first cycle reuses that server)
        assert kv["spawns"] == "20", kv
        after = int(p.ok("fds")["fds"])
        assert abs(after - before) <= 1, \
            "fd leak across cycles: %d -> %d" % (before, after)
        assert int(p.ok("zombies")["zombies"]) == 0, "zombie child left behind"
        assert not os.path.exists(path), "socket left after the last shutdown"
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 0, 5,
                    "no server processes left")

        # A forked copy of the process (Node child_process-style) must not
        # kill the original process's server through atexit/exit().
        p3 = c.probe(probe_bin, lc.base_env(app, sock_dir))
        path2 = os.path.join(sock_dir, "fork-guard.sock")
        kv = p3.ok("ensure " + path2)
        guard_pid = int(kv["pid"])
        p3.ok("fork-shutdown " + path2)
        assert lc.pid_alive(guard_pid), \
            "forked child killed the parent's be-server"
        p3.ok("ping " + path2)
        p3.ok("shutdown " + path2)
        assert lc.wait_gone(guard_pid, 5)

        # SIGTERM-resistant server: shutdown must escalate to SIGKILL.
        # MOCK_T05_IGNORE_SIGTERM reaches the mock via BE_SERVER_PASS_ENV.
        path3 = os.path.join(sock_dir, "stubborn.sock")
        env = lc.base_env(app, sock_dir)
        env["MOCK_T05_IGNORE_SIGTERM"] = "1"
        p5 = c.probe(probe_bin, env)
        kv = p5.ok("ensure " + path3)
        stubborn = int(kv["pid"])
        started = time.time()
        p5.ok("shutdown " + path3)
        elapsed = time.time() - started
        assert lc.wait_gone(stubborn, 6), \
            "SIGTERM-resistant server was not killed"
        assert elapsed >= 2.0, \
            "expected SIGTERM grace before SIGKILL, took %.1fs" % elapsed

        # 8 concurrent first-callers for one path -> exactly one server.
        p2 = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p2.ok("ensure-threads 8")
        assert kv["ok"] == "8" and kv["errors"] == "0", kv
        assert kv["spawns"] == "1", \
            "single-flight broken: %s spawns" % kv["spawns"]
        pids = [x for x in kv["pids"].split(",") if x]
        assert len(set(pids)) == 1 and pids[0] != "0", kv
        assert lc.pid_alive(int(pids[0]))
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 1, 5,
                    "exactly one server")
        p2.ok("shutdown")
        assert lc.wait_gone(int(pids[0]), 5)
    finally:
        c.close()


def main():
    root = lc.newdir("crash")
    probe_bin = lc.build_probe(root)
    test_crash_and_restart(probe_bin, root)
    test_stale_recovery(probe_bin, root)
    test_attach_and_detach(probe_bin, root)
    test_churn(probe_bin, root)
    lc.log("PASS crash/stale/attach/churn")
    return 0


if __name__ == "__main__":
    sys.exit(main())
