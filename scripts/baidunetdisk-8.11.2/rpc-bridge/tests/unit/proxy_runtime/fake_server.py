#!/usr/bin/env python3
"""T01: in-process fake be-server + harness build helpers.

This module is imported by the test_*.py files in this suite (its name does
not match test_*, so run_all.sh does not execute it as a test).

It speaks exactly the frozen wire protocol from common/protocol.h:

  * 28-byte packed header, little endian
  * REQUEST:  u32 argc + argc values
  * RESPONSE: i32 status + return value + inout values (arg order)
  * CALLBACK: u64 token + u32 proto_id + u32 argc + values
  * CALLBACK_RESULT: u64 token + i32 status + one value
  * ERROR:    i32 status + UTF-8 detail

Adversarial modes (used by the negative tests) send a corrupt magic, an
unsupported version, an oversized payload_len or half a header.

Nothing here starts a separate process: the server is a thread inside the
test process, and every socket lives in the per-test BE_TEST_TMP directory.
"""

from __future__ import annotations

import atexit
import os
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import threading
import time
import pathlib

# ------------------------------------------------------------------ #
# wire protocol constants (common/protocol.h)                         #
# ------------------------------------------------------------------ #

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

FLAG_VERSION_MISMATCH = 1 << 2
FLAG_CALLBACK_RESULT_WANTED = 1 << 4

FN_HANDSHAKE = 0xF0000001
FN_PING = 0xF0000002
FN_CALLBACK_RELEASE = 0xF0000003

# Keep in sync with tests/unit/proxy_runtime/harness.c
FN_ECHO_U32 = 0x7001
FN_ECHO_MIX = 0x7002
FN_ECHO_STR = 0x7003
FN_ECHO_ARRAY = 0x7004
FN_ECHO_PTR = 0x7005
FN_ECHO_BOOL = 0x7006
FN_F32_BITS = 0x7007
FN_F64_BITS = 0x7008
FN_SLOW = 0x7009
FN_NO_REPLY = 0x700A
FN_BIG_STR = 0x700B
FN_CALLBACK = 0x700C
FN_STATUS_ERR = 0x700D
FN_MIXED = 0x700E
FN_PARTIAL = 0x700F
FN_BAD_MAGIC = 0x7010
FN_BAD_VERSION = 0x7011
FN_BAD_LEN = 0x7012
FN_CLOSE_AFTER = 0x7013
FN_NESTED = 0x7014
FN_FREE_STR = 0x7015
FN_U64 = 0x7016
FN_BYTES_ECHO = 0x7017
FN_VERSION_OLD = 0x7018

PROTO_STR_CB = 0x00001234
PROTO_NESTED_CB = 0x00005678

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

# value kinds whose payload is carried explicitly in `len` bytes
VARLEN_KINDS = (8, 9, 12)


# ------------------------------------------------------------------ #
# value encoding / decoding                                           #
# ------------------------------------------------------------------ #


def _as_bytes(v) -> bytes:
    if isinstance(v, bytes):
        return v
    if isinstance(v, bytearray):
        return bytes(v)
    if isinstance(v, str):
        return v.encode("utf-8")
    if v is None:
        return b""
    return str(v).encode("utf-8")


def _bits(spec, key, mask):
    raw = spec[key]
    if isinstance(raw, str):
        return int(raw, 0) & mask
    return int(raw) & mask


def encode_value(spec) -> bytes:
    """spec: {"kind": name, "v": ..., "items": [...], "flags": n, "bits": hex}"""
    if not isinstance(spec, dict):
        raise TypeError(f"value spec must be a dict, got {type(spec)!r}")
    kind = KIND[spec.get("kind", "void")]
    flags = int(spec.get("flags", 0))
    count = 0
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
        if "bits" in spec:
            payload = struct.pack("<I", _bits(spec, "bits", 0xFFFFFFFF))
        else:
            payload = struct.pack("<f", float(spec.get("v", 0.0)))
    elif kind == 7:
        if "bits" in spec:
            payload = struct.pack("<Q", _bits(spec, "bits", 0xFFFFFFFFFFFFFFFF))
        else:
            payload = struct.pack("<d", float(spec.get("v", 0.0)))
    elif kind in VARLEN_KINDS:
        payload = _as_bytes(spec.get("v"))
    elif kind == 10:
        payload = struct.pack("<Q", int(spec.get("v", 0)) & 0xFFFFFFFFFFFFFFFF)
    elif kind == 11:
        items = spec.get("items", [])
        count = len(items)
        for item in items:
            b = _as_bytes(item)
            payload += struct.pack("<I", len(b)) + b
    else:
        raise ValueError(f"bad kind {kind}")

    length = len(payload) if kind in VARLEN_KINDS else 0
    return struct.pack("<BBHII", kind, flags, 0, count, length) + payload


def decode_value(buf: bytes, off: int):
    if off + 12 > len(buf):
        raise ValueError("truncated value prefix")
    kind, flags, _reserved, count, length = struct.unpack_from("<BBHII", buf, off)
    off += 12
    out = {"kind": KIND_NAME.get(kind, "void"), "kind_id": kind, "flags": flags,
           "count": count, "len": length}
    if kind == 0:
        pass
    elif kind == 1:
        out["v"] = struct.unpack_from("<i", buf, off)[0]
        off += 4
    elif kind == 2:
        out["v"] = struct.unpack_from("<I", buf, off)[0]
        off += 4
    elif kind == 3:
        out["v"] = struct.unpack_from("<q", buf, off)[0]
        off += 8
    elif kind == 4:
        out["v"] = struct.unpack_from("<Q", buf, off)[0]
        off += 8
    elif kind == 5:
        out["v"] = buf[off] != 0
        off += 1
    elif kind == 6:
        out["bits"] = struct.unpack_from("<I", buf, off)[0]
        out["v"] = struct.unpack_from("<f", buf, off)[0]
        off += 4
    elif kind == 7:
        out["bits"] = struct.unpack_from("<Q", buf, off)[0]
        out["v"] = struct.unpack_from("<d", buf, off)[0]
        off += 8
    elif kind in VARLEN_KINDS:
        out["v"] = buf[off:off + length]
        off += length
    elif kind == 10:
        out["v"] = struct.unpack_from("<Q", buf, off)[0]
        off += 8
    elif kind == 11:
        items = []
        for _ in range(count):
            n = struct.unpack_from("<I", buf, off)[0]
            off += 4
            items.append(buf[off:off + n])
            off += n
        out["items"] = items
    else:
        raise ValueError(f"unknown value kind {kind}")
    return out, off


def decode_values(buf: bytes, off: int, count: int):
    vals = []
    for _ in range(count):
        v, off = decode_value(buf, off)
        vals.append(v)
    return vals, off


def encode_frame(mtype: int, request_id: int, fn_id: int, payload: bytes = b"",
                 flags: int = 0, version: int = VERSION, magic: int = MAGIC,
                 payload_len=None) -> bytes:
    n = len(payload) if payload_len is None else payload_len
    return struct.pack(HEADER_FMT, magic, version, mtype, flags, request_id,
                       fn_id & 0xFFFFFFFF, n) + payload


def ih32(v: int) -> bytes:
    return struct.pack("<i", int(v))


def iu32(v: int) -> bytes:
    return struct.pack("<I", int(v) & 0xFFFFFFFF)


# ------------------------------------------------------------------ #
# fake server                                                         #
# ------------------------------------------------------------------ #


class FakeServer:
    """One-thread Unix-socket server that accepts connections until stopped.

    `mode` selects adversarial behaviour; only the T01 suite uses it:
        normal | partial | bad_magic | bad_version | bad_len | close_after
    """

    def __init__(self, path, mode="normal", lib_version="fake-1.0",
                 verbose=False):
        self.path = str(path)
        self.mode = mode
        self.lib_version = lib_version
        self.verbose = verbose
        self._stop = threading.Event()
        self._sock = None
        self._thread = None
        self.connections = 0
        self.requests = []          # dicts: fn_id, request_id, args
        self.errors = []            # dicts: request_id, fn_id, status, detail
        self.callback_results = []  # dicts: token, status, value
        self.notes = []
        self._await = None          # pending callback result state

    # -- lifecycle ------------------------------------------------- #
    def start(self):
        if os.path.exists(self.path):
            os.unlink(self.path)
        s = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        s.bind(self.path)
        os.chmod(self.path, 0o600)
        s.listen(8)
        s.settimeout(0.1)
        self._sock = s
        self._thread = threading.Thread(target=self._run, name="fake-be-server",
                                        daemon=True)
        self._thread.start()
        return self

    def stop(self):
        self._stop.set()
        if self._thread is not None:
            self._thread.join(5)
            self._thread = None
        if self._sock is not None:
            try:
                self._sock.close()
            except OSError:
                pass
            self._sock = None
        try:
            os.unlink(self.path)
        except OSError:
            pass

    def __enter__(self):
        return self.start()

    def __exit__(self, *exc):
        self.stop()
        return False

    # -- internals -------------------------------------------------- #
    def _log(self, msg):
        if self.verbose:
            print(f"[fake-server] {msg}", file=sys.stderr, flush=True)

    def _run(self):
        while not self._stop.is_set():
            try:
                conn, _ = self._sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            self.connections += 1
            self._log(f"connection #{self.connections}")
            try:
                self._serve(conn)
            except (EOFError, ConnectionResetError, BrokenPipeError):
                self._log("client went away")
            except OSError as exc:
                self._log(f"connection error: {exc}")
            finally:
                try:
                    conn.close()
                except OSError:
                    pass

    def _fill(self, conn, buf: bytearray, n: int) -> bool:
        """Fill buf up to n bytes.  Returns False when the socket timed out
        (the caller then re-checks deadlines before trying again)."""
        while len(buf) < n:
            try:
                chunk = conn.recv(65536)
            except socket.timeout:
                if self._stop.is_set():
                    raise EOFError
                return False
            if not chunk:
                raise EOFError
            buf.extend(chunk)
        return True

    def _serve(self, conn):
        conn.settimeout(0.05)
        buf = bytearray()
        while not self._stop.is_set():
            if not self._fill(conn, buf, HEADER_SIZE):
                if self._await is not None and time.time() > self._await["deadline"]:
                    self.notes.append("callback result timed out; answering anyway")
                    self._finish_await(conn)
                continue
            magic, version, mtype, flags, rid, fn_id, plen = struct.unpack_from(
                HEADER_FMT, buf, 0)
            if magic != MAGIC or version > VERSION or plen > MAX_MESSAGE:
                self.notes.append(f"client sent bad header magic={magic:#x} "
                                  f"version={version} plen={plen}")
                return
            if not self._fill(conn, buf, HEADER_SIZE + plen):
                continue
            payload = bytes(buf[HEADER_SIZE:HEADER_SIZE + plen])
            del buf[:HEADER_SIZE + plen]
            msg = {"type": mtype, "flags": flags, "request_id": rid,
                   "fn_id": fn_id, "payload": payload}
            self._log(f"<- type={mtype} fn={fn_id:#06x} id={rid} len={plen}")

            if mtype == MSG_REQUEST:
                if not self._handle_request(conn, msg):
                    return
            elif mtype == MSG_CALLBACK_RESULT:
                self._on_callback_result(conn, msg)
            elif mtype == MSG_ERROR:
                status = struct.unpack_from("<i", payload, 0)[0] if len(payload) >= 4 else 0
                detail = payload[4:].decode("utf-8", "replace")
                self.errors.append({"request_id": rid, "fn_id": fn_id,
                                    "status": status, "detail": detail})
                self._log(f"client ERROR status={status} {detail!r}")
                self._finish_await(conn)
            elif mtype == MSG_RESPONSE:
                self.notes.append("client sent a RESPONSE")

    # -- requests --------------------------------------------------- #
    def _handle_request(self, conn, msg):
        fn = msg["fn_id"]
        rid = msg["request_id"]
        payload = msg["payload"]

        # Reserved control operations: their payloads are not value vectors.
        if fn == FN_PING:
            self.requests.append({"fn_id": fn, "request_id": rid, "args": [],
                                  "flags": msg["flags"],
                                  "conn": self.connections})
            self._send(conn, encode_frame(MSG_RESPONSE, rid, fn, ih32(0)))
            return True
        if fn == FN_HANDSHAKE:
            self.requests.append({"fn_id": fn, "request_id": rid, "args": [],
                                  "flags": msg["flags"],
                                  "conn": self.connections})
            lib = self.lib_version.encode()
            p = (struct.pack("<HH", VERSION, 0) + struct.pack("<I", len(lib)) + lib
                 + struct.pack("<II", os.getpid(), VERSION))
            self._send(conn, encode_frame(MSG_RESPONSE, rid, fn, p))
            return True
        if fn == FN_CALLBACK_RELEASE:
            # protocol.h defines no response layout; the client sends this with
            # BE_FLAG_NO_REPLY, so a reply is optional.  Send nothing.
            self.requests.append({"fn_id": fn, "request_id": rid,
                                  "args": [{"kind": "u64",
                                            "v": struct.unpack_from("<Q", payload, 0)[0]}],
                                  "flags": msg["flags"],
                                  "conn": self.connections})
            return True

        argc = struct.unpack_from("<I", payload, 0)[0] if len(payload) >= 4 else 0
        try:
            args, _ = decode_values(payload, 4, argc)
        except ValueError as exc:
            self.notes.append(f"bad request payload: {exc}")
            self._send(conn, encode_frame(MSG_ERROR, rid, fn, ih32(-1005) +
                                          b"bad request payload"))
            return True
        self.requests.append({"fn_id": fn, "request_id": rid, "args": args,
                              "flags": msg["flags"],
                              "conn": self.connections})

        # --- adversarial cases ------------------------------------- #
        if self.mode == "partial" or fn == FN_PARTIAL:
            conn.sendall(encode_frame(MSG_RESPONSE, rid, fn, b"")[:10])
            return False
        if self.mode == "bad_magic" or fn == FN_BAD_MAGIC:
            conn.sendall(encode_frame(MSG_RESPONSE, rid, fn, ih32(0), magic=0xDEADBEEF))
            return False
        if self.mode == "bad_version" or fn == FN_BAD_VERSION:
            conn.sendall(encode_frame(MSG_RESPONSE, rid, fn, ih32(0),
                                      version=VERSION + 7))
            return False
        if self.mode == "bad_len" or fn == FN_BAD_LEN:
            conn.sendall(encode_frame(MSG_RESPONSE, rid, fn, b"",
                                      payload_len=MAX_MESSAGE + 1))
            return False

        # --- normal behaviour -------------------------------------- #
        ret = {"kind": "void"}
        status = 0
        inouts = [a for a in args if a["flags"] & 0x2]
        updated = []

        if fn == FN_ECHO_U32:
            v = args[0]["v"] if args else 0
            ret = {"kind": "u32", "v": (int(v) + 1) & 0xFFFFFFFF}
        elif fn == FN_ECHO_MIX:
            ret = {"kind": "u32", "v": 0xA5}
            for a in inouts:
                updated.append(self._bump(a))
        elif fn == FN_ECHO_STR:
            s = args[0]["v"] if args else b""
            ret = {"kind": "string", "v": bytes(s) + b"!"}
        elif fn == FN_ECHO_ARRAY:
            ret = {"kind": "string_array",
                   "items": [bytes(i) for i in (args[0].get("items") or [])]}
        elif fn == FN_ECHO_PTR:
            ret = {"kind": "ptr", "v": 0}
        elif fn == FN_ECHO_BOOL:
            ret = {"kind": "bool", "v": 0 if (args and args[0]["v"]) else 1}
        elif fn == FN_FREE_STR:
            ret = {"kind": "free_str", "v": args[0]["v"] if args else b""}
        elif fn == FN_U64:
            ret = {"kind": "u64", "v": (int(args[0]["v"]) ^ 0xF0F0F0F00F0F0F0F)
                   & 0xFFFFFFFFFFFFFFFF}
        elif fn == FN_BYTES_ECHO:
            ret = {"kind": "bytes", "v": args[0]["v"] if args else b""}
        elif fn == FN_VERSION_OLD:
            ret = {"kind": "u32", "v": 5}
        elif fn == FN_F32_BITS:
            ret = {"kind": "f32", "bits": args[0]["v"]}
        elif fn == FN_F64_BITS:
            ret = {"kind": "f64", "bits": args[0]["v"]}
        elif fn == FN_MIXED:
            ret = {"kind": "u32", "v": argc & 0xFFFFFFFF}
        elif fn == FN_SLOW:
            time.sleep(0.3)
            ret = {"kind": "u32", "v": 1}
        elif fn == FN_NO_REPLY:
            return True  # never answer
        elif fn == FN_BIG_STR:
            n = int(args[0]["v"]) if args else 0
            ret = {"kind": "string", "v": b"B" * n}
        elif fn == FN_STATUS_ERR:
            status = -1010
            ret = {"kind": "void"}
        elif fn == FN_CLOSE_AFTER:
            ret = {"kind": "u32", "v": 99}
        elif fn in (FN_CALLBACK, FN_NESTED):
            token = int(args[0]["v"]) if args else 0xC0FFEE
            proto = PROTO_STR_CB if fn == FN_CALLBACK else PROTO_NESTED_CB
            cb_args = [{"kind": "string", "v": "cb"}, {"kind": "i32", "v": 5}]
            p = struct.pack("<QII", token, proto, len(cb_args))
            for a in cb_args:
                p += encode_value(a)
            self._send(conn, encode_frame(MSG_CALLBACK, rid, token & 0xFFFFFFFF,
                                          p, flags=FLAG_CALLBACK_RESULT_WANTED))
            self._await = {"token": token, "rid": rid, "fn": fn,
                           "deadline": time.time() + 3.0}
            return True
        else:
            self.notes.append(f"unexpected fn_id {fn:#x}")
            ret = {"kind": "u32", "v": 0}

        if fn == FN_CLOSE_AFTER:
            body_done = ih32(status) + encode_value(ret)
            for a in updated:
                body_done += encode_value(a)
            self._send(conn, encode_frame(MSG_RESPONSE, rid, fn, body_done))
            return False

        body = ih32(status) + encode_value(ret)
        for a in updated:
            body += encode_value(a)
        # An older protocol version is a warning, not an error (section 3.5).
        version = 0 if fn == FN_VERSION_OLD else VERSION
        self._send(conn, encode_frame(MSG_RESPONSE, rid, fn, body, version=version))
        return True

    def _bump(self, a):
        kind = a["kind"]
        if kind == "i32":
            return {"kind": "i32", "v": a["v"] + 1, "flags": 0x2}
        if kind == "i64":
            return {"kind": "i64", "v": a["v"] + 2, "flags": 0x2}
        if kind == "u32":
            return {"kind": "u32", "v": (a["v"] + 1) & 0xFFFFFFFF, "flags": 0x2}
        if kind == "bool":
            return {"kind": "bool", "v": 0 if a["v"] else 1, "flags": 0x2}
        if kind == "f64":
            return {"kind": "f64", "v": a["v"] + 0.5, "flags": 0x2}
        return a

    def _on_callback_result(self, conn, msg):
        p = msg["payload"]
        if len(p) < 12:
            self.notes.append("short CALLBACK_RESULT")
            return
        token, status = struct.unpack_from("<Qi", p, 0)
        value, _ = decode_value(p, 12)
        self.callback_results.append({"token": token, "status": status,
                                      "value": value, "request_id": msg["request_id"]})
        self._log(f"CALLBACK_RESULT token={token:#x} status={status}")
        self._finish_await(conn)

    def _finish_await(self, conn):
        if self._await is None:
            return
        state = self._await
        self._await = None
        if state["fn"] == FN_NESTED:
            ret = {"kind": "u32", "v": 8}
        else:
            ret = {"kind": "u32", "v": 7}
        body = ih32(0) + encode_value(ret)
        self._send(conn, encode_frame(MSG_RESPONSE, state["rid"], state["fn"], body))

    def _send(self, conn, raw):
        try:
            conn.sendall(raw)
        except OSError as exc:
            self._log(f"send failed: {exc}")


# ------------------------------------------------------------------ #
# test environment + harness build                                    #
# ------------------------------------------------------------------ #

SUITE_DIR = pathlib.Path(__file__).resolve().parent
ROOT = SUITE_DIR.parents[2]  # .../rpc-bridge

PROXY_SOURCES = ["proxy/runtime.c", "proxy/rpc_client.c", "proxy/reader.c",
                 "proxy/values.c"]


_owned_tmp = None


def test_tmp() -> pathlib.Path:
    """Unique per-test directory.  run_all.sh provides BE_TEST_TMP and removes
    it itself; a manual run falls back to a fresh directory under
    /tmp/opencode which this module removes at exit."""
    global _owned_tmp
    tmp = os.environ.get("BE_TEST_TMP")
    if not tmp:
        if _owned_tmp is None:
            _owned_tmp = tempfile.mkdtemp(prefix="be-T01-proxy_runtime-",
                                          dir="/tmp/opencode")
            atexit.register(shutil.rmtree, _owned_tmp, True)
        tmp = _owned_tmp
    p = pathlib.Path(tmp)
    p.mkdir(parents=True, exist_ok=True)
    return p


def _task() -> str:
    return os.environ.get("BE_TASK") or "T01"


def build_harness(mock_callbacks: bool = False, mock_lifecycle: bool = False) -> str:
    """Compile the harness + runtime for loongarch64; cached per task dir.

    BE_HARNESS_BIN overrides the result (used to run the regression tests
    against a deliberately mutated runtime when validating the tests)."""
    override = os.environ.get("BE_HARNESS_BIN")
    if override:
        return override
    task = _task()
    outdir = ROOT / "build" / task / ".testbin"
    outdir.mkdir(parents=True, exist_ok=True)
    name = "harness"
    if mock_callbacks:
        name += "_cb"
    if mock_lifecycle:
        name += "_lc"
    out = outdir / name
    sources = [ROOT / s for s in PROXY_SOURCES] + [SUITE_DIR / "harness.c"]
    if out.exists() and all(out.stat().st_mtime >= s.stat().st_mtime for s in sources):
        return str(out)

    cmd = ["zig", "cc", "-target", "loongarch64-linux-gnu", "-std=c11", "-O2",
           "-g", "-Wall", "-Wextra", "-Wno-unused-parameter", f"-I{ROOT}",
           "-DBE_PROXY"]
    if mock_callbacks:
        cmd.append("-DHARNESS_MOCK_CALLBACKS")
    if mock_lifecycle:
        cmd.append("-DHARNESS_MOCK_LIFECYCLE")
    cmd += [str(s) for s in sources] + ["-pthread", "-o", str(out)]
    proc = subprocess.run(cmd, capture_output=True, text=True)
    if proc.returncode != 0:
        raise RuntimeError("harness build failed:\n" + proc.stdout + proc.stderr)
    if proc.stderr.strip():
        print(proc.stderr, file=sys.stderr, flush=True)
    return str(out)


def run_harness(binary: str, args, timeout=120, env=None, check=True):
    e = os.environ.copy()
    e.pop("BE_TRACE", None)
    e.pop("BE_TRACE_FILE", None)
    e.pop("BE_PROXY_SOCK", None)
    if env:
        e.update(env)
    proc = subprocess.run([binary] + [str(a) for a in args],
                          capture_output=True, text=True, timeout=timeout, env=e)
    if check and proc.returncode != 0:
        raise AssertionError(
            f"harness {args} failed (rc={proc.returncode})\n"
            f"--- stdout ---\n{proc.stdout}\n--- stderr ---\n{proc.stderr}")
    return proc


def require_zig() -> None:
    if subprocess.run(["sh", "-c", "command -v zig"], capture_output=True).returncode:
        print("SKIP: zig not found", file=sys.stderr)
        raise SystemExit(77)


def skip(msg: str):
    print(f"SKIP: {msg}", file=sys.stderr)
    raise SystemExit(77)
