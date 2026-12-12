#!/usr/bin/env python3
"""T04: server-side libffi closures and CALLBACK/CALLBACK_RESULT exchange.

Runs the real x86_64 be-server against tests/mock/mock_cb_lib.c and speaks the
frozen wire protocol from Python (playing the proxy).  Covers simple/multi-arg
callbacks, the string-returning callback, worker-thread callbacks, 10k
high-frequency callbacks, a nested REQUEST while the server waits for
CALLBACK_RESULT, and CALLBACK_RELEASE.
"""

from __future__ import annotations

import os
import pathlib
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cb_proto as P  # noqa: E402

FN_MSG = 0xD12A9E2E   # browser_engine_media_set_msg_callback
FN_BUF = 0x60D79F96   # browser_engine_media_set_buf_callback
FN_UPDATE = 0xA9244DB4  # browser_engine_media_set_update_callback
FN_SET_CONFIG = 0x40811080


def expect_callback(msg, token, proto, args):
    assert msg is not None, "connection closed before CALLBACK"
    assert msg["type"] == P.MSG_CALLBACK, msg
    got_token, got_proto, got_args = P.parse_callback(msg)
    got_args = [{k: v for k, v in a.items() if k != "flags"} for a in got_args]
    assert got_token == token, (got_token, token)
    assert got_proto == proto, (hex(got_proto), hex(proto))
    assert msg["fn_id"] == (token & 0xFFFFFFFF), hex(msg["fn_id"])
    assert got_args == args, (got_args, args)
    return msg


def expect_response(msg, status, kind, value):
    assert msg is not None, "connection closed before RESPONSE"
    assert msg["type"] == P.MSG_RESPONSE, msg
    st, ret = P.parse_response(msg)
    assert st == status, st
    assert ret["kind"] == kind, ret
    if kind != "void":
        assert ret["v"] == value, ret
    return msg


def main() -> int:
    root = pathlib.Path(os.environ.get("BE_ROOT", pathlib.Path(__file__).resolve().parents[3]))
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP", "/tmp/opencode/be-T04-server"))
    tmp.mkdir(parents=True, exist_ok=True)
    exe = P.compile_server(root, tmp / "build")
    lib = P.compile_mock_lib(root, tmp / "build")
    sock = tmp / "server.sock"
    proc = P.start_server(exe, sock, lib)
    try:
        with P.FakeProxy(sock) as p:
            # 1. simple / multi-argument callback
            t1 = 0x1111222233334444
            p.request(1, FN_MSG, [{"kind": "i32", "v": 5},
                                  {"kind": "u64", "v": t1}])
            expect_callback(p.recv(), t1, P.PROTO_MSG,
                            [{"kind": "i32", "v": 5},
                             {"kind": "i32", "v": 42},
                             {"kind": "i32", "v": 7},
                             {"kind": "i32", "v": -1},
                             {"kind": "string", "v": b"msg:hello"}])
            expect_response(p.recv(), 0, "u32", 0)
            print("PASS server simple/multi-arg callback")

            # 2. string-returning callback
            t2 = 0xAAAABBBBCCCCDDDD
            p.request(2, FN_BUF, [{"kind": "i32", "v": 7},
                                  {"kind": "u64", "v": t2}])
            cb = expect_callback(p.recv(), t2, P.PROTO_BUF,
                                 [{"kind": "i32", "v": 7},
                                  {"kind": "u32", "v": 2},
                                  {"kind": "i32", "v": 3}])
            assert cb["flags"] & P.FLAG_CALLBACK_RESULT_WANTED, cb["flags"]
            p.callback_result(cb["request_id"], t2, {"kind": "string", "v": "buf-ok"})
            expect_response(p.recv(), 0, "u32", 0x600D)
            print("PASS server string-return callback")

            # 3. nested REQUEST while the server waits for CALLBACK_RESULT
            t3 = 0x1234123412341234
            p.request(3, FN_BUF, [{"kind": "i32", "v": 7},
                                  {"kind": "u64", "v": t3}])
            cb = expect_callback(p.recv(), t3, P.PROTO_BUF,
                                 [{"kind": "i32", "v": 7},
                                  {"kind": "u32", "v": 2},
                                  {"kind": "i32", "v": 3}])
            p.request(4, FN_SET_CONFIG, [{"kind": "u32", "v": 1},
                                         {"kind": "string", "v": "nested"}])
            nested = p.recv()
            assert nested["request_id"] == 4, nested
            expect_response(nested, 0, "u32", 0)
            p.callback_result(cb["request_id"], t3, {"kind": "string", "v": "buf-ok"})
            expect_response(p.recv(), 0, "u32", 0x600D)
            print("PASS server nested REQUEST while awaiting CALLBACK_RESULT")

            # 4. worker-thread callback
            t4 = 0x5555666677778888
            p.request(5, FN_UPDATE, [{"kind": "i32", "v": 1},
                                     {"kind": "u64", "v": t4}])
            expect_callback(p.recv(), t4, P.PROTO_UPDATE,
                            [{"kind": "i32", "v": 55},
                             {"kind": "u32", "v": 9},
                             {"kind": "i32", "v": 8},
                             {"kind": "i32", "v": 7}])
            expect_response(p.recv(), 0, "u32", 0)
            print("PASS server worker-thread callback")

            # 5. multiple callbacks from one request, including bool args
            toks = [0x7000000000000001 + i for i in range(5)]
            p.request(55, 0x97775387, [
                {"kind": "bool", "v": True},
                {"kind": "u64", "v": toks[0]},
                {"kind": "u64", "v": toks[1]},
                {"kind": "u64", "v": toks[2]},
                {"kind": "u64", "v": toks[3]},
                {"kind": "u64", "v": toks[4]},
            ])
            seen = {}
            for _ in range(5):
                msg = p.recv()
                tk, proto, args = P.parse_callback(msg)
                args = [{k: v for k, v in a.items() if k != "flags"} for a in args]
                seen[tk] = (proto, args)
            assert set(seen) == set(toks), seen
            assert seen[toks[0]] == (0xB2A2B017, [{"kind": "string", "v": b"task-start"}])
            assert seen[toks[1]] == (0x15F9825C, [{"kind": "string", "v": b"progress-42"}])
            assert seen[toks[2]] == (0xB04C14A6, [{"kind": "string", "v": b"task-end"}])
            assert seen[toks[3]] == (0xD0132584, [{"kind": "i32", "v": 5}])
            assert seen[toks[4]] == (0x7ADC0FB8,
                                     [{"kind": "string", "v": b"task-error"},
                                      {"kind": "bool", "v": True},
                                      {"kind": "i32", "v": -3}])
            expect_response(p.recv(), 0, "u32", 0)
            print("PASS server multi-callback + bool args")

            # 6. 10k high-frequency callbacks
            t5 = 0x9999AAAABBBBCCCC
            p.request(6, FN_MSG, [{"kind": "i32", "v": -10000},
                                  {"kind": "u64", "v": t5}])
            t0 = time.time()
            for i in range(10000):
                msg = p.recv(60)
                tok, proto, args = P.parse_callback(msg)
                assert tok == t5 and proto == P.PROTO_MSG
                assert args[0]["v"] == (i & 0x7FFF), (i, args[0])
                assert args[4]["v"] == b"spam"
            expect_response(p.recv(), 0, "u32", 0)
            print(f"PASS server 10k callbacks ({time.time() - t0:.2f}s)")

            # 6. concurrent callback + RESPONSE writes (worker vs loop thread)
            for i in range(20):
                tok = 0xC0DE000000000000 + i
                rid = 100 + i
                p.request(rid, FN_MSG, [{"kind": "i32", "v": -4},
                                        {"kind": "u64", "v": tok}])
                got_cb = False
                got_resp = False
                for _ in range(2):
                    msg = p.recv(30)
                    if msg["type"] == P.MSG_CALLBACK:
                        gt, gp, ga = P.parse_callback(msg)
                        assert gt == tok and gp == P.PROTO_MSG, (gt, gp)
                        assert ga[0]["v"] == 11 and ga[4]["v"] == b"async-msg"
                        got_cb = True
                    elif msg["type"] == P.MSG_RESPONSE:
                        assert msg["request_id"] == rid, msg
                        st, ret = P.parse_response(msg)
                        assert st == 0 and ret["v"] == 0, (st, ret)
                        got_resp = True
                    else:
                        raise AssertionError(msg)
                assert got_cb and got_resp, (i, got_cb, got_resp)
            print("PASS server concurrent callback + RESPONSE writes (20x)")

            # 7. CALLBACK_RELEASE (fire-and-forget) keeps the connection alive
            p.fc.send(P.MSG_REQUEST, 7, P.FN_CALLBACK_RELEASE,
                      __import__("struct").pack("<Q", t5), P.FLAG_NO_REPLY)
            p.request(8, P.FN_PING, [])
            ping = p.recv()
            assert ping["type"] == P.MSG_RESPONSE and ping["request_id"] == 8, ping
            assert ping["payload"][:4] == b"\x00\x00\x00\x00", ping["payload"]
            print("PASS server CALLBACK_RELEASE + PING")
    finally:
        P.stop_process(proc)

    print("PASS server callbacks: 8 scenarios")
    return 0


if __name__ == "__main__":
    sys.exit(main())
