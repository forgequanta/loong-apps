#!/usr/bin/env python3
"""T05 lifecycle: single-flight spawn, one server per client, PDEATHSIG.

The suite never uses pkill/killall; only the pids it spawned are signalled.
"""

import os
import shutil
import signal
import subprocess
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lifecycle_common as lc


def test_single_flight(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-flight")
    c = lc.Cleanup()
    try:
        # No path supplied: 8 threads race path generation *and* spawning.
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure-threads 8", timeout=60)
        lc.log("8 threads ->", kv)
        assert kv["ok"] == "8" and kv["errors"] == "0", kv
        assert kv["spawns"] == "1", \
            "single-flight broken: %d servers spawned" % int(kv["spawns"])
        pids = [x for x in kv["pids"].split(",") if x]
        assert len(pids) == 8, kv
        assert len(set(pids)) == 1, "threads saw different servers: %s" % pids
        assert pids[0] != "0" and lc.pid_alive(int(pids[0]))
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 1, 5,
                    "exactly one mock server")
        assert lc.sock_mode(kv["path"]) == 0o600

        # Second wave on a fresh explicit path: exactly one more spawn.
        other = os.path.join(sock_dir, "second.sock")
        kv = p.ok("ensure-threads 8 " + other, timeout=60)
        assert kv["spawns"] == "2", kv
        assert len(set(x for x in kv["pids"].split(",") if x)) == 1, kv
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 2, 5,
                    "two servers after two paths")
        p.ok("shutdown")
        p.ok("shutdown " + other)
    finally:
        c.close()
    lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 0, 5,
                "all servers gone")


def test_one_server_per_client(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-multi")
    c = lc.Cleanup()
    try:
        probes = []
        pids = []
        for i in range(4):
            p = c.probe(probe_bin, lc.base_env(app, sock_dir))
            kv = p.ok("ensure")
            probes.append(p)
            pids.append(int(kv["pid"]))
            assert kv["spawns"] == "1", kv
        assert len(set(pids)) == 4, "clients shared a server: %s" % pids
        assert all(lc.pid_alive(pid) for pid in pids)
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 4, 5,
                    "four servers, one per client")
        for p in probes:
            kv = p.ok("status")
            assert kv["exists"] == "1" and kv["mode"] == "0600", kv
        # Closing probe 0 must not touch the other three.
        probes[0].ok("exit")
        probes[0].close()
        assert lc.wait_gone(pids[0], 5)
        assert all(lc.pid_alive(pid) for pid in pids[1:])
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 3, 5,
                    "three servers after one client exited")
    finally:
        c.close()
    lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 0, 8,
                "no servers after clients exited")


def test_pdeathsig(probe_bin, root):
    """Killing the client (SIGKILL, no atexit) must still kill the server."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-pdeath")
    c = lc.Cleanup()
    try:
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        paths, pids = [], []
        for i in range(2):
            path = os.path.join(sock_dir, "pdeath-%d.sock" % i)
            kv = p.ok("ensure " + path)
            paths.append(path)
            pids.append(int(kv["pid"]))
        assert all(lc.pid_alive(pid) for pid in pids)
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 2, 5,
                    "two servers before the client is killed")

        os.kill(p.pid(), signal.SIGKILL)
        p.proc.wait(timeout=10)
        for pid in pids:
            assert lc.wait_gone(pid, 8), \
                "pid %d survived its client (PDEATHSIG broken)" % pid
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 0, 5,
                    "no orphan servers after the client was killed")
        lc.wait_for(lambda: not any(os.path.exists(x) for x in paths), 5,
                    "sockets removed by the dying servers")
    finally:
        c.close()


def test_pdeathsig_with_ignored_sigterm(probe_bin, root):
    """Electron may ignore SIGTERM; the child must not inherit that or
    PR_SET_PDEATHSIG(SIGTERM) would be a no-op.  The mock's own parent
    watch is disabled so only the kernel can kill it."""
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-pdeath-ign")
    c = lc.Cleanup()
    try:
        def _ignore_sigterm():
            signal.signal(signal.SIGTERM, signal.SIG_IGN)

        env = lc.base_env(app, sock_dir)
        env["MOCK_T05_NO_PARENT_WATCH"] = "1"
        p = c.probe(probe_bin, env, preexec=_ignore_sigterm)
        path = os.path.join(sock_dir, "ign.sock")
        kv = p.ok("ensure " + path)
        pid = c.track(int(kv["pid"]))
        assert lc.pid_alive(pid)
        os.kill(p.pid(), signal.SIGKILL)
        p.proc.wait(timeout=10)
        assert lc.wait_gone(pid, 8), \
            "server survived a killed client with SIGTERM ignored"
    finally:
        c.close()


def test_strong_symbols():
    """--task T05 must provide strong lifecycle symbols (not T01's weak)."""
    build = os.environ.get("BE_BUILD_DIR") or os.path.join(
        lc.ROOT, "build", os.environ.get("BE_TASK") or "T05")
    so = os.path.join(build, "libbrowserengine-proxy.so")
    if not os.path.exists(so):
        lc.log("note: %s not built yet; skipping nm check "
               "(run ./build.sh --task T05 --out %s)" % (so, build))
        return
    nm = shutil.which("nm")
    if nm is None:
        lc.log("note: nm not found; skipping strong-symbol check")
        return
    proc = subprocess.run([nm, "-D", "--defined-only", so],
                          capture_output=True, text=True)
    if proc.returncode != 0:
        raise AssertionError("nm failed: %s%s" % (proc.stdout, proc.stderr))
    wanted = {"be_client_lifecycle_ensure", "be_client_lifecycle_shutdown"}
    seen = {}
    for line in proc.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 3 and parts[-1] in wanted:
            seen[parts[-1]] = parts[-2]
    missing = wanted - set(seen)
    assert not missing, "missing lifecycle symbols in %s: %s" % (so, missing)
    for name, kind in seen.items():
        assert kind == "T", \
            "%s is %s in %s; T05 must override T01's weak fallback" % (
                name, kind, so)
    lc.log("strong symbols ok:", seen)


def main():
    root = lc.newdir("concurrency")
    probe_bin = lc.build_probe(root)
    test_strong_symbols()
    test_single_flight(probe_bin, root)
    test_one_server_per_client(probe_bin, root)
    test_pdeathsig(probe_bin, root)
    test_pdeathsig_with_ignored_sigterm(probe_bin, root)
    lc.log("PASS single-flight/multi-client/pdeathsig")
    return 0


if __name__ == "__main__":
    sys.exit(main())
