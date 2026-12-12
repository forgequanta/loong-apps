#!/usr/bin/env python3
"""T01: CALLBACK dispatch and the CALLBACK_RESULT exchange.

Three paths are covered:

* strong callbacks module (mock of T04): the reader invokes it and sends
  CALLBACK_RESULT with the returned string; the server sees token + status 0.
* reentrant nested call from inside the callback (reentrancy ALLOW): the reader
  thread pumps its own responses and must not deadlock.
* weak fallback (--runtime-only, no T04): be_callbacks_handle_message returns
  BE_ERR_CALLBACK, the reader reports an ERROR upstream and the outer request
  still completes.  Nothing crashes and nothing hangs.
"""

from __future__ import annotations

import sys
import pathlib

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import fake_server as F  # noqa: E402

TOKEN = 0x1122334455667788
NESTED_TOKEN = 0xABCDEF0123456789


def case_strong(tmp):
    sock = str(tmp / "sock-cb")
    h = F.build_harness(mock_callbacks=True)
    with F.FakeServer(sock) as srv:
        F.run_harness(h, ["callback", sock])
    assert len(srv.callback_results) == 1, srv.callback_results
    res = srv.callback_results[0]
    assert res["token"] == TOKEN, hex(res["token"])
    assert res["status"] == 0, res["status"]
    assert res["value"]["kind"] == "string", res["value"]
    # the mock echoes the callback's first string argument back as the result
    assert res["value"]["v"] == b"cb", res["value"]
    assert not srv.errors, srv.errors


def case_nested(tmp):
    sock = str(tmp / "sock-nested")
    h = F.build_harness(mock_callbacks=True)
    with F.FakeServer(sock) as srv:
        F.run_harness(h, ["nested", sock])
    fns = [r["fn_id"] for r in srv.requests]
    # outer FN_NESTED, the nested call made from inside the callback, then the
    # callback result arrives (no separate request): the nested request proves
    # the pump works without a second reader.
    assert fns == [F.FN_NESTED, F.FN_ECHO_U32], fns
    assert len(srv.callback_results) == 1, srv.callback_results
    assert srv.callback_results[0]["token"] == NESTED_TOKEN
    assert srv.callback_results[0]["status"] == 0
    assert not srv.errors, srv.errors


def case_weak(tmp):
    sock = str(tmp / "sock-weak-cb")
    h = F.build_harness(mock_callbacks=False)  # weak T01 fallback
    with F.FakeServer(sock) as srv:
        F.run_harness(h, ["weakcb", sock])
        assert not srv.callback_results, "weak fallback must not reply"
        assert len(srv.errors) == 1, srv.errors
        err = srv.errors[0]
        assert err["status"] == -1014, err  # BE_ERR_CALLBACK
        assert err["request_id"] != 0
    assert not srv.notes, srv.notes


def main() -> int:
    F.require_zig()
    tmp = F.test_tmp()
    case_strong(tmp)
    case_nested(tmp)
    case_weak(tmp)
    print("PASS callbacks: CALLBACK_RESULT, nested reentrancy, weak fallback")
    return 0


if __name__ == "__main__":
    sys.exit(main())
