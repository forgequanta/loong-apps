#!/usr/bin/env python3
"""T01: f32/f64 bit-exactness (NaN/Inf/-0) and the 16 MiB message limit.

* every IEEE-754 bit pattern survives the round trip unchanged
* a request whose payload would exceed BE_MAX_MESSAGE is rejected locally with
  BE_ERR_MSG_TOO_LARGE and the connection is left untouched
* a legal 8 MiB return value travels intact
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
        F.run_harness(harness, ["floats", sock])
        F.run_harness(harness, ["maxsize", sock])

    # f32/f64 requests carry the raw bit patterns as u32/u64
    f32 = [r["args"][0]["v"] for r in srv.requests if r["fn_id"] == F.FN_F32_BITS]
    assert f32 == [0x00000000, 0x80000000, 0x7F800000, 0xFF800000,
                   0x7FC00001, 0x3F800000], [hex(v) for v in f32]
    f64 = [r["args"][0]["v"] for r in srv.requests if r["fn_id"] == F.FN_F64_BITS]
    assert f64 == [0x0000000000000000, 0x8000000000000000, 0x7FF0000000000000,
                   0xFFF0000000000000, 0x7FF8000000000001,
                   0x3FF0000000000000], [hex(v) for v in f64]

    # the oversized request was rejected before it reached the server
    mixed = [r for r in srv.requests if r["fn_id"] == F.FN_MIXED]
    assert not mixed, f"oversized request was sent: {mixed}"

    # the 8 MiB return was requested and delivered
    big = [r for r in srv.requests if r["fn_id"] == F.FN_BIG_STR]
    assert len(big) == 1 and big[0]["args"][0]["v"] == 8 * 1024 * 1024, big

    assert not srv.errors, srv.errors
    print("PASS values: float bit patterns exact, 8 MiB OK, "
          ">16 MiB request rejected locally")
    return 0


if __name__ == "__main__":
    sys.exit(main())
