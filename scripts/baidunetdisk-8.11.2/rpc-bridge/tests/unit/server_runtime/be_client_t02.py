#!/usr/bin/env python3
"""T02 shared helper: frozen-wire client for tests/unit/server_runtime.

Not a test by itself (no test_ prefix).  Implements the 28-byte header and the
value encoding from common/protocol.h / common/values.h so the C server can be
exercised from Python without importing proxy code.
"""

from __future__ import annotations

import os
import pathlib
import socket
import struct
import subprocess
import sys
import time

MAGIC = 0x42454E31
VERSION = 1
VERSION_MAX = 1
HEADER_FMT = "<IHHIQII"
HEADER_SIZE = struct.calcsize(HEADER_FMT)
assert HEADER_SIZE == 28, HEADER_SIZE

MSG_REQUEST = 1
MSG_RESPONSE = 2
MSG_CALLBACK = 3
MSG_CALLBACK_RESULT = 4
MSG_ERROR = 5

FN_HANDSHAKE = 0xF0000001
FN_PING = 0xF0000002
FN_CALLBACK_RELEASE = 0xF0000003

FLAG_NONE = 0
FLAG_NO_REPLY = 1 << 1
FLAG_VERSION_MISMATCH = 1 << 2
FLAG_TRACE = 1 << 3
FLAG_CALLBACK_RESULT_WANTED = 1 << 4

# be_status values used by the tests
BE_ERR_PROTOCOL = -1001
BE_ERR_BAD_MAGIC = -1002
BE_ERR_VERSION = -1003
BE_ERR_MSG_TOO_LARGE = -1004
BE_ERR_DECODE = -1005
BE_ERR_UNKNOWN_FN = -1010
BE_ERR_TOO_MANY_ARGS = -1020
BE_ERR_BAD_VALUE = -1021

VOID = 0
I32 = 1
U32 = 2
I64 = 3
U64 = 4
BOOL = 5
F32 = 6
F64 = 7
STRING = 8
BYTES = 9
PTR = 10
STRING_ARRAY = 11
FREE_STR = 12

F_OWNED = 1
F_INOUT = 2
F_NULL = 4

KIND_NAMES = {
    VOID: "void",
    I32: "i32",
    U32: "u32",
    I64: "i64",
    U64: "u64",
    BOOL: "bool",
    F32: "f32",
    F64: "f64",
    STRING: "string",
    BYTES: "bytes",
    PTR: "ptr",
    STRING_ARRAY: "string_array",
    FREE_STR: "free_str",
}

# mock fn ids: must match server/library.c T02_MOCK_FN_*
MOCK_ADD = 0x7EA00001
MOCK_ECHO = 0x7EA00002
MOCK_FREESTR = 0x7EA00003
MOCK_INOUT = 0x7EA00004
MOCK_TRIGGER_CB = 0x7EA00005
MOCK_INIT_COUNT = 0x7EA00006
MOCK_CMDLINE_MATCHES = 0x7EA00007
MOCK_GET_CMDLINE = 0x7EA00008
MOCK_EXIT_THREAD = 0x7EA00009

# frozen callback proto ids used by global_init and the T04 pseudo tokens
PROTO_INTERNAL_LOG = 3960283321   # browserEngineInternalLogCallback
PROTO_COMMON_EVENT = 338524299    # browserEngineCommonEventCallback
TOKEN_LOG = (1 << 64) - 1        # BE_SERVER_TOKEN_LOG
TOKEN_EVENT = (1 << 64) - 2      # BE_SERVER_TOKEN_EVENT

FN_GLOBAL_INIT = 366880711
FN_GET_VERSION = 3249362454
FN_GET_PARAM_BY_ID = 3467753007
FN_SET_CONFIG = 1082200192
FN_GET_CMDLINE = 1963211664


class DecodedValue:
    __slots__ = ("kind", "flags", "count", "len", "value", "items")

    def __init__(self, kind, flags=0, count=0, length=0, value=None, items=None):
        self.kind = kind
        self.flags = flags
        self.count = count
        self.len = length
        self.value = value
        self.items = items

    @property
    def name(self):
        return KIND_NAMES.get(self.kind, f"kind{self.kind}")

    def __repr__(self):
        return (
            f"DecodedValue(kind={self.name}, flags={self.flags}, "
            f"len={self.len}, value={self.value!r}, items={self.items!r})"
        )


def enc_value(kind, payload=b"", flags=0, count=0, length=None):
    if length is None:
        length = len(payload)
    return struct.pack("<BBHII", kind, flags, 0, count, length) + payload


def enc_void():
    return enc_value(VOID)


def enc_i32(v):
    return enc_value(I32, struct.pack("<i", v))


def enc_u32(v):
    return enc_value(U32, struct.pack("<I", v))


def enc_i64(v):
    return enc_value(I64, struct.pack("<q", v))


def enc_u64(v):
    return enc_value(U64, struct.pack("<Q", v))


def enc_bool(v):
    return enc_value(BOOL, struct.pack("<B", 1 if v else 0))


def enc_f32(v):
    return enc_value(F32, struct.pack("<f", v))


def enc_f64(v):
    return enc_value(F64, struct.pack("<d", v))


def enc_string(v, flags=0):
    if isinstance(v, str):
        v = v.encode("utf-8")
    return enc_value(STRING, v, flags=flags)


def enc_free_str(v):
    if isinstance(v, str):
        v = v.encode("utf-8")
    return enc_value(FREE_STR, v)


def enc_ptr(v):
    return enc_value(PTR, struct.pack("<Q", v))


def enc_bytes(v, flags=0):
    if isinstance(v, str):
        v = v.encode("utf-8")
    return enc_value(BYTES, v, flags=flags)


def enc_string_array(items):
    body = b"".join(
        struct.pack("<I", len(it.encode("utf-8") if isinstance(it, str) else it))
        + (it.encode("utf-8") if isinstance(it, str) else it)
        for it in items
    )
    return enc_value(STRING_ARRAY, body, count=len(items))


def enc_inout_i32(v):
    return enc_value(I32, struct.pack("<i", v), flags=F_INOUT)


def enc_inout_u32(v):
    return enc_value(U32, struct.pack("<I", v), flags=F_INOUT)


def enc_inout_i64(v):
    return enc_value(I64, struct.pack("<q", v), flags=F_INOUT)


def enc_inout_bool(v):
    return enc_value(BOOL, struct.pack("<B", 1 if v else 0), flags=F_INOUT)


def enc_inout_f64(v):
    return enc_value(F64, struct.pack("<d", v), flags=F_INOUT)


def enc_values(values):
    return struct.pack("<I", len(values)) + b"".join(values)


class Reader:
    def __init__(self, buf):
        self.buf = buf
        self.off = 0

    def take(self, n):
        if self.off + n > len(self.buf):
            raise ValueError(f"short value payload: need {n} at {self.off}")
        out = self.buf[self.off : self.off + n]
        self.off += n
        return out

    def u8(self):
        return self.take(1)[0]

    def u16(self):
        return struct.unpack("<H", self.take(2))[0]

    def u32(self):
        return struct.unpack("<I", self.take(4))[0]

    def i32(self):
        return struct.unpack("<i", self.take(4))[0]

    def u64(self):
        return struct.unpack("<Q", self.take(8))[0]

    def i64(self):
        return struct.unpack("<q", self.take(8))[0]

    def value(self):
        kind, flags, _reserved, count, length = struct.unpack("<BBHII", self.take(12))
        if kind == VOID:
            return DecodedValue(kind, flags, count, length)
        if kind == I32:
            return DecodedValue(kind, flags, count, length, self.i32())
        if kind == U32:
            return DecodedValue(kind, flags, count, length, self.u32())
        if kind == I64:
            return DecodedValue(kind, flags, count, length, self.i64())
        if kind == U64:
            return DecodedValue(kind, flags, count, length, self.u64())
        if kind == BOOL:
            return DecodedValue(kind, flags, count, length, self.u8())
        if kind == F32:
            return DecodedValue(kind, flags, count, length, struct.unpack("<f", self.take(4))[0])
        if kind == F64:
            return DecodedValue(kind, flags, count, length, struct.unpack("<d", self.take(8))[0])
        if kind in (STRING, FREE_STR, BYTES):
            return DecodedValue(kind, flags, count, length, self.take(length))
        if kind == PTR:
            return DecodedValue(kind, flags, count, length, self.u64())
        if kind == STRING_ARRAY:
            items = []
            for _ in range(count):
                n = self.u32()
                items.append(self.take(n))
            return DecodedValue(kind, flags, count, length, items=items)
        raise ValueError(f"unknown value kind {kind}")

    def values(self):
        count = self.u32()
        return [self.value() for _ in range(count)]


def parse_callback(msg):
    r = Reader(msg["payload"])
    token = r.u64()
    proto_id = r.u32()
    argc = r.u32()
    args = [r.value() for _ in range(argc)]
    return {
        "token": token,
        "proto_id": proto_id,
        "args": args,
        "flags": msg["flags"],
        "request_id": msg["request_id"],
    }


class WireError(Exception):
    pass


class Client:
    def __init__(self, path, timeout=15.0):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.settimeout(timeout)
        self.sock.connect(str(path))
        self.next_id = 1
        self.last_callbacks = []   # CALLBACK frames seen during the last request()

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass

    def send(self, msg_type, fn_id, payload=b"", flags=0, request_id=None, version=None):
        if request_id is None:
            request_id = self.next_id
            self.next_id += 1
        hdr = struct.pack(
            HEADER_FMT,
            MAGIC,
            VERSION if version is None else version,
            msg_type,
            flags,
            request_id,
            fn_id,
            len(payload),
        )
        self.sock.sendall(hdr + payload)
        return request_id

    def recv(self):
        hdr = self._recv_exact(HEADER_SIZE)
        magic, version, msg_type, flags, rid, fn_id, plen = struct.unpack(
            HEADER_FMT, hdr
        )
        payload = self._recv_exact(plen) if plen else b""
        return {
            "magic": magic,
            "version": version,
            "type": msg_type,
            "flags": flags,
            "request_id": rid,
            "fn_id": fn_id,
            "payload": payload,
        }

    def _recv_exact(self, n):
        buf = b""
        while len(buf) < n:
            chunk = self.sock.recv(n - len(buf))
            if not chunk:
                raise EOFError("server closed the connection")
            buf += chunk
        return buf

    # -- helpers -----------------------------------------------------
    def request(self, fn_id, values=(), flags=0, version=None):
        """REQUEST tolerant of interleaved CALLBACK frames.

        The library may invoke callbacks while a call is in flight (e.g. the
        mock's global_init logs synchronously).  Those frames can arrive before
        the RESPONSE; collect them instead of treating them as protocol errors.
        """
        rid = self.send(MSG_REQUEST, fn_id, enc_values(list(values)), flags=flags, version=version)
        callbacks = []
        while True:
            msg = self.recv()
            if msg["type"] == MSG_CALLBACK:
                cb = parse_callback(msg)
                callbacks.append(cb)
                if msg["flags"] & FLAG_CALLBACK_RESULT_WANTED:
                    payload = (struct.pack("<Q", cb["token"]) +
                               struct.pack("<i", 0) + enc_void())
                    self.send(MSG_CALLBACK_RESULT, cb["token"] & 0xffffffff,
                              payload, request_id=msg["request_id"])
                continue
            break
        if msg["type"] != MSG_RESPONSE:
            raise WireError(f"expected RESPONSE, got type {msg['type']}: {msg!r}")
        if msg["request_id"] != rid:
            raise WireError(f"request_id mismatch: sent {rid}, got {msg['request_id']}")
        r = Reader(msg["payload"])
        status = r.i32()
        ret = r.value()
        inouts = []
        while r.off < len(msg["payload"]):
            inouts.append(r.value())
        self.last_callbacks = callbacks
        return status, ret, inouts, msg

    def request_collect(self, fn_id, values=(), flags=0, version=None):
        """REQUEST that may synchronously emit CALLBACK frames.

        Used by the lazy-init tests: the library invokes registered callbacks
        during global_init, so CALLBACK frames arrive before the RESPONSE.
        Returns (status, ret, inouts, callbacks, response_msg).
        """
        rid = self.send(MSG_REQUEST, fn_id, enc_values(list(values)),
                        flags=flags, version=version)
        callbacks = []
        while True:
            msg = self.recv()
            if msg["type"] == MSG_CALLBACK:
                cb = parse_callback(msg)
                callbacks.append(cb)
                if msg["flags"] & FLAG_CALLBACK_RESULT_WANTED:
                    payload = (struct.pack("<Q", cb["token"]) +
                               struct.pack("<i", 0) + enc_void())
                    self.send(MSG_CALLBACK_RESULT, cb["token"] & 0xffffffff,
                              payload, request_id=msg["request_id"])
                continue
            if msg["type"] != MSG_RESPONSE:
                raise WireError(f"expected RESPONSE, got type {msg['type']}")
            if msg["request_id"] != rid:
                raise WireError(
                    f"request_id mismatch: sent {rid}, got {msg['request_id']}"
                )
            r = Reader(msg["payload"])
            status = r.i32()
            ret = r.value()
            inouts = []
            while r.off < len(msg["payload"]):
                inouts.append(r.value())
            return status, ret, inouts, callbacks, msg

    def request_raw(self, fn_id, payload, flags=0, version=None):
        rid = self.send(MSG_REQUEST, fn_id, payload, flags=flags, version=version)
        msg = self.recv()
        if msg["type"] != MSG_RESPONSE:
            raise WireError(f"expected RESPONSE, got {msg['type']}")
        r = Reader(msg["payload"])
        return r.i32(), r.value(), msg

    def handshake(self, app="8.11.2", electron="22.3.27",
                  cmdline="baidunetdisk|--no-sandbox", client_version=None):
        if client_version is None:
            client_version = VERSION
        payload = struct.pack("<HH", client_version, 0)
        for s in (app, electron, cmdline):
            b = s.encode("utf-8")
            payload += struct.pack("<I", len(b)) + b
        rid = self.send(MSG_REQUEST, FN_HANDSHAKE, payload,
                        version=client_version)
        msg = self.recv()
        if msg["type"] != MSG_RESPONSE:
            raise WireError(f"handshake failed: type {msg['type']}")
        if msg["request_id"] != rid:
            raise WireError("handshake request_id mismatch")
        r = Reader(msg["payload"])
        info = {
            "server_version": r.u16(),
            "server_flags": r.u16(),
            "lib_version": r.take(r.u32()).decode("utf-8", "replace"),
            "pid": r.u32(),
            "server_version_max": r.u32(),
            "msg": msg,
        }
        return info

    def ping(self):
        rid = self.send(MSG_REQUEST, FN_PING, b"")
        msg = self.recv()
        assert msg["type"] == MSG_RESPONSE and msg["request_id"] == rid, msg
        return Reader(msg["payload"]).i32()


# ----------------------------------------------------------------------
# process helpers
# ----------------------------------------------------------------------

def root_dir() -> pathlib.Path:
    env = os.environ.get("BE_ROOT")
    if env:
        return pathlib.Path(env)
    return pathlib.Path(__file__).resolve().parents[3]


def task_out_dir() -> pathlib.Path:
    task = os.environ.get("BE_TASK") or "T02"
    return root_dir() / "build" / task


def _newest_source_mtime() -> float:
    root = root_dir()
    pats = ("server/*.c", "proxy/*.c", "generated/*.c", "common/*.h",
            "server/*.h", "proxy/*.h")
    newest = 0.0
    for pat in pats:
        for p in root.glob(pat):
            try:
                newest = max(newest, p.stat().st_mtime)
            except OSError:
                pass
    return newest


def ensure_server(build=True) -> pathlib.Path:
    out = task_out_dir()
    server = out / "be-server"
    if server.exists():
        try:
            # Rebuild when the sources changed: a cached build/<task>/be-server
            # from an older tree otherwise masks fixes (observed with BE_TASK=T24).
            if server.stat().st_mtime >= _newest_source_mtime():
                return server
        except OSError:
            pass
    if not build:
        raise FileNotFoundError(f"{server} is missing; run ./build.sh --task T02 --out build/T02")
    task = os.environ.get("BE_TASK") or "T02"
    subprocess.run(
        ["./build.sh", "--task", task, "--out", str(out.relative_to(root_dir()))],
        cwd=root_dir(),
        check=True,
        timeout=300,
    )
    if not server.exists():
        raise FileNotFoundError(f"build did not produce {server}")
    return server


def tmp_home(tmp: pathlib.Path) -> dict:
    home = tmp / "home"
    dirs = {
        "HOME": home,
        "XDG_CONFIG_HOME": home / ".config",
        "XDG_CACHE_HOME": home / ".cache",
        "XDG_DATA_HOME": home / ".local/share",
        "XDG_RUNTIME_DIR": tmp / "run",
    }
    for d in dirs.values():
        pathlib.Path(d).mkdir(parents=True, exist_ok=True)
    os.chmod(dirs["XDG_RUNTIME_DIR"], 0o700)
    return {k: str(v) for k, v in dirs.items()}


class ServerProcess:
    def __init__(self, server, sock_path, env_extra=None, args_extra=None, wait=20.0):
        self.sock_path = pathlib.Path(sock_path)
        self.log_path = self.sock_path.parent / "server.log"
        self.log = open(self.log_path, "wb")
        env = os.environ.copy()
        if env_extra:
            env.update({k: str(v) for k, v in env_extra.items()})
        argv = [str(server), "--socket", str(self.sock_path)]
        if args_extra:
            argv += [str(a) for a in args_extra]
        self.proc = subprocess.Popen(
            argv,
            env=env,
            stdout=self.log,
            stderr=subprocess.STDOUT,
            stdin=subprocess.DEVNULL,
        )
        self._wait = wait

    def wait_ready(self):
        deadline = time.time() + self._wait
        while time.time() < deadline:
            if self.sock_path.exists():
                return True
            if self.proc.poll() is not None:
                raise WireError(
                    f"server exited early rc={self.proc.returncode}:\n{self.log_text()}"
                )
            time.sleep(0.05)
        raise WireError(f"server did not create {self.sock_path}:\n{self.log_text()}")

    def log_text(self):
        try:
            if not self.log.closed:
                self.log.flush()
        except (OSError, ValueError):
            pass
        try:
            return self.log_path.read_text(errors="replace")
        except OSError:
            return ""

    def stop(self, timeout=10.0, grace=1.5):
        # Give an in-flight clean shutdown (EOF cleanup joins the watchdog)
        # a chance to finish before injecting SIGTERM.
        if self.proc.poll() is None and grace:
            try:
                self.proc.wait(timeout=grace)
            except subprocess.TimeoutExpired:
                pass
        if self.proc.poll() is None:
            self.proc.terminate()
        try:
            self.proc.wait(timeout=timeout)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait(timeout=5)
        self.log.close()
        return self.proc.returncode

    def kill(self):
        if self.proc.poll() is None:
            self.proc.kill()
            self.proc.wait(timeout=5)
        self.log.close()

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        try:
            self.stop()
        finally:
            pass


def main():  # pragma: no cover - manual debugging helper
    server = ensure_server()
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP") or "/tmp/opencode")
    sock = tmp / "be-manual.sock"
    home = tmp_home(tmp)
    with ServerProcess(server, sock, env_extra={**home, "BE_LIB_PATH": os.environ.get("BE_LIB_PATH", "")}) as sp:
        sp.wait_ready()
        c = Client(sock)
        print(c.handshake())
        print(c.request(0x12345678))
        c.close()


if __name__ == "__main__":
    sys.exit(main())
