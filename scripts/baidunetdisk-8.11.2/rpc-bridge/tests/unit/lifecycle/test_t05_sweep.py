#!/usr/bin/env python3
"""T05 lifecycle: startup sweeps provably stale be-*.sock, keeps live ones."""

import os
import shutil
import socket
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lifecycle_common as lc


def make_stale(directory, name):
    """Bind then close: the inode stays, nothing listens -> provably stale."""
    path = os.path.join(directory, name)
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(path)
    s.close()
    old = time.time() - 3600
    os.utime(path, (old, old))
    return path


def make_live(directory, name):
    """Old mtime but a real listener: must survive the sweep."""
    path = os.path.join(directory, name)
    s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
    s.bind(path)
    s.listen(1)
    old = time.time() - 3600
    os.utime(path, (old, old))
    return path, s


def main() -> int:
    root = lc.newdir("sweep")
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-sweep")
    probe_bin = lc.build_probe(root)
    cleanup = lc.Cleanup()
    live_sock = None
    try:
        stale = make_stale(sock_dir, "be-999-aaaaaaaa.sock")
        live, live_sock = make_live(sock_dir, "be-999-cccccccc.sock")
        regular = os.path.join(sock_dir, "be-999-bbbbbbbb.sock")
        with open(regular, "w") as f:
            f.write("not a socket")
        old = time.time() - 3600
        os.utime(regular, (old, old))

        env = lc.base_env(app, sock_dir, BE_SOCKET_SWEEP_MIN_AGE="0")
        p = cleanup.probe(probe_bin, env)
        p.ok("ensure")

        assert not os.path.exists(stale), "stale socket was not swept"
        assert os.path.exists(live), "live listener was removed"
        # It is a bare listener, not a mock server: connectability is enough.
        probe_conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        try:
            probe_conn.settimeout(2.0)
            probe_conn.connect(live)
        finally:
            probe_conn.close()
        assert os.path.exists(regular), "non-socket file was removed"

        p.ok("shutdown")
    finally:
        if live_sock is not None:
            live_sock.close()
        cleanup.close()
        shutil.rmtree(root, ignore_errors=True)

    print("ok: swept stale socket, kept live listener and regular file")
    return 0


if __name__ == "__main__":
    sys.exit(main())
