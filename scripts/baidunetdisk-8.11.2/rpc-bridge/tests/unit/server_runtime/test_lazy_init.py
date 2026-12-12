#!/usr/bin/env python3
"""T02: lazy global_init and client-callback ownership (integration build).

The runtime-only be-server cannot resolve client callback tokens (T04's
closures and T03's dispatch are not linked).  This test builds a private
integration binary from the same T02 runtime plus T04/T03/T06 sources
(read-only) into its own temp dir, then verifies:

  1. first request == browser_engine_global_init  -> the mock library receives
     the *client's* callback pointers (FFI closures for the client tokens);
     the log/event callbacks fired during init arrive as CALLBACK frames with
     exactly those tokens and proto ids (no server pseudo-tokens).
  2. first request == get_param_by_id -> trampoline lazy init runs first (the
     log/event CALLBACKs carry BE_SERVER_TOKEN_LOG/EVENT), the call succeeds,
     and a later client global_init is answered without replacing callbacks
     (D01 warning logged).

Skipped (exit 77) if T03/T04/T06 sources are not present yet.
"""

from __future__ import annotations

import os
import pathlib
import json
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
MOCK_SRC = ROOT / "tests" / "mock" / "mock_t02_lib.c"
INT_SOURCES = [
    "server/main.c",
    "server/rpc_server.c",
    "server/library.c",
    "server/values.c",
    "server/callbacks.c",
    "server/ffi_closure.c",
    "server/adapters.c",
    "generated/server_dispatch.c",
]

LOG_TOKEN = 0x1111222233334444
EVENT_TOKEN = 0x5555666677778888
CMDLINE = "baidunetdisk|--no-sandbox|--type=renderer"


def build_int_server(tmp: pathlib.Path) -> pathlib.Path:
    missing = [s for s in INT_SOURCES if not (ROOT / s).exists()]
    if missing:
        print(f"SKIP: integration sources missing: {missing}")
        raise SystemExit(77)
    out = tmp / "be-server-int"
    cmd = [
        "zig", "cc",
        "-target", "x86_64-linux-gnu.2.28",
        "-std=c11", "-O1", "-g", "-Wall", "-Wextra",
        "-Wno-unused-parameter", "-no-pie",
        "-I", str(ROOT), "-DBE_SERVER",
        "-Wl,-rpath,$ORIGIN", "-Wl,-rpath,$ORIGIN/x86_64",
    ]
    cmd += [str(ROOT / s) for s in INT_SOURCES]
    cmd += ["-pthread", "-ldl", "-o", str(out)]
    subprocess.run(cmd, check=True)
    return out


def build_mock(tmp: pathlib.Path) -> pathlib.Path:
    out = tmp / "libmock_t02.so"
    subprocess.run(
        [
            "zig", "cc", "-target", "x86_64-linux-gnu.2.28", "-shared",
            "-fPIC", "-O2", str(MOCK_SRC), "-o", str(out),
        ],
        check=True,
    )
    return out


def start(server, tmp, mock, name, auto_init=False):
    sock = tmp / "run" / f"{name}.sock"
    trace = tmp / "run" / f"{name}.trace.jsonl"
    env = {
        **W.tmp_home(tmp),
        "BE_LIB_PATH": str(mock),
        "BE_SERVER_TEST_DISPATCH": "1",
        "BE_CLIENT_CMDLINE": CMDLINE,
        "BE_TRACE_FILE": str(trace),
        "DISPLAY": os.environ.get("DISPLAY", ":0"),
    }
    if auto_init:
        env["BE_SERVER_AUTO_INIT"] = "1"
    sp = W.ServerProcess(server, sock, env_extra=env)
    sp.wait_ready()
    return sp, sock, trace


def server_c_lines(path, fn_id):
    if not path.exists():
        return []
    out = []
    for raw in path.read_text(errors="replace").splitlines():
        if not raw.strip():
            continue
        try:
            line = json.loads(raw)
        except ValueError:
            continue
        if line.get("layer") == "server-c" and line.get("fn_id") == fn_id:
            out.append(line)
    return out


def find_cb(callbacks, token):
    for cb in callbacks:
        if cb["token"] == token:
            return cb
    return None


def main() -> int:
    tmp_env = os.environ.get("BE_TEST_TMP")
    if tmp_env:
        tmp = pathlib.Path(tmp_env)
    else:
        import tempfile

        tmp = pathlib.Path(tempfile.mkdtemp(prefix="t02-lazy-", dir="/tmp/opencode"))
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / "run").mkdir(exist_ok=True)

    server = build_int_server(tmp)
    mock = build_mock(tmp)

    # ---- case 1: first call is the client's global_init ------------------
    sp, sock, trace = start(server, tmp, mock, "client-cb")
    try:
        c = W.Client(sock)
        # Third argument is a JSON blob, not a cmdline: the lazy path must
        # substitute BE_CLIENT_CMDLINE (forwarded as exe|arg...) instead.
        st, ret, ino, cbs, _msg = c.request_collect(
            W.FN_GLOBAL_INIT,
            [W.enc_u64(LOG_TOKEN), W.enc_u64(EVENT_TOKEN), W.enc_string("{}")],
        )
        assert st == 0 and ret.kind == W.U32 and ret.value == 0, (
            f"client global_init returned {st}/{ret}\n{sp.log_text()}"
        )
        log_cb = find_cb(cbs, LOG_TOKEN)
        event_cb = find_cb(cbs, EVENT_TOKEN)
        assert log_cb is not None, (
            f"client log token never reached the client; callbacks={cbs}\n"
            f"{sp.log_text()}"
        )
        assert log_cb["proto_id"] == W.PROTO_INTERNAL_LOG, log_cb
        assert len(log_cb["args"]) == 2, log_cb
        assert log_cb["args"][0].value == 1, log_cb
        assert log_cb["args"][1].value == b"mock global_init", log_cb
        assert event_cb is not None, (
            f"client event token never reached the client; callbacks={cbs}\n"
            f"{sp.log_text()}"
        )
        assert event_cb["proto_id"] == W.PROTO_COMMON_EVENT, event_cb
        assert [a.value for a in event_cb["args"][:1]] == [58], event_cb
        assert event_cb["args"][1].value == b'{"status":"0","text":"mock"}', event_cb
        assert event_cb["args"][2].value == 37, event_cb

        text = sp.log_text()
        assert "callbacks: client=2 trampoline=0" in text, text
        assert "source=client-callbacks" in text, text
        assert f"cmdline={CMDLINE} [from BE_CLIENT_CMDLINE]" in text, text

        # The library-received cmdline is BE_CLIENT_CMDLINE, not "{}".
        st, ret, _i, _cb, _m = c.request_collect(W.MOCK_GET_CMDLINE)
        assert st == 0 and ret.value == CMDLINE.encode(), (
            f"global_init got cmdline {ret.value!r}, expected {CMDLINE!r}"
        )
        assert "cannot be resolved to a closure" not in text, text
        assert "using the server trampoline" not in text, text

        # The single server-c line for the special-handler global_init still
        # carries the real symbol (T02 annotation) and is not overwritten.
        time.sleep(0.1)
        glines = server_c_lines(trace, W.FN_GLOBAL_INIT)
        assert glines, "no server-c line for global_init (client callbacks)"
        assert glines[-1].get("symbol") == "browser_engine_global_init", glines[-1]

        # library initialised exactly once; a later global_init is answered
        # without replacing the client callbacks.
        st, ret, _i, _cb, _m = c.request_collect(W.MOCK_INIT_COUNT)
        assert st == 0 and ret.value == 1, f"init count {st}/{ret}"
        st, ret, _i, cbs2, _m = c.request_collect(
            W.FN_GLOBAL_INIT,
            [W.enc_u64(0xAAAA), W.enc_u64(0xBBBB), W.enc_string(CMDLINE)],
        )
        assert st == 0 and ret.value == 0, f"second global_init {st}/{ret}"
        assert find_cb(cbs2, 0xAAAA) is None, "second global_init replaced callbacks"
        text = sp.log_text()
        assert text.count("browser_engine_global_init(") == 1, text
        assert "already initialised with client callbacks" in text, text
        c.close()
    finally:
        rc = sp.stop()
        assert rc == 0, f"client-callback server exit {rc}\n{sp.log_text()}"

    # ---- case 3: first call is pre-init-safe -> NO init at all ----------
    sp, sock, trace = start(server, tmp, mock, "preinit-safe")
    try:
        c = W.Client(sock)
        st, ret, ino, cbs, _msg = c.request_collect(
            W.FN_GET_PARAM_BY_ID, [W.enc_i32(0), W.enc_inout_i32(0)]
        )
        assert st == 0 and ret.kind == W.FREE_STR, (
            f"pre-init get_param_by_id: {st}/{ret}\n{sp.log_text()}"
        )
        assert ret.value == b"mock-param-0", ret
        assert len(ino) == 1 and ino[0].value == 100, ino
        assert not cbs, f"pre-init-safe call emitted callbacks: {cbs}"
        text = sp.log_text()
        assert "browser_engine_global_init(" not in text, (
            f"get_param_by_id triggered initialisation:\n{text}"
        )

        # Default mode: even a NON-whitelisted call (set_config) is served
        # without init; we only log it at BE_DEBUG.
        st, ret, _i, _cb, _m = c.request_collect(
            W.FN_SET_CONFIG, [W.enc_u32(0), W.enc_string("{}")]
        )
        assert st == 0 and ret.kind == W.U32 and ret.value == 0, (st, ret)
        assert "browser_engine_global_init(" not in sp.log_text(), (
            "default mode auto-initialised on set_config"
        )

        # The app's real global_init now arrives first: client callbacks win.
        st, ret, _i, cbs, _m = c.request_collect(
            W.FN_GLOBAL_INIT,
            [W.enc_u64(LOG_TOKEN), W.enc_u64(EVENT_TOKEN), W.enc_string("{}")],
        )
        assert st == 0 and ret.value == 0, f"global_init after preinit: {st}/{ret}"
        assert find_cb(cbs, LOG_TOKEN) is not None, cbs
        assert find_cb(cbs, EVENT_TOKEN) is not None, cbs
        text = sp.log_text()
        assert text.count("browser_engine_global_init(") == 1, text
        assert "source=client-callbacks" in text, text

        st, ret, _i, _cb, _m = c.request_collect(W.MOCK_INIT_COUNT)
        assert ret.value == 1, f"init count after preinit-safe first call {ret.value}"
        st, ret, ino, _cb, _m = c.request_collect(
            W.FN_GET_PARAM_BY_ID, [W.enc_i32(2), W.enc_inout_i32(0)]
        )
        assert st == 0 and ret.value == b"mock-param-2", (st, ret)
        c.close()
    finally:
        rc = sp.stop()
        assert rc == 0, f"preinit-safe server exit {rc}\n{sp.log_text()}"

    # ---- case 2: first call is NOT pre-init-safe -> trampoline init ----
    sp, sock, trace = start(server, tmp, mock, "lazy-tramp", auto_init=True)
    try:
        c = W.Client(sock)
        st, ret, _ino, cbs, _msg = c.request_collect(
            W.FN_SET_CONFIG, [W.enc_u32(0), W.enc_string("{}")]
        )
        assert st == 0 and ret.kind == W.U32 and ret.value == 0, (
            f"set_config first: {st}/{ret}\n{sp.log_text()}"
        )
        assert "browser_engine_global_init(" in sp.log_text(), (
            "set_config did not trigger the trampoline lazy init"
        )
        tokens = {cb["token"] for cb in cbs}
        assert W.TOKEN_LOG in tokens or W.TOKEN_EVENT in tokens, (
            f"trampoline init callbacks did not reach the client: {cbs}\n"
            f"{sp.log_text()}"
        )
        assert LOG_TOKEN not in tokens and EVENT_TOKEN not in tokens, cbs
        log_cb = find_cb(cbs, W.TOKEN_LOG)
        if log_cb is not None:
            assert log_cb["proto_id"] == W.PROTO_INTERNAL_LOG, log_cb

        text = sp.log_text()
        assert "callbacks: client=0 trampoline=2" in text, text
        assert "source=trampolines" in text, text

        st, ret, _i, _cb, _m = c.request_collect(W.MOCK_INIT_COUNT)
        assert ret.value == 1, f"trampoline init count {ret.value}"

        # get_param now works normally (it is pre-init-safe, and the library is
        # already initialised, so the response must be unchanged).
        st, ret, ino, _cb, _m = c.request_collect(
            W.FN_GET_PARAM_BY_ID, [W.enc_i32(0), W.enc_inout_i32(0)]
        )
        assert st == 0 and ret.value == b"mock-param-0", (st, ret)
        assert len(ino) == 1 and ino[0].value == 100, ino

        # T03's generated dispatcher annotated symbol/lib_status; be_lib_call
        # must not clobber it before the single server-c line is emitted.
        time.sleep(0.1)
        plines = server_c_lines(trace, W.FN_GET_PARAM_BY_ID)
        assert plines, "no server-c line for get_param_by_id"
        assert plines[-1].get("symbol") == "browser_engine_get_param_by_id", plines[-1]
        assert plines[-1].get("lib_status") == 0, plines[-1]

        # later global_init cannot replace the trampolines -> recorded status,
        # explicit D01 warning, library not re-entered.
        st, ret, _i, cbs2, _m = c.request_collect(
            W.FN_GLOBAL_INIT,
            [W.enc_u64(LOG_TOKEN), W.enc_u64(EVENT_TOKEN), W.enc_string(CMDLINE)],
        )
        assert st == 0 and ret.value == 0, f"post-trampoline global_init {st}/{ret}"
        assert find_cb(cbs2, LOG_TOKEN) is None, "callbacks were replaced after tramp init"
        st, ret, _i, _cb, _m = c.request_collect(W.MOCK_INIT_COUNT)
        assert ret.value == 1, f"library re-initialised: count={ret.value}"
        text = sp.log_text()
        assert "cannot replace the registered callbacks" in text, text
        assert text.count("browser_engine_global_init(") == 1, text
        c.close()
    finally:
        rc = sp.stop()
        assert rc == 0, f"trampoline server exit {rc}\n{sp.log_text()}"

    print("ok: lazy init (client callbacks win / trampoline fallback + D01)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
