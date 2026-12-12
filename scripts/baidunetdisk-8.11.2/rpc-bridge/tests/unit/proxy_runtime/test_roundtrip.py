#!/usr/bin/env python3
"""T01: normal REQUEST/RESPONSE round-trips, inout, control calls.

Drives the C harness (which links the real proxy runtime) against the
in-process fake be-server.
"""

from __future__ import annotations

import sys
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    sock = str(tmp / "sock")
    harness = F.build_harness()

    with F.FakeServer(sock) as srv:
        F.run_harness(harness, ["roundtrip", sock])
        F.run_harness(harness, ["inout", sock])
        F.run_harness(harness, ["control", sock])
        F.run_harness(harness, ["lazy", sock])

    assert srv.connections >= 4, f"expected 4 connections, got {srv.connections}"

    by_fn = {}
    for req in srv.requests:
        by_fn.setdefault(req["fn_id"], []).append(req)

    # u32 echo: 41 -> 42
    echo = by_fn[F.FN_ECHO_U32]
    assert echo, "no FN_ECHO_U32 request reached the server"
    assert echo[0]["args"][0]["kind"] == "u32" and echo[0]["args"][0]["v"] == 41

    # strings are length-delimited and binary-safe on the wire
    strs = by_fn[F.FN_ECHO_STR]
    assert [s["args"][0]["v"] for s in strs[:2]] == [b"a\x00b\xe4\xb8\xad", b""], strs
    assert [s["args"][0]["len"] for s in strs[:2]] == [6, 0]
    # ret==NULL calls still send their arguments
    assert [s["args"][0]["v"] for s in strs[2:]] == [b"consume", b"consume"]

    # the inout arguments carry BE_VAL_F_INOUT and their initial values
    mix = by_fn[F.FN_ECHO_MIX][0]
    kinds = [(a["kind"], a["v"], bool(a["flags"] & 0x2)) for a in mix["args"]]
    assert kinds == [
        ("i32", 100, False),
        ("i32", -5, True),
        ("i64", 9000000000, True),
        ("u32", 7, True),
        ("bool", True, True),
        ("f64", 1.25, True),
    ], kinds

    # a string array arrives with its items and the count in `count`
    arr = by_fn[F.FN_ECHO_ARRAY][0]["args"][0]
    assert arr["kind"] == "string_array" and arr["count"] == 3, arr
    assert arr["items"] == [b"x", b"", "中文".encode()], arr["items"]

    # free_str / bytes / u64 round-trips reached the server with exact bytes
    fs = by_fn[F.FN_FREE_STR][0]["args"][0]
    assert fs["kind"] == "string" and fs["v"] == b"/s\x00path", fs
    be = by_fn[F.FN_BYTES_ECHO][0]["args"][0]
    assert be["kind"] == "bytes" and be["v"] == b"\x00\xff\x7f\x80", be
    u64 = by_fn[F.FN_U64][0]["args"][0]
    assert u64["kind"] == "u64" and u64["v"] == 0xFFFF00000000FFFF, u64

    # HANDSHAKE / PING / CALLBACK_RELEASE were all seen
    assert F.FN_HANDSHAKE in by_fn, "no handshake"
    assert F.FN_PING in by_fn, "no ping"
    assert F.FN_CALLBACK_RELEASE in by_fn, "no callback release"

    # request_ids are unique within each connection
    per_conn = {}
    for r in srv.requests:
        per_conn.setdefault(r["conn"], []).append(r["request_id"])
    for conn, ids in per_conn.items():
        assert len(ids) == len(set(ids)), f"duplicate request_id on conn {conn}"

    # protocol errors the client reported (there should be none here)
    assert not srv.errors, srv.errors
    assert not srv.notes, srv.notes

    print(f"PASS roundtrip: {len(srv.requests)} requests, "
          f"{srv.connections} connections")
    return 0


if __name__ == "__main__":
    sys.exit(main())
