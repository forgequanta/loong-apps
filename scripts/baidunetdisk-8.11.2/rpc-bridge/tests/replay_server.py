#!/usr/bin/env python3
"""T00: fake be-server for offline group tests (T10..T16).

It speaks exactly the wire protocol in common/protocol.h, returns fixtures by
fn_id (or fn name), and can emit CALLBACK messages before the RESPONSE.

Usage
-----
    tests/replay_server.py --socket "$SOCK" --fixtures fixtures.json \
        --api common/api.json [--once] [--ready-file "$READY"]

Fixtures JSON
-------------
    {
      "default": {"status": 0, "ret": {"kind": "u32", "v": 0}},
      "responses": {
        "browser_engine_get_version": {"ret": {"kind": "string", "v": "1.3.7.42"}},
        "browser_engine_get_param_by_id": {
            "ret": {"kind": "free_str", "v": "/some/path"},
            "inout": [{"kind": "i32", "v": 0}]
        },
        "123456789": {"status": -1010}
      },
      "callbacks": {
        "browser_engine_fetch_file_list": [
          {"token_arg": 5, "proto": "browserEngineFetchFileListCallback",
           "args": [{"kind": "string", "v": "/"}, {"kind": "i32", "v": 0}],
           "want_result": false, "delay_ms": 0}
        ]
      }
    }

* "responses" keys may be a function name or a decimal/hex fn_id string.
* "callbacks" keys are function names/ids.  A callback entry's token is
  taken from request argument "token_arg" when it is a u64 value; otherwise
  "token" (default 0xC0FFEE) is used.
* "inout" is optional.  When omitted, the request's inout arguments are
  echoed back unchanged.  When present it is a list in argument order (only
  inout positions are consumed) or an object {"1": value} keyed by index.
* "want_result": true makes the server wait for CALLBACK_RESULT and pass
  "result" (a value) back to the library.  Only browserEnginePlayerBufCallback
  uses this in the real API.

Exit codes: 0 clean, 2 usage/IO, 3 protocol error.
"""

from __future__ import annotations

import argparse
import json
import os
import signal
import socket
import struct
import sys
import time

MAGIC = 0x42454E31
VERSION = 1
HEADER_FMT = "<IHHIQII"
HEADER_SIZE = struct.calcsize(HEADER_FMT)
MAX_MESSAGE = 16 * 1024 * 1024

MSG_REQUEST = 1
MSG_RESPONSE = 2
MSG_CALLBACK = 3
MSG_CALLBACK_RESULT = 4
MSG_ERROR = 5

FN_HANDSHAKE = 0xF0000001
FN_PING = 0xF0000002
FN_CALLBACK_RELEASE = 0xF0000003

KIND = {
    "void": 0, "i32": 1, "u32": 2, "i64": 3, "u64": 4, "bool": 5,
    "f32": 6, "f64": 7, "string": 8, "bytes": 9, "ptr": 10,
    "string_array": 11, "free_str": 12,
}
KIND_NAME = {v: k for k, v in KIND.items()}
FIXED_SIZE = {0: 0, 1: 4, 2: 4, 3: 8, 4: 8, 5: 1, 6: 4, 7: 8, 10: 8}


class ProtocolError(Exception):
    pass


def _as_bytes(v) -> bytes:
    if isinstance(v, bytes):
        return v
    if isinstance(v, str):
        return v.encode("utf-8")
    if v is None:
        return b""
    return str(v).encode("utf-8")


def encode_value(spec) -> bytes:
    if not isinstance(spec, dict):
        # Convenience: a bare scalar becomes a u32/string value.
        if isinstance(spec, str):
            spec = {"kind": "string", "v": spec}
        elif isinstance(spec, bool):
            spec = {"kind": "bool", "v": int(spec)}
        else:
            spec = {"kind": "i32", "v": int(spec)}
    kname = spec.get("kind", "void")
    if isinstance(kname, int):
        kind = kname
    else:
        kind = KIND[kname]
    flags = int(spec.get("flags", 0))
    count = 0
    payload = b""
    if kind == 1:
        payload = struct.pack("<i", int(spec.get("v", 0)))
    elif kind == 2:
        payload = struct.pack("<I", int(spec.get("v", 0)) & 0xFFFFFFFF)
    elif kind == 3:
        payload = struct.pack("<q", int(spec.get("v", 0)))
    elif kind == 4:
        payload = struct.pack("<Q", int(spec.get("v", 0)))
    elif kind == 5:
        payload = struct.pack("<B", 1 if spec.get("v") else 0)
    elif kind == 6:
        payload = struct.pack("<f", float(spec.get("v", 0.0)))
    elif kind == 7:
        payload = struct.pack("<d", float(spec.get("v", 0.0)))
    elif kind in (8, 9, 12):
        payload = _as_bytes(spec.get("v"))
    elif kind == 10:
        payload = struct.pack("<Q", int(spec.get("v", 0)) & 0xFFFFFFFFFFFFFFFF)
    elif kind == 11:
        items = spec.get("items", [])
        count = len(items)
        for it in items:
            b = _as_bytes(it)
            payload += struct.pack("<I", len(b)) + b
    else:
        kind = 0
    # The frozen value prefix carries the byte length only for string/bytes;
    # scalars and arrays use 0 (the array count is in `count`).
    flen = len(payload) if kind in (8, 9, 12) else 0
    return struct.pack("<BBHII", kind, flags, 0, count, flen) + payload


def decode_value(buf: bytes, off: int):
    if off + 12 > len(buf):
        raise ProtocolError("truncated value header")
    kind, flags, _reserved, count, length = struct.unpack_from("<BBHII", buf, off)
    off += 12
    v = None
    if kind in FIXED_SIZE:
        size = FIXED_SIZE[kind]
        if off + size > len(buf):
            raise ProtocolError("truncated scalar value")
        raw = buf[off:off + size]
        off += size
        if kind == 1:
            v = struct.unpack("<i", raw)[0]
        elif kind == 2:
            v = struct.unpack("<I", raw)[0]
        elif kind == 3:
            v = struct.unpack("<q", raw)[0]
        elif kind == 4:
            v = struct.unpack("<Q", raw)[0]
        elif kind == 5:
            v = bool(raw[0])
        elif kind == 6:
            v = struct.unpack("<f", raw)[0]
        elif kind == 7:
            v = struct.unpack("<d", raw)[0]
        elif kind == 10:
            v = struct.unpack("<Q", raw)[0]
    elif kind in (8, 9, 12):
        if off + length > len(buf):
            raise ProtocolError("truncated string value")
        v = buf[off:off + length]
        off += length
    elif kind == 11:
        items = []
        for _ in range(count):
            if off + 4 > len(buf):
                raise ProtocolError("truncated array length")
            n = struct.unpack_from("<I", buf, off)[0]
            off += 4
            if off + n > len(buf):
                raise ProtocolError("truncated array item")
            items.append(buf[off:off + n])
            off += n
        v = items
    else:
        kind = 0
    return {"kind": KIND_NAME.get(kind, "void"), "kind_id": kind, "flags": flags,
            "count": count, "len": length, "v": v}, off


def decode_values(buf: bytes, off: int, count: int):
    out = []
    for _ in range(count):
        v, off = decode_value(buf, off)
        out.append(v)
    return out, off


def read_full(conn, n: int) -> bytes:
    chunks = []
    left = n
    while left > 0:
        b = conn.recv(left)
        if not b:
            raise EOFError
        chunks.append(b)
        left -= len(b)
    return b"".join(chunks)


def send_message(conn, mtype: int, request_id: int, fn_id: int,
                 payload: bytes = b"", flags: int = 0) -> None:
    if len(payload) > MAX_MESSAGE:
        raise ProtocolError("payload too large")
    hdr = struct.pack(HEADER_FMT, MAGIC, VERSION, mtype, flags, request_id,
                      fn_id & 0xFFFFFFFF, len(payload))
    conn.sendall(hdr + payload)


def recv_message(conn):
    raw = read_full(conn, HEADER_SIZE)
    magic, version, mtype, flags, request_id, fn_id, plen = struct.unpack(HEADER_FMT, raw)
    if magic != MAGIC:
        raise ProtocolError(f"bad magic 0x{magic:08x}")
    if version > VERSION:
        raise ProtocolError(f"unsupported version {version}")
    if plen > MAX_MESSAGE or plen > 64 * 1024 * 1024:
        raise ProtocolError(f"payload too large: {plen}")
    payload = read_full(conn, plen) if plen else b""
    return {"type": mtype, "flags": flags, "request_id": request_id,
            "fn_id": fn_id, "payload": payload, "version": version}


class ReplayServer:
    def __init__(self, socket_path: str, fixtures: dict | None = None,
                 api_path: str | None = None, once: bool = False,
                 verbose: bool = False, lib_version: str = "replay-1.0"):
        self.socket_path = socket_path
        self.fixtures = fixtures or {}
        self.once = once
        self.verbose = verbose
        self.ready_file = None
        self.lib_version = lib_version
        self.fn_by_name = {}
        self.name_by_id = {}
        self.proto_by_name = {}
        if api_path:
            self._load_api(api_path)
        self.stop = False
        self._sock = None

    def _load_api(self, path: str) -> None:
        with open(path, "r", encoding="utf-8") as f:
            api = json.load(f)
        for fn in api.get("funcs", []):
            self.fn_by_name[fn["name"]] = fn["fn_id"]
            self.name_by_id[fn["fn_id"]] = fn["name"]
        for p in api.get("protos", []):
            self.proto_by_name[p["name"]] = p["proto_id"]

    def _log(self, msg: str) -> None:
        if self.verbose:
            print(f"[replay] {msg}", file=sys.stderr, flush=True)

    def _lookup_response(self, fn_id: int):
        responses = self.fixtures.get("responses", {})
        name = self.name_by_id.get(fn_id)
        if name is not None and name in responses:
            return responses[name]
        for key in (str(fn_id), hex(fn_id)):
            if key in responses:
                return responses[key]
        return self.fixtures.get("default")

    def _lookup_callbacks(self, fn_id: int):
        cbs = self.fixtures.get("callbacks", {})
        if isinstance(cbs, list):
            name = self.name_by_id.get(fn_id)
            return [c for c in cbs if c.get("on") in (name, fn_id, str(fn_id), hex(fn_id))]
        name = self.name_by_id.get(fn_id)
        if name is not None and name in cbs:
            return cbs[name]
        for key in (str(fn_id), hex(fn_id)):
            if key in cbs:
                return cbs[key]
        return cbs.get("*", [])

    def _proto_id(self, cb: dict) -> int:
        proto = cb.get("proto")
        if isinstance(proto, int):
            return proto
        if isinstance(proto, str):
            if proto in self.proto_by_name:
                return self.proto_by_name[proto]
            try:
                return int(proto, 0)
            except ValueError:
                pass
        return int(cb.get("proto_id", 0))

    def _handle_request(self, conn, msg) -> bool:
        payload = msg["payload"]
        if len(payload) < 4:
            send_message(conn, MSG_ERROR, msg["request_id"], msg["fn_id"],
                         struct.pack("<i", -1005) + b"truncated request")
            return True
        argc = struct.unpack_from("<I", payload, 0)[0]
        args, _off = decode_values(payload, 4, argc)
        fn_id = msg["fn_id"]
        name = self.name_by_id.get(fn_id, f"0x{fn_id:08x}")
        self._log(f"REQUEST {name} id={msg['request_id']} argc={argc}")

        # Reserved control requests.
        if fn_id == FN_PING:
            send_message(conn, MSG_RESPONSE, msg["request_id"], fn_id,
                         struct.pack("<i", 0))
            return True
        if fn_id == FN_CALLBACK_RELEASE:
            send_message(conn, MSG_RESPONSE, msg["request_id"], fn_id,
                         struct.pack("<i", 0))
            return True
        if fn_id == FN_HANDSHAKE:
            lib = _as_bytes(self.lib_version)
            p = (struct.pack("<HH", VERSION, 0) + struct.pack("<I", len(lib)) + lib +
                 struct.pack("<II", os.getpid(), VERSION))
            send_message(conn, MSG_RESPONSE, msg["request_id"], fn_id, p)
            return True

        # Emit any scheduled CALLBACKs before the response.
        for cb in self._lookup_callbacks(fn_id):
            if cb.get("delay_ms"):
                time.sleep(float(cb["delay_ms"]) / 1000.0)
            token_arg = cb.get("token_arg")
            token = int(cb.get("token", 0xC0FFEE))
            if isinstance(token_arg, int) and 0 <= token_arg < len(args):
                a = args[token_arg]
                if a["kind"] == "u64" and a["v"]:
                    token = int(a["v"])
            proto_id = self._proto_id(cb)
            cb_args = cb.get("args", [])
            p = struct.pack("<QII", token, proto_id, len(cb_args))
            for a in cb_args:
                p += encode_value(a)
            self._log(f"CALLBACK token=0x{token:x} proto=0x{proto_id:08x} argc={len(cb_args)}")
            send_message(conn, MSG_CALLBACK, msg["request_id"], token & 0xFFFFFFFF,
                         p, flags=0x10 if cb.get("want_result") else 0)
            if cb.get("want_result"):
                self._await_callback_result(conn, token, cb)

        fixture = self._lookup_response(fn_id)
        if fixture is None:
            status = -1010  # BE_ERR_UNKNOWN_FN
            ret = {"kind": "void"}
            inout_override = None
        else:
            status = int(fixture.get("status", 0))
            ret = fixture.get("ret", {"kind": "void"})
            inout_override = fixture.get("inout")

        rp = struct.pack("<i", status) + encode_value(ret)
        inout_args = [a for a in args if a["flags"] & 0x2]
        if isinstance(inout_override, dict):
            for idx, a in enumerate(inout_args):
                rp += encode_value(inout_override.get(str(idx), inout_override.get(idx, a)))
        elif isinstance(inout_override, list):
            for idx, a in enumerate(inout_args):
                rp += encode_value(inout_override[idx] if idx < len(inout_override) else a)
        else:
            for a in inout_args:
                rp += encode_value(a)
        send_message(conn, MSG_RESPONSE, msg["request_id"], fn_id, rp)
        self._log(f"RESPONSE {name} status={status}")
        return True

    def _await_callback_result(self, conn, token: int, cb: dict) -> None:
        deadline = time.time() + float(cb.get("result_timeout_ms", 5000)) / 1000.0
        while time.time() < deadline:
            try:
                conn.settimeout(max(0.01, deadline - time.time()))
                msg = recv_message(conn)
            except (socket.timeout, TimeoutError):
                return
            finally:
                conn.settimeout(None)
            if msg["type"] == MSG_CALLBACK_RESULT:
                p = msg["payload"]
                if len(p) >= 12:
                    t, status = struct.unpack_from("<Qi", p, 0)
                    if t == token:
                        self._log(f"CALLBACK_RESULT token=0x{t:x} status={status}")
                        return
            elif msg["type"] == MSG_REQUEST:
                # Nested request from a callback; serve it before continuing.
                self._handle_request(conn, msg)

    def serve_forever(self) -> int:
        if os.path.exists(self.socket_path):
            os.unlink(self.socket_path)
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.bind(self.socket_path)
        os.chmod(self.socket_path, 0o600)
        s.listen(8)
        self._sock = s
        self._log(f"listening on {self.socket_path}")
        if self.ready_file:
            with open(self.ready_file, "w", encoding="utf-8") as f:
                f.write("ready\n")
        try:
            while not self.stop:
                conn, _ = s.accept()
                self._log("client connected")
                try:
                    while not self.stop:
                        msg = recv_message(conn)
                        if msg["type"] == MSG_REQUEST:
                            self._handle_request(conn, msg)
                        elif msg["type"] == MSG_CALLBACK_RESULT:
                            continue
                        elif msg["type"] == MSG_ERROR:
                            self._log("client ERROR message")
                except EOFError:
                    self._log("client EOF")
                except (ConnectionResetError, BrokenPipeError):
                    self._log("client reset")
                finally:
                    conn.close()
                if self.once:
                    break
        finally:
            s.close()
            try:
                os.unlink(self.socket_path)
            except FileNotFoundError:
                pass
        return 0


def main(argv=None) -> int:
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--socket", required=True)
    ap.add_argument("--fixtures", default=None)
    ap.add_argument("--api", default=None)
    ap.add_argument("--once", action="store_true")
    ap.add_argument("--ready-file", default=None)
    ap.add_argument("--lib-version", default="replay-1.0")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args(argv)

    fixtures = {}
    if args.fixtures:
        with open(args.fixtures, "r", encoding="utf-8") as f:
            fixtures = json.load(f)
    api_path = args.api
    if api_path is None:
        guess = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "common", "api.json")
        if os.path.exists(guess):
            api_path = guess

    srv = ReplayServer(args.socket, fixtures, api_path, args.once, args.verbose,
                       args.lib_version)

    def on_signal(_signum, _frame):
        srv.stop = True

    signal.signal(signal.SIGTERM, on_signal)
    signal.signal(signal.SIGINT, on_signal)

    srv.ready_file = args.ready_file
    try:
        return srv.serve_forever()
    except (ProtocolError, OSError) as exc:
        print(f"replay_server: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    sys.exit(main())
