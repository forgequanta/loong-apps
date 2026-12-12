#!/usr/bin/env python3
"""T05 lifecycle: integration with the built proxy library (T01 runtime).

The unit tests above use the probe's stand-in be_client.  This one loads the
real artefact produced by `./build.sh --task T05 --out build/T05` and checks
the contract end to end:

    be_client_create(NULL) -> be_client_connect()   (T01 calls T05 ensure)
    -> be_client_ping() x2                          (mock answers)
    -> be_lifecycle_verify_peer(fd)                 (optional T01 hook)
    -> be_client_destroy()                          (T05 shutdown)

If the library has not been built yet (or T01's runtime is not part of it),
the test prints a note and passes: the probe-based tests are authoritative
for T05 and do not need T01.
"""

import ctypes
import os
import sys
import time

sys.dont_write_bytecode = True
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import lifecycle_common as lc


def main():
    root = lc.newdir("lib")
    app = lc.make_app_dir(root)
    sock_dir = lc.make_socket_dir(root, "run-lib")
    so = lc.built_library()
    syms = lc.library_symbols(so)
    needed = {"be_client_create", "be_client_destroy", "be_client_connect",
              "be_client_ping", "be_client_fd", "be_client_socket_path",
              "be_client_lifecycle_ensure", "be_client_lifecycle_shutdown"}
    if syms is None:
        lc.log("note: proxy library not built (%s); skipping" % so)
        return 0
    missing = needed - syms
    if missing:
        lc.log("note: %s lacks %s (T01 runtime not included); skipping"
               % (so, ", ".join(sorted(missing))))
        return 0
    lc.log("loading", so)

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
    lib.be_lifecycle_verify_peer.argtypes = [ctypes.c_int]
    lib.be_lifecycle_verify_peer.restype = ctypes.c_int
    lib.be_lifecycle_spawn_count.restype = ctypes.c_ulong

    env = lc.base_env(app, sock_dir)
    old_env = dict(os.environ)
    os.environ.update(env)
    try:
        fds_before = len(os.listdir("/proc/self/fd"))
        spawns_before = lib.be_lifecycle_spawn_count()
        last_path = None
        for i in range(5):
            client = lib.be_client_create(None)
            assert client, "be_client_create(NULL) returned NULL"
            rc = lib.be_client_connect(client)
            assert rc == 0, "connect failed: %d (%s)" % (
                rc, ctypes.c_char_p(lib.be_client_socket_path(client)).value)
            path = lib.be_client_socket_path(client).decode()
            last_path = path
            assert lc.is_socket(path), "no socket at %s" % path
            assert lc.sock_mode(path) == 0o600
            assert lib.be_client_ping(client, 3000) == 0, "ping failed"
            assert lib.be_client_ping(client, 3000) == 0, "second ping failed"
            fd = lib.be_client_fd(client)
            assert fd >= 0
            assert lib.be_lifecycle_verify_peer(fd) == 0, \
                "be_lifecycle_verify_peer rejected our own server"
            lib.be_client_destroy(client)
            lc.wait_for(lambda: not os.path.exists(path), 5,
                        "socket unlinked by destroy (%s)" % path)
        spawns = lib.be_lifecycle_spawn_count() - spawns_before
        assert spawns == 5, "expected 5 spawns, saw %d" % spawns
        fds_after = len(os.listdir("/proc/self/fd"))
        assert abs(fds_after - fds_before) <= 2, \
            "fd leak through create/connect/destroy: %d -> %d" % (
                fds_before, fds_after)
        assert last_path and not os.path.exists(last_path)
        lc.wait_for(lambda: len(lc.scan_procs(sock_dir)) == 0, 5,
                    "no leftover servers after destroy")
    finally:
        os.environ.clear()
        os.environ.update(old_env)
    lc.log("PASS built-library integration (T01 + T05)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
