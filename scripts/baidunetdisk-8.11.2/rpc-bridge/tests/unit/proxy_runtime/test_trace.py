#!/usr/bin/env python3
"""T01: trace hooks (INTERFACES.md section 8) -- JSONL, deterministic keys.

Checks the two layers T01 owns:

  proxy-wire  {"ts_us","layer","dir","msg","request_id","fn_id","token",
               "payload_len","flags"}
  proxy-c     {"ts_us","layer","dir","request_id","fn_id","fn","args","ret",
               "status"}

bytes values are hashed (never dumped), strings keep their exact length and
binary content, and no raw pointer is ever printed.
"""

from __future__ import annotations

import hashlib
import json
import re
import sys
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402

BIN = b"\x00\x01\xff\x10"


def parse_jsonl(path: pathlib.Path):
    lines = path.read_text(encoding="utf-8").splitlines()
    assert lines, "trace file is empty"
    out = []
    for line in lines:
        out.append((line, json.loads(line)))
    return out


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    sock = str(tmp / "sock")
    trace = tmp / "trace.jsonl"
    harness = F.build_harness()

    with F.FakeServer(sock) as srv:
        proc = F.run_harness(harness, ["trace", sock, str(trace)])
    m = re.search(r"request_id=(\d+) fn_id=(\d+)", proc.stdout)
    assert m, proc.stdout
    rid, fn_id = int(m.group(1)), int(m.group(2))
    assert fn_id == F.FN_MIXED

    entries = parse_jsonl(trace)
    assert entries, "no trace lines"

    # ---- deterministic key order, exactly one JSON object per line -------- #
    wire_keys = ["ts_us", "layer", "dir", "msg", "request_id", "fn_id", "token",
                 "payload_len", "flags"]
    call_keys = ["ts_us", "layer", "dir", "request_id", "fn_id", "fn", "args",
                 "ret", "status"]
    for raw, obj in entries:
        assert raw.startswith("{") and raw.endswith("}"), raw
        assert "layer" in obj and obj["layer"] in ("proxy-wire", "proxy-c"), obj
        keys = list(obj.keys())
        expect = wire_keys if obj["layer"] == "proxy-wire" else call_keys
        assert keys == expect, f"key order/set mismatch: {keys} != {expect}\n{raw}"

    wire = [o for _, o in entries if o["layer"] == "proxy-wire"]
    calls = [o for _, o in entries if o["layer"] == "proxy-c"]

    tx = [o for o in wire if o["dir"] == "tx" and o["msg"] == "REQUEST"]
    rx = [o for o in wire if o["dir"] == "rx" and o["msg"] == "RESPONSE"]
    assert len(tx) == 1 and len(rx) == 1, (tx, rx)
    assert tx[0]["request_id"] == rid and rx[0]["request_id"] == rid
    assert tx[0]["fn_id"] == fn_id and rx[0]["fn_id"] == fn_id
    assert tx[0]["token"] == 0
    assert tx[0]["payload_len"] > 0

    assert len(calls) == 1, calls
    call = calls[0]
    assert call["request_id"] == rid and call["fn_id"] == fn_id
    assert call["status"] == 0
    assert call["ret"] == {"kind": "u32", "v": 3}, call["ret"]

    args = call["args"]
    assert len(args) == 3, args
    assert args[0] == {"kind": "u32", "v": 0xDEADBEEF}
    assert args[1]["kind"] == "string" and args[1]["len"] == 8
    assert args[1]["v"] == "hi\x00there", repr(args[1]["v"])
    assert args[2]["kind"] == "bytes" and args[2]["len"] == len(BIN)
    assert args[2]["sha256"] == hashlib.sha256(BIN).hexdigest(), args[2]
    assert "v" not in args[2], "bytes must be hashed, not dumped"

    raw_all = "\n".join(raw for raw, _ in entries)
    # no raw pointer tokens anywhere (the protocol only ever carries ptr 0)
    assert not re.search(r'"v":"0x[1-9a-fA-F][0-9a-fA-F]*"', raw_all), raw_all

    # ---- BE_TRACE_FILE drives tracing without an explicit set_path -------- #
    env_trace = tmp / "trace-env.jsonl"
    sock2 = str(tmp / "sock2")
    with F.FakeServer(sock2) as srv2:
        F.run_harness(harness, ["control", sock2],
                      env={"BE_TRACE_FILE": str(env_trace)})
    entries2 = parse_jsonl(env_trace)
    assert any(o["layer"] == "proxy-wire" and o["msg"] == "REQUEST"
               for _, o in entries2), entries2
    assert any(o["layer"] == "proxy-c" for _, o in entries2), entries2

    print(f"PASS trace: {len(entries)} lines (wire+call), bytes hashed, "
          f"BE_TRACE_FILE honoured")
    return 0


if __name__ == "__main__":
    sys.exit(main())
