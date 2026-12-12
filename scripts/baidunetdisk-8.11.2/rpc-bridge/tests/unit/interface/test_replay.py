#!/usr/bin/env python3
"""T00: smoke-test tests/replay_server.py against the frozen wire protocol.

Covers RESPONSE, inout echo/override, and a CALLBACK emitted before RESPONSE
(the mechanism T10..T16 rely on).  No C library and no Electron are needed.
"""

from __future__ import annotations

import json
import os
import socket
import struct
import subprocess
import sys
import tempfile
import time
import pathlib

ROOT = pathlib.Path(__file__).resolve().parents[3]  # rpc-bridge/
sys.path.insert(0, str(ROOT / "tests"))
import replay_server as R  # noqa: E402


def recv_msg(conn):
    hdr = b""
    while len(hdr) < R.HEADER_SIZE:
        b = conn.recv(R.HEADER_SIZE - len(hdr))
        if not b:
            raise EOFError
        hdr += b
    magic, version, mtype, flags, rid, fn_id, plen = struct.unpack(R.HEADER_FMT, hdr)
    assert magic == R.MAGIC, hex(magic)
    assert version == R.VERSION, version
    payload = b""
    while len(payload) < plen:
        b = conn.recv(plen - len(payload))
        if not b:
            raise EOFError
        payload += b
    return mtype, rid, fn_id, flags, payload


def send_msg(conn, mtype, rid, fn_id, payload=b"", flags=0):
    conn.sendall(struct.pack(R.HEADER_FMT, R.MAGIC, R.VERSION, mtype, flags,
                             rid, fn_id, len(payload)) + payload)


def main() -> int:
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP") or tempfile.mkdtemp(prefix="be-replay-"))
    tmp.mkdir(parents=True, exist_ok=True)
    sock = tmp / "be.sock"
    ready = tmp / "ready"
    fixtures = tmp / "fixtures.json"
    api_path = ROOT / "common" / "api.json"
    api = json.loads(api_path.read_text(encoding="utf-8"))
    by_name = {f["name"]: f for f in api["funcs"]}
    proto_ids = {p["name"]: p["proto_id"] for p in api["protos"]}
    fake_fn = 0x1234

    fixtures.write_text(json.dumps({
        "responses": {
            "browser_engine_get_version": {"ret": {"kind": "string", "v": "1.3.7.42"}},
            "browser_engine_get_param_by_id": {
                "ret": {"kind": "free_str", "v": "/tmp/p"},
                "inout": [{"kind": "i32", "v": 1}],
            },
            str(fake_fn): {"ret": {"kind": "u32", "v": 7}},
        },
        "callbacks": {
            str(fake_fn): [{
                "token_arg": 0,
                "proto": "browserEngineInternalLogCallback",
                "args": [{"kind": "u32", "v": 1}, {"kind": "string", "v": "hi"}],
            }],
        },
    }), encoding="utf-8")

    proc = subprocess.Popen(
        [sys.executable, str(ROOT / "tests" / "replay_server.py"),
         "--socket", str(sock), "--fixtures", str(fixtures),
         "--api", str(api_path), "--ready-file", str(ready), "--once", "--verbose"],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    try:
        for _ in range(200):
            if ready.exists():
                break
            if proc.poll() is not None:
                raise AssertionError("replay server exited: " + (proc.stderr.read() or ""))
            time.sleep(0.02)
        assert ready.exists(), "replay server did not become ready"

        conn = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        conn.connect(str(sock))

        # 1. plain string return
        fn = by_name["browser_engine_get_version"]["fn_id"]
        send_msg(conn, R.MSG_REQUEST, 1, fn, struct.pack("<I", 0))
        mtype, rid, _fn, _flags, pl = recv_msg(conn)
        assert (mtype, rid) == (R.MSG_RESPONSE, 1)
        status = struct.unpack_from("<i", pl, 0)[0]
        ret, _ = R.decode_value(pl, 4)
        assert status == 0 and ret["v"] == b"1.3.7.42", (status, ret)

        # 2. free_str return + inout update
        fn = by_name["browser_engine_get_param_by_id"]["fn_id"]
        args = (R.encode_value({"kind": "i32", "v": 0}) +
                R.encode_value({"kind": "i32", "v": 0, "flags": 0x2}))
        send_msg(conn, R.MSG_REQUEST, 2, fn, struct.pack("<I", 2) + args)
        mtype, rid, _fn, _flags, pl = recv_msg(conn)
        assert (mtype, rid) == (R.MSG_RESPONSE, 2)
        status = struct.unpack_from("<i", pl, 0)[0]
        ret, off = R.decode_value(pl, 4)
        inout, off = R.decode_value(pl, off)
        assert status == 0 and ret["v"] == b"/tmp/p" and inout["v"] == 1

        # 3. CALLBACK emitted before RESPONSE
        token = 0x123456789ABCDEF0
        args = R.encode_value({"kind": "u64", "v": token})
        send_msg(conn, R.MSG_REQUEST, 3, fake_fn, struct.pack("<I", 1) + args)
        mtype, rid, _fn, _flags, pl = recv_msg(conn)
        assert mtype == R.MSG_CALLBACK, mtype
        got_token, proto_id, argc = struct.unpack_from("<QII", pl, 0)
        cb_args, _ = R.decode_values(pl, 16, argc)
        assert got_token == token
        assert proto_id == proto_ids["browserEngineInternalLogCallback"]
        assert cb_args[1]["v"] == b"hi"
        mtype, rid, _fn, _flags, pl = recv_msg(conn)
        assert (mtype, rid) == (R.MSG_RESPONSE, 3)
        status = struct.unpack_from("<i", pl, 0)[0]
        ret, _ = R.decode_value(pl, 4)
        assert status == 0 and ret["v"] == 7

        conn.close()
        print("replay ok: RESPONSE, inout, CALLBACK-before-RESPONSE")
        return 0
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except subprocess.TimeoutExpired:
            proc.kill()


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"replay FAILED: {exc}", file=sys.stderr)
        sys.exit(1)
