#!/usr/bin/env python3
"""T05 lifecycle mock server (tests/mock/mock_t05_server.py).

This is *not* the real be-server and not T02's protocol implementation.  It
implements just enough of common/protocol.h to exercise T05:

  - binds the Unix socket given as argv[1] (or --socket), mode 0600;
  - honours BE_READY_FD: writes one byte after listen() (the readiness
    contract T05 asks be-server to implement);
  - exits when its parent dies (getppid() change) and on SIGTERM/SIGINT/
    SIGHUP; leaves the socket inode behind on SIGKILL (stale-socket test);
  - serves PING (0xF0000002) and HANDSHAKE (0xF0000001), so tests can
    prove connect/round-trip without T01/T02;
  - rejects peers whose SO_PEERCRED uid differs from ours (what T02 does);
  - by default exits after the first client EOF, like the real server;
    --linger keeps accepting (useful when a test reconnects).

Usage:
    mock_t05_server.py /run/user/1000/be-123-deadbeef.sock [--linger]
"""

import argparse
import os
import signal
import socket
import struct
import sys
import time

HEADER = struct.Struct("<IHHIQII")  # common/protocol.h be_msg_header (28 B)
MAGIC = 0x42454E31
VERSION = 1

T_REQUEST = 1
T_RESPONSE = 2
T_ERROR = 5

FN_HANDSHAKE = 0xF0000001
FN_PING = 0xF0000002

ERR_UNKNOWN_FN = -1010

_STOP = False


def log(msg):
    try:
        sys.stderr.write("[mock-t05] %s\n" % msg)
        sys.stderr.flush()
    except Exception:
        pass


def _on_signal(signum, _frame):
    global _STOP
    _STOP = True


def read_full(conn, n):
    buf = b""
    while len(buf) < n:
        try:
            chunk = conn.recv(n - len(buf))
        except socket.timeout:
            if _STOP:
                return None
            continue
        except ConnectionResetError:
            # Client closed with unread data (RST); same as EOF for us.
            return None
        except OSError:
            return None
        if not chunk:
            return None
        buf += chunk
    return buf


def send_all(conn, data):
    conn.sendall(data)


class MockServer:
    def __init__(self, path, linger=False, require_uid=None, quiet=False,
                 watch_parent=True):
        self.path = os.path.abspath(path)
        self.linger = linger
        self.watch_parent = watch_parent
        self.require_uid = os.getuid() if require_uid is None else require_uid
        self.quiet = quiet
        self.sock = None
        self.connections = 0
        self.unlinked = False

    # ----------------------------------------------------------------
    def cleanup(self):
        if self.sock is not None:
            try:
                self.sock.close()
            except OSError:
                pass
            self.sock = None
        if not self.unlinked:
            try:
                os.unlink(self.path)
                self.unlinked = True
            except FileNotFoundError:
                self.unlinked = True
            except OSError:
                pass

    def bind(self):
        os.umask(0o077)
        try:
            os.unlink(self.path)
        except FileNotFoundError:
            pass
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.bind(self.path)
        os.chmod(self.path, 0o600)
        self.sock.listen(8)
        self.write_ready()
        if not self.quiet:
            log("ready pid=%d socket=%s" % (os.getpid(), self.path))

    def write_ready(self):
        raw = os.environ.get("BE_READY_FD")
        if not raw:
            return
        if os.environ.get("MOCK_T05_NO_READY", "") not in ("", "0",
                                                           "no", "false"):
            # Simulate a be-server that predates the BE_READY_FD contract:
            # T05 must fall back to /proc/net/unix + socket inode polling.
            try:
                os.close(int(raw))
            except (ValueError, OSError):
                pass
            return
        try:
            fd = int(raw)
        except ValueError:
            return
        try:
            os.write(fd, b"R")
            os.close(fd)
        except OSError:
            pass

    # ----------------------------------------------------------------
    def peer_allowed(self, conn):
        try:
            raw = conn.getsockopt(socket.SOL_SOCKET, socket.SO_PEERCRED,
                                  struct.calcsize("3i"))
            pid, uid, gid = struct.unpack("3i", raw)
        except OSError as exc:
            log("SO_PEERCRED failed: %s" % exc)
            return True
        if self.require_uid is not None and uid != self.require_uid:
            log("reject peer pid=%d uid=%d (want uid=%d)"
                % (pid, uid, self.require_uid))
            return False
        return True

    def handle(self, conn):
        if not self.peer_allowed(conn):
            conn.close()
            return
        conn.settimeout(0.5)
        self.connections += 1
        while True:
            hdr = read_full(conn, HEADER.size)
            if hdr is None:
                break
            magic, version, mtype, flags, req_id, fn_id, plen = \
                HEADER.unpack(hdr)
            if magic != MAGIC or plen > 16 * 1024 * 1024:
                log("bad header magic=%#x len=%d" % (magic, plen))
                break
            payload = read_full(conn, plen) if plen else b""
            if payload is None:
                break
            if mtype != T_REQUEST:
                log("ignoring message type %d" % mtype)
                continue
            self.dispatch(conn, req_id, fn_id, payload)
        try:
            conn.close()
        except OSError:
            pass

    def dispatch(self, conn, req_id, fn_id, payload):
        if fn_id == FN_PING:
            body = struct.pack("<i", 0)
            send_all(conn, HEADER.pack(MAGIC, VERSION, T_RESPONSE, 0,
                                       req_id, fn_id, len(body)) + body)
            return
        if fn_id == FN_HANDSHAKE:
            libver = b"mock-t05-1.0"
            body = struct.pack("<HH", VERSION, 0)
            body += struct.pack("<I", len(libver)) + libver
            body += struct.pack("<I", os.getpid())
            body += struct.pack("<I", VERSION)
            send_all(conn, HEADER.pack(MAGIC, VERSION, T_RESPONSE, 0,
                                       req_id, fn_id, len(body)) + body)
            return
        detail = b"mock_t05_server: unknown fn_id"
        body = struct.pack("<i", ERR_UNKNOWN_FN) + detail
        send_all(conn, HEADER.pack(MAGIC, VERSION, T_ERROR, 0, req_id,
                                   fn_id, len(body)) + body)

    # ----------------------------------------------------------------
    def run(self):
        self.bind()
        parent = os.getppid()
        self.sock.settimeout(0.2)
        try:
            while not _STOP:
                if self.watch_parent and (os.getppid() != parent
                                          or os.getppid() == 1):
                    log("parent %d is gone; exiting" % parent)
                    break
                try:
                    conn, _ = self.sock.accept()
                except socket.timeout:
                    continue
                except InterruptedError:
                    continue
                except OSError as exc:
                    if _STOP:
                        break
                    log("accept: %s" % exc)
                    break
                self.handle(conn)
                if not self.linger:
                    break
        finally:
            self.cleanup()


def main(argv):
    ap = argparse.ArgumentParser(add_help=True)
    ap.add_argument("socket", nargs="?", help="Unix socket path")
    ap.add_argument("--socket", dest="socket_opt")
    ap.add_argument("--linger", action="store_true")
    ap.add_argument("--quiet", action="store_true")
    ap.add_argument("--require-uid", type=int, default=None)
    args = ap.parse_args(argv)

    path = args.socket_opt or args.socket
    if not path:
        ap.error("socket path is required")

    def _envflag(name):
        v = os.environ.get(name, "")
        return v not in ("", "0", "no", "false")

    linger = bool(args.linger or _envflag("MOCK_T05_LINGER"))
    quiet = bool(args.quiet or _envflag("MOCK_T05_QUIET"))
    require_uid = args.require_uid
    if require_uid is None:
        raw = os.environ.get("MOCK_T05_REQUIRE_UID", "")
        if raw:
            try:
                require_uid = int(raw)
            except ValueError:
                require_uid = None

    if os.environ.get("MOCK_T05_IGNORE_SIGTERM", "") not in ("", "0", "no",
                                                             "false"):
        # Simulates a server that hangs on SIGTERM; T05 must escalate.
        signal.signal(signal.SIGTERM, signal.SIG_IGN)
    else:
        signal.signal(signal.SIGTERM, _on_signal)
    signal.signal(signal.SIGINT, _on_signal)
    signal.signal(signal.SIGHUP, _on_signal)
    try:
        signal.signal(signal.SIGPIPE, signal.SIG_IGN)
    except (AttributeError, ValueError):
        pass

    srv = MockServer(path, linger=linger, require_uid=require_uid,
                     quiet=quiet,
                     watch_parent=not _envflag("MOCK_T05_NO_PARENT_WATCH"))
    try:
        srv.run()
    except SystemExit:
        pass
    finally:
        srv.cleanup()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
