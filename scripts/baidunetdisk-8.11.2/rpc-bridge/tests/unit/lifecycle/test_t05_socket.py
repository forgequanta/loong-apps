#!/usr/bin/env python3
"""T05 lifecycle: socket naming/security, 108-byte limit, peer credentials."""

import os
import re
import socket
import stat
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lifecycle_common as lc

_NAME_RE = re.compile(r"^be-\d+-[0-9a-f]{8}\.sock$")
_SUN_PATH_MAX = 108  # sizeof(sockaddr_un.sun_path), NUL included


def test_naming_and_modes(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-name")
    c = lc.Cleanup()
    try:
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("ensure")
        pid, path = int(kv["pid"]), kv["path"]
        base = os.path.basename(path)
        assert os.path.dirname(path) == sock_dir, \
            "socket not in BE_SOCKET_DIR: %s" % path
        assert _NAME_RE.match(base), "unexpected socket name %r" % base
        assert path.endswith(".sock") and len(path) < _SUN_PATH_MAX
        assert lc.sock_mode(path) == 0o600, \
            "mode %03o" % lc.sock_mode(path)
        assert stat.S_IMODE(os.stat(sock_dir).st_mode) == 0o700

        # Explicit paths get the same hardening.
        explicit = os.path.join(sock_dir, "explicit.sock")
        kv = p.ok("ensure " + explicit)
        assert os.path.exists(explicit)
        assert lc.sock_mode(explicit) == 0o600
        assert lc.raw_ping(explicit)
        p.ok("shutdown " + explicit)
        assert lc.wait_gone(int(kv["pid"]), 5)

        # Group/world writable socket is refused on attach (0600 policy).
        shared = os.path.join(sock_dir, "shared-mode.sock")
        mock = c.mock(shared, app)
        os.chmod(shared, 0o666)
        kv = p.err("ensure " + shared, rc=-1017)
        assert "writable" in kv["msg"], kv
        os.chmod(shared, 0o600)
        spawns_before = p.ok("spawns")["spawns"]
        kv = p.ok("ensure " + shared)
        assert kv["attached"] == "1", kv
        assert kv["spawns"] == spawns_before, "attach spawned a server: %s" % kv
        p.ok("shutdown " + shared)
        assert lc.pid_alive(mock.pid)

        # Symlink at the socket path is refused (never followed).
        link = os.path.join(sock_dir, "evil.sock")
        target = os.path.join(root, "not-a-socket")
        with open(target, "w") as fh:
            fh.write("target\n")
        os.symlink(target, link)
        kv = p.err("ensure " + link, rc=-1017)
        assert "symlink" in kv["msg"], kv
        assert os.path.islink(link), "T05 removed a hostile symlink"
        assert open(target).read() == "target\n", "symlink target was touched"
        os.unlink(link)

        # Too-long explicit path must fail with a clear error.
        too_long = os.path.join(sock_dir, "x" * 110 + ".sock")
        kv = p.err("ensure " + too_long)
        assert "limit" in kv["msg"] or "too long" in kv["msg"].lower(), kv
    finally:
        c.close()


def test_path_length_fallback(probe_bin, root):
    app = lc.make_app_dir(root)
    long_name = "L" * 90
    long_dir = os.path.join(root, long_name)
    os.makedirs(long_dir, exist_ok=True)
    xdg = os.environ.get("XDG_RUNTIME_DIR") or lc.make_socket_dir(root, "xdg")
    os.makedirs(xdg, mode=0o700, exist_ok=True)
    os.chmod(xdg, 0o700)
    c = lc.Cleanup()
    try:
        assert len(long_dir) + 1 + len("be-12345-deadbeef.sock") > \
            _SUN_PATH_MAX - 1, "test setup: dir is not long enough"
        env = lc.base_env(app, long_dir)
        p = c.probe(probe_bin, env)
        kv = p.ok("sockpath")
        path = kv["path"]
        assert len(path) < _SUN_PATH_MAX, \
            "generated %d-byte path (limit %d): %s" % (
                len(path), _SUN_PATH_MAX - 1, path)
        assert not path.startswith(long_dir), \
            "long BE_SOCKET_DIR was used anyway: %s" % path
        assert path.startswith(xdg), \
            "expected fallback under XDG_RUNTIME_DIR (%s), got %s" % (xdg, path)
        # And it really works end to end.
        kv = p.ok("ensure")
        pid = int(kv["pid"])
        assert kv["path"] == path or len(kv["path"]) < _SUN_PATH_MAX, kv
        assert lc.pid_alive(pid)
        assert lc.raw_ping(kv["path"])
        p.ok("shutdown")
        assert lc.wait_gone(pid, 5)
    finally:
        c.close()


def test_peer_credentials(probe_bin, root):
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-peer")
    c = lc.Cleanup()
    try:
        path = os.path.join(sock_dir, "peer.sock")
        mock = c.mock(path, app)
        p = c.probe(probe_bin, lc.base_env(app, sock_dir))
        kv = p.ok("peer " + path)
        assert int(kv["pid"]) == mock.pid, kv
        assert int(kv["uid"]) == os.geteuid(), kv

        kv = p.ok("peer-expect %s %d" % (path, mock.pid))
        assert kv["pid"] == str(mock.pid), kv

        kv = p.ok("peer-wrong-pid " + path)
        assert kv["rc"] == "-1017" and "peer pid" in kv["_raw"], kv
        kv = p.ok("peer-wrong-uid " + path)
        assert kv["rc"] == "-1017" and "peer uid" in kv["_raw"], kv

        # Cross-uid rejection *server side* is T02's SO_PEERCRED check; the
        # mock implements it too, but producing a second uid needs root.
        if os.geteuid() != 0:
            lc.log("SKIP cross-uid connect: needs a second uid "
                   "(server-side SO_PEERCRED is T02's contract; "
                   "client-side uid/pid checks are covered above)")
        else:
            lc.log("running as root; cross-uid test still not attempted "
                   "(no second account guaranteed)")
    finally:
        c.close()


def main():
    root = lc.newdir("socket")
    probe_bin = lc.build_probe(root)
    test_naming_and_modes(probe_bin, root)
    test_path_length_fallback(probe_bin, root)
    test_peer_credentials(probe_bin, root)
    lc.log("PASS socket/naming/security")
    return 0


if __name__ == "__main__":
    sys.exit(main())
