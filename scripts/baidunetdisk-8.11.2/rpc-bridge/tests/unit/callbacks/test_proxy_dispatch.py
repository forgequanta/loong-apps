#!/usr/bin/env python3
"""T04: proxy dispatch of CALLBACK frames through the production runtime.

Modes: multi-arg callback, string-returning callback, 10k high-frequency,
worker-thread callback, synchronous reentrancy, MAIN-thread queue + pump,
unknown token and decode-failure error paths.
"""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cb_proto as P  # noqa: E402

MODES = ["dispatch", "string", "10k", "worker", "reentrant", "main",
         "policy-error", "policy-queue", "unknown", "decode"]


def main() -> int:
    root = pathlib.Path(os.environ.get("BE_ROOT", pathlib.Path(__file__).resolve().parents[3]))
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP", "/tmp/opencode/be-T04-dispatch"))
    tmp.mkdir(parents=True, exist_ok=True)
    harness = P.compile_proxy_harness(root, tmp / "build")

    for mode in MODES:
        sock = tmp / f"sock-{mode}"
        fake_mode = "reentrant_error" if mode.startswith("policy-") else mode
        with P.FakeServer(sock, fake_mode) as srv:
            t0 = time.time()
            proc = subprocess.run([str(harness), mode, str(sock)],
                                  capture_output=True, text=True, timeout=90)
            elapsed = time.time() - t0
        sys.stdout.write(proc.stdout)
        if proc.stderr:
            sys.stderr.write(proc.stderr)
        assert proc.returncode == 0, f"{mode}: harness rc={proc.returncode}"
        assert f"{mode} ok=1" in proc.stdout, f"{mode}: {proc.stdout}"
        if mode in ("dispatch", "string", "10k", "worker", "reentrant", "main",
                    "policy-error", "policy-queue"):
            assert not srv.errors, f"{mode}: fake server errors {srv.errors}"
        if mode == "dispatch":
            assert srv.callbacks == 1, srv.callbacks
        if mode.startswith("policy-"):
            assert srv.callbacks == 1, srv.callbacks
        if mode == "string":
            assert len(srv.buf_results) == 1, srv.buf_results
            _token, status, value = srv.buf_results[0]
            assert status == 0, status
            assert value["kind"] == "string" and value["v"] == b"buf-ok", value
        if mode == "10k":
            assert srv.callbacks == 10000, srv.callbacks
        if mode == "reentrant":
            assert len(srv.requests) >= 2, [r["fn_id"] for r in srv.requests]
        if mode == "unknown":
            assert srv.callbacks == 1, srv.callbacks
            assert not srv.errors, srv.errors
        if mode == "decode":
            assert srv.callbacks == 1, srv.callbacks
            errs = [e for e in srv.errors if isinstance(e, dict)]
            assert len(errs) == 1, srv.errors
            assert errs[0]["type"] == P.MSG_ERROR, errs[0]
        print(f"PASS mode {mode} ({elapsed:.2f}s)")

    print("PASS proxy callback dispatch: 10 modes")
    return 0


if __name__ == "__main__":
    sys.exit(main())
