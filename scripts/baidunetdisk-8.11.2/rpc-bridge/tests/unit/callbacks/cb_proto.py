#!/usr/bin/env python3
"""Shared helpers for the T04 callbacks suite.

Nothing here starts a long-lived daemon: every server is a subprocess owned by
the test and every socket lives under BE_TEST_TMP.  The module speaks the exact
frozen wire protocol from common/protocol.h.
"""

from __future__ import annotations

import os
import pathlib
import shutil
import socket
import struct
import subprocess
import threading
import time

MAGIC = 0x42454E31
VERSION = 1
HEADER_FMT = "<IHHIQII"
HEADER_SIZE = 28
MAX_MESSAGE = 16 * 1024 * 1024

MSG_REQUEST = 1
MSG_RESPONSE = 2
MSG_CALLBACK = 3
MSG_CALLBACK_RESULT = 4
MSG_ERROR = 5

FLAG_NO_REPLY = 1 << 1
FLAG_CALLBACK_RESULT_WANTED = 1 << 4

FN_HANDSHAKE = 0xF0000001
FN_PING = 0xF0000002
FN_CALLBACK_RELEASE = 0xF0000003

PROTO_MSG = 0x310A1EE4  # browserEnginePlayerMessageCallback (i32 x4 + string)
PROTO_BUF = 0x6075E4E2  # browserEnginePlayerBufCallback (returns string)
PROTO_UPDATE = 0x72E87E0E  # browserEnginePlayerUpdateCallback (i32,u32,i32,i32)

# Harness-invented function ids (not real api.json ids).
FN_ECHO = 0x00007001
FN_CB = 0x0000700C

KIND = {
    "void": 0,
    "i32": 1,
    "u32": 2,
    "i64": 3,
    "u64": 4,
    "bool": 5,
    "f32": 6,
    "f64": 7,
    "string": 8,
    "bytes": 9,
    "ptr": 10,
    "string_array": 11,
    "free_str": 12,
}
KIND_NAME = {v: k for k, v in KIND.items()}


def require_zig() -> str:
    z = shutil.which("zig")
    if not z:
        raise SystemExit("zig not found")
    return z


def encode_value(spec) -> bytes:
    kind = KIND[spec.get("kind", "void")]
    flags = int(spec.get("flags", 0))
    count = 0
    wire_len = 0
    payload = b""
    if kind == 0:
        pass
    elif kind == 1:
        payload = struct.pack("<i", int(spec.get("v", 0)))
    elif kind == 2:
        payload = struct.pack("<I", int(spec.get("v", 0)) & 0xFFFFFFFF)
    elif kind == 3:
        payload = struct.pack("<q", int(spec.get("v", 0)))
    elif kind == 4:
        payload = struct.pack("<Q", int(spec.get("v", 0)) & 0xFFFFFFFFFFFFFFFF)
    elif kind == 5:
        payload = struct.pack("<B", 1 if spec.get("v") else 0)
    elif kind == 6:
        payload = struct.pack("<f", float(spec.get("v", 0.0)))
    elif kind == 7:
        payload = struct.pack("<d", float(spec.get("v", 0.0)))
    elif kind in (8, 9, 12):
        raw = spec.get("v", b"")
        if isinstance(raw, str):
            raw = raw.encode()
        payload = bytes(raw)
        wire_len = len(payload)
    elif kind == 10:
        payload = struct.pack("<Q", int(spec.get("v", 0)) & 0xFFFFFFFFFFFFFFFF)
    elif kind == 11:
        items = spec.get("items", [])
        count = len(items)
        for item in items:
            b = item.encode() if isinstance(item, str) else bytes(item)
            payload += struct.pack("<I", len(b)) + b
    return struct.pack("<BBHII", kind, flags, 0, count, wire_len) + payload


def decode_value(buf: bytes, off: int):
    kind, flags, _res, count, length = struct.unpack_from("<BBHII", buf, off)
    off += 12
    spec = {"kind": KIND_NAME[kind], "flags": flags}
    if kind == 0:
        pass
    elif kind == 1:
        spec["v"] = struct.unpack_from("<i", buf, off)[0]
        off += 4
    elif kind == 2:
        spec["v"] = struct.unpack_from("<I", buf, off)[0]
        off += 4
    elif kind == 3:
        spec["v"] = struct.unpack_from("<q", buf, off)[0]
        off += 8
    elif kind == 4:
        spec["v"] = struct.unpack_from("<Q", buf, off)[0]
        off += 8
    elif kind == 5:
        spec["v"] = bool(buf[off])
        off += 1
    elif kind == 6:
        spec["v"] = struct.unpack_from("<f", buf, off)[0]
        off += 4
    elif kind == 7:
        spec["v"] = struct.unpack_from("<d", buf, off)[0]
        off += 8
    elif kind in (8, 9, 12):
        spec["v"] = buf[off : off + length]
        off += length
    elif kind == 10:
        spec["v"] = struct.unpack_from("<Q", buf, off)[0]
        off += 8
    elif kind == 11:
        items = []
        for _ in range(count):
            n = struct.unpack_from("<I", buf, off)[0]
            off += 4
            items.append(buf[off : off + n])
            off += n
        spec["items"] = items
    else:
        raise ValueError(f"bad kind {kind}")
    return spec, off


def decode_values(buf: bytes, off: int, count: int):
    out = []
    for _ in range(count):
        v, off = decode_value(buf, off)
        out.append(v)
    return out, off


def encode_frame(mtype: int, request_id: int, fn_id: int, payload: bytes = b"",
                 flags: int = 0) -> bytes:
    return struct.pack(HEADER_FMT, MAGIC, VERSION, mtype, flags, request_id,
                       fn_id & 0xFFFFFFFF, len(payload)) + payload


def request_payload(args) -> bytes:
    return struct.pack("<I", len(args)) + b"".join(encode_value(a) for a in args)


class FrameConn:
    def __init__(self, sock: socket.socket):
        self.sock = sock
        self.buf = bytearray()

    def _fill(self, n: int) -> bool:
        while len(self.buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                return False
            self.buf += chunk
        return True

    def send(self, mtype, request_id, fn_id, payload=b"", flags=0):
        self.sock.sendall(encode_frame(mtype, request_id, fn_id, payload, flags))

    def recv(self, timeout=30.0):
        self.sock.settimeout(timeout)
        if not self._fill(HEADER_SIZE):
            return None
        magic, ver, mtype, flags, rid, fn_id, plen = struct.unpack_from(
            HEADER_FMT, self.buf, 0)
        if magic != MAGIC or ver != VERSION:
            raise AssertionError(f"bad header magic={magic:#x} ver={ver}")
        if plen > MAX_MESSAGE:
            raise AssertionError("oversized frame")
        if not self._fill(HEADER_SIZE + plen):
            return None
        payload = bytes(self.buf[HEADER_SIZE : HEADER_SIZE + plen])
        del self.buf[: HEADER_SIZE + plen]
        return {
            "type": mtype,
            "flags": flags,
            "request_id": rid,
            "fn_id": fn_id,
            "payload": payload,
        }


def parse_callback(msg):
    token, proto, argc = struct.unpack_from("<QII", msg["payload"], 0)
    values, _ = decode_values(msg["payload"], 16, argc)
    return token, proto, values


def parse_response(msg):
    status = struct.unpack_from("<i", msg["payload"], 0)[0]
    value, _ = decode_value(msg["payload"], 4)
    return status, value


def parse_callback_result(msg):
    token, status = struct.unpack_from("<Qi", msg["payload"], 0)
    value, _ = decode_value(msg["payload"], 12)
    return token, status, value


# ------------------------------------------------------------------ #
# build helpers                                                       #
# ------------------------------------------------------------------ #


def compile_server(root: pathlib.Path, out_dir: pathlib.Path) -> pathlib.Path:
    zig = require_zig()
    out_dir.mkdir(parents=True, exist_ok=True)
    exe = out_dir / "be-server"
    srcs = [
        "server/main.c",
        "server/rpc_server.c",
        "server/library.c",
        "server/values.c",
        "server/callbacks.c",
        "server/ffi_closure.c",
        "generated/server_dispatch.c",
    ]
    cmd = [
        zig, "cc", "-target", "x86_64-linux-gnu.2.28", "-std=c11", "-O2", "-g",
        "-DBE_SERVER", f"-I{root}", "-no-pie", "-Wl,-rpath,$ORIGIN",
        "-pthread", "-ldl", "-o", str(exe),
    ] + [str(root / s) for s in srcs]
    subprocess.run(cmd, check=True)
    return exe


def compile_closure_harness(root: pathlib.Path, out_dir: pathlib.Path) -> pathlib.Path:
    zig = require_zig()
    out_dir.mkdir(parents=True, exist_ok=True)
    exe = out_dir / "cb_closure_harness"
    subprocess.run([
        zig, "cc", "-target", "x86_64-linux-gnu.2.28", "-std=c11", "-O2", "-g",
        "-DBE_SERVER", f"-I{root}", "-pthread", "-ldl", "-o", str(exe),
        str(root / "server/ffi_closure.c"),
        str(root / "tests/unit/callbacks/cb_closure_harness.c"),
    ], check=True)
    return exe


def compile_mock_lib(root: pathlib.Path, out_dir: pathlib.Path) -> pathlib.Path:
    zig = require_zig()
    out_dir.mkdir(parents=True, exist_ok=True)
    so = out_dir / "mock_cb_lib.so"
    subprocess.run([
        zig, "cc", "-target", "x86_64-linux-gnu.2.28", "-std=c11", "-O2", "-g",
        "-shared", "-fPIC", "-o", str(so),
        str(root / "tests/mock/mock_cb_lib.c"),
    ], check=True)
    return so


def compile_proxy_harness(root: pathlib.Path, out_dir: pathlib.Path) -> pathlib.Path:
    zig = require_zig()
    out_dir.mkdir(parents=True, exist_ok=True)
    exe = out_dir / "cb_harness"
    srcs = [
        "proxy/runtime.c",
        "proxy/rpc_client.c",
        "proxy/reader.c",
        "proxy/values.c",
        "proxy/callbacks.c",
        "generated/proxy_exports.c",
        "tests/unit/callbacks/cb_harness.c",
    ]
    subprocess.run([
        zig, "cc", "-target", "loongarch64-linux-gnu", "-std=c11", "-O2", "-g",
        "-DBE_PROXY", f"-I{root}", "-pthread", "-ldl", "-o", str(exe),
    ] + [str(root / s) for s in srcs], check=True)
    return exe


def compile_proxy_so(root: pathlib.Path, out_dir: pathlib.Path) -> pathlib.Path:
    zig = require_zig()
    out_dir.mkdir(parents=True, exist_ok=True)
    so = out_dir / "libbrowserengine-proxy.so"
    srcs = [
        "proxy/runtime.c",
        "proxy/rpc_client.c",
        "proxy/reader.c",
        "proxy/values.c",
        "proxy/callbacks.c",
        "generated/proxy_exports.c",
    ]
    subprocess.run([
        zig, "cc", "-target", "loongarch64-linux-gnu", "-std=c11", "-O2", "-g",
        "-DBE_PROXY", "-fPIC", "-shared", f"-I{root}", "-pthread", "-ldl",
        "-o", str(so),
    ] + [str(root / s) for s in srcs], check=True)
    return so


def start_server(exe: pathlib.Path, socket_path: pathlib.Path,
                 lib_path: pathlib.Path, env_extra=None):
    env = dict(os.environ)
    env.pop("BE_TRACE", None)
    env.pop("BE_TRACE_FILE", None)
    if env_extra:
        env.update(env_extra)
    try:
        socket_path.unlink()
    except FileNotFoundError:
        pass
    proc = subprocess.Popen(
        [str(exe), "--socket", str(socket_path), "--lib", str(lib_path),
         "--no-auto-init", "--no-pdeathsig"],
        env=env, stdout=subprocess.PIPE, stderr=subprocess.PIPE)
    deadline = time.time() + 10.0
    # The socket inode appears on bind(); do not connect here: be-server
    # serves exactly one client and would treat our probe EOF as the client
    # ending.  FakeProxy retries connect() until listen() has happened.
    while time.time() < deadline:
        if proc.poll() is not None:
            out, err = proc.communicate()
            raise AssertionError(
                f"be-server exited {proc.returncode}\n{err.decode(errors='replace')}")
        if socket_path.exists():
            time.sleep(0.02)
            return proc
        time.sleep(0.02)
    proc.kill()
    raise AssertionError("be-server did not create the socket")


def stop_process(proc):
    if proc is None:
        return
    if proc.poll() is None:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()
            proc.wait(timeout=5)


# ------------------------------------------------------------------ #
# fake proxy (client) used by the be-server tests                    #
# ------------------------------------------------------------------ #


class FakeProxy:
    def __init__(self, path):
        self.path = str(path)
        self.sock = None
        self.fc = None

    def __enter__(self):
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        deadline = time.time() + 10
        while True:
            try:
                self.sock.connect(self.path)
                break
            except OSError:
                if time.time() > deadline:
                    raise
                time.sleep(0.02)
        self.fc = FrameConn(self.sock)
        return self

    def __exit__(self, *exc):
        try:
            self.sock.close()
        except OSError:
            pass

    def request(self, request_id, fn_id, args, flags=0):
        self.fc.send(MSG_REQUEST, request_id, fn_id, request_payload(args), flags)

    def recv(self, timeout=30.0):
        return self.fc.recv(timeout)

    def callback_result(self, request_id, token, value):
        payload = struct.pack("<Qi", token, 0) + encode_value(value)
        self.fc.send(MSG_CALLBACK_RESULT, request_id, token & 0xFFFFFFFF, payload)


# ------------------------------------------------------------------ #
# fake server used by the proxy harness tests                        #
# ------------------------------------------------------------------ #


class FakeServer:
    """Single-connection fake be-server with a script per harness mode."""

    def __init__(self, path, mode):
        self.path = str(path)
        self.mode = mode
        try:
            os.unlink(self.path)
        except FileNotFoundError:
            pass
        self.sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        self.sock.bind(self.path)
        self.sock.listen(4)
        self.sock.settimeout(30)
        self.thread = threading.Thread(target=self._run, daemon=True)
        self.errors = []
        self.callbacks = 0
        self.requests = []
        self.buf_results = []
        self.ready = threading.Event()

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exc):
        try:
            self.sock.close()
        except OSError:
            pass
        self.thread.join(timeout=5)

    def _run(self):
        try:
            conn, _ = self.sock.accept()
        except OSError:
            return
        conn.settimeout(60)
        fc = FrameConn(conn)
        self.ready.set()
        try:
            while True:
                msg = fc.recv(60)
                if msg is None:
                    return
                if msg["type"] == MSG_REQUEST:
                    self.requests.append(msg)
                    if not self._request(fc, msg):
                        return
                elif msg["type"] == MSG_ERROR:
                    self.errors.append(msg)
                elif msg["type"] == MSG_CALLBACK_RESULT:
                    self.buf_results.append(parse_callback_result(msg))
        except (OSError, AssertionError) as exc:
            self.errors.append(str(exc))
        finally:
            try:
                conn.close()
            except OSError:
                pass

    def _callback(self, fc, rid, token, proto, args, want_result=False):
        flags = FLAG_CALLBACK_RESULT_WANTED if want_result else 0
        payload = struct.pack("<QII", token, proto, len(args)) + b"".join(
            encode_value(a) for a in args)
        self.callbacks += 1
        fc.send(MSG_CALLBACK, rid, token & 0xFFFFFFFF, payload, flags)

    def _respond_u32(self, fc, msg, value):
        payload = struct.pack("<i", 0) + encode_value({"kind": "u32", "v": value})
        fc.send(MSG_RESPONSE, msg["request_id"], msg["fn_id"], payload)

    def _request(self, fc, msg):
        if msg["fn_id"] == FN_ECHO:
            argc = struct.unpack_from("<I", msg["payload"], 0)[0]
            vals, _ = decode_values(msg["payload"], 4, argc)
            self._respond_u32(fc, msg, int(vals[0].get("v", 0)) if vals else 0)
            return True
        if msg["fn_id"] != FN_CB:
            payload = struct.pack("<i", -1010)
            fc.send(MSG_RESPONSE, msg["request_id"], msg["fn_id"], payload)
            return True

        argc = struct.unpack_from("<I", msg["payload"], 0)[0]
        vals, _ = decode_values(msg["payload"], 4, argc)
        token = int(vals[0]["v"])
        if self.mode == "dispatch":
            self._callback(fc, msg["request_id"], token, PROTO_MSG,
                           [{"kind": "i32", "v": 11},
                            {"kind": "i32", "v": 22},
                            {"kind": "i32", "v": 33},
                            {"kind": "i32", "v": 44},
                            {"kind": "string", "v": "hello-proxy"}])
            self._respond_u32(fc, msg, 0x5A5A)
            return True
        if self.mode == "string":
            self._callback(fc, msg["request_id"], token, PROTO_BUF,
                           [{"kind": "i32", "v": 7},
                            {"kind": "u32", "v": 9},
                            {"kind": "i32", "v": -2}], want_result=True)
            result = fc.recv(30)
            if result is None or result["type"] != MSG_CALLBACK_RESULT:
                self.errors.append("no CALLBACK_RESULT")
                return False
            self.buf_results.append(parse_callback_result(result))
            self._respond_u32(fc, msg, 0x600D)
            return True
        if self.mode == "10k":
            for i in range(10000):
                self._callback(fc, msg["request_id"], token, PROTO_MSG,
                               [{"kind": "i32", "v": i & 0x7FFF},
                                {"kind": "i32", "v": 1},
                                {"kind": "i32", "v": 2},
                                {"kind": "i32", "v": 3},
                                {"kind": "string", "v": "spam"}])
            self._respond_u32(fc, msg, 10000)
            return True
        if self.mode == "reentrant":
            # The C callback makes a nested request before returning.  Read it
            # and answer while the outer request is still in flight.
            self._callback(fc, msg["request_id"], token, PROTO_MSG,
                           [{"kind": "i32", "v": 1},
                            {"kind": "i32", "v": 2},
                            {"kind": "i32", "v": 3},
                            {"kind": "i32", "v": 4},
                            {"kind": "string", "v": "outer"}])
            nested = fc.recv(30)
            if nested is None or nested["type"] != MSG_REQUEST:
                self.errors.append("no nested REQUEST")
                return False
            self.requests.append(nested)
            nac = struct.unpack_from("<I", nested["payload"], 0)[0]
            nvals, _ = decode_values(nested["payload"], 4, nac)
            self._respond_u32(fc, nested,
                              int(nvals[0].get("v", 0)) if nvals else 0)
            self._respond_u32(fc, msg, 0x1234)
            return True
        if self.mode == "reentrant_error":
            # The harness policy is ERROR/QUEUE: no nested request is expected;
            # the outer response is written immediately after the callback.
            self._callback(fc, msg["request_id"], token, PROTO_MSG,
                           [{"kind": "i32", "v": 1},
                            {"kind": "i32", "v": 2},
                            {"kind": "i32", "v": 3},
                            {"kind": "i32", "v": 4},
                            {"kind": "string", "v": "outer"}])
            self._respond_u32(fc, msg, 0x1234)
            return True
        if self.mode == "worker":
            self._callback(fc, msg["request_id"], token, PROTO_UPDATE,
                           [{"kind": "i32", "v": 55},
                            {"kind": "u32", "v": 9},
                            {"kind": "i32", "v": 8},
                            {"kind": "i32", "v": 7}])
            self._respond_u32(fc, msg, 0x77)
            return True
        if self.mode == "unknown":
            self._callback(fc, msg["request_id"], 0xDEADBEEFCAFEF00D,
                           PROTO_MSG,
                           [{"kind": "i32", "v": 1},
                            {"kind": "i32", "v": 2},
                            {"kind": "i32", "v": 3},
                            {"kind": "i32", "v": 4},
                            {"kind": "string", "v": "ignored"}])
            self._respond_u32(fc, msg, 0xABCD)
            return True
        if self.mode == "decode":
            # proto PROTO_MSG expects five values, send one.
            self._callback(fc, msg["request_id"], token, PROTO_MSG,
                           [{"kind": "i32", "v": 1}])
            err = fc.recv(30)
            if err is None or err["type"] != MSG_ERROR:
                self.errors.append("no ERROR after decode failure")
                return False
            self.errors.append(err)
            self._respond_u32(fc, msg, 0xFEED)
            return True
        if self.mode == "main":
            self._callback(fc, msg["request_id"], token, PROTO_MSG,
                           [{"kind": "i32", "v": 5},
                            {"kind": "i32", "v": 6},
                            {"kind": "i32", "v": 7},
                            {"kind": "i32", "v": 8},
                            {"kind": "string", "v": "main"}])
            self._respond_u32(fc, msg, 0xBEEF)
            return True
        self.errors.append(f"unknown fake-server mode {self.mode}")
        return False
