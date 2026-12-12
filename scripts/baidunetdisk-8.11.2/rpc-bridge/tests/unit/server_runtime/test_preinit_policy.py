#!/usr/bin/env python3
"""T02: pre-init-safe whitelist policy.

The real app's first engine call is get_param_by_id.  It (and get_version,
get_cmdline, encrypt, decrypt) must be served WITHOUT global_init so the
library's later/real global_init can still install the app's JS callbacks.

Covers:
  - get_version first -> no init; a non-whitelisted call then lazy-inits;
  - set_config first -> trampoline init before dispatch;
  - BE_PREINIT_SAFE=<name> extends the whitelist;
  - BE_PREINIT_SAFE=!<name> replaces it (so the same call now initialises);
  - BE_DEBUG logs "fn=<name>: pre-init-safe, serving without init".
"""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
MOCK_SRC = ROOT / "tests" / "mock" / "mock_t02_lib.c"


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


def start(server, tmp, mock, name, extra=None):
    sock = tmp / "run" / f"{name}.sock"
    env = {
        **W.tmp_home(tmp),
        "BE_LIB_PATH": str(mock),
        "BE_SERVER_TEST_DISPATCH": "1",
        "BE_SERVER_AUTO_INIT": "1",
        "BE_CLIENT_CMDLINE": "baidunetdisk|--no-sandbox",
        "DISPLAY": os.environ.get("DISPLAY", ":0"),
    }
    if extra:
        env.update(extra)
    sp = W.ServerProcess(server, sock, env_extra=env)
    sp.wait_ready()
    return sp, sock


def initialized(sp) -> bool:
    return "browser_engine_global_init(" in sp.log_text()


def main() -> int:
    try:
        server = W.ensure_server()
    except Exception as exc:  # noqa: BLE001
        print(f"cannot build server: {exc}")
        return 1
    tmp_env = os.environ.get("BE_TEST_TMP")
    if tmp_env:
        tmp = pathlib.Path(tmp_env)
    else:
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="t02-preinit-", dir="/tmp/opencode"))
    tmp.mkdir(parents=True, exist_ok=True)
    (tmp / "run").mkdir(exist_ok=True)
    mock = build_mock(tmp)

    # A. get_version first: no init; then a non-whitelisted call inits.
    sp, sock = start(server, tmp, mock, "version", {"BE_DEBUG": "1"})
    try:
        c = W.Client(sock)
        st, ret, _i, _m = c.request(W.FN_GET_VERSION)
        assert st == 0 and ret.value == b"mock-1.0.0", (st, ret)
        assert not initialized(sp), "get_version triggered global_init"
        assert "pre-init-safe, serving without init" in sp.log_text(), (
            sp.log_text()
        )
        st, ret, _i, _m = c.request(
            W.FN_SET_CONFIG, [W.enc_u32(0), W.enc_string("{}")]
        )
        assert st == 0 and ret.value == 0, (st, ret)
        assert initialized(sp), "set_config did not lazy-init"
        assert "callbacks: client=0 trampoline=2" in sp.log_text()
        st, ret, _i, _m = c.request(W.MOCK_INIT_COUNT)
        assert ret.value == 1, f"init count {ret.value}"
        c.close()
    finally:
        assert sp.stop() == 0, sp.log_text()

    # B. set_config first: non-whitelisted -> trampoline init before dispatch.
    sp, sock = start(server, tmp, mock, "setconfig")
    try:
        c = W.Client(sock)
        st, ret, _i, _m = c.request(
            W.FN_SET_CONFIG, [W.enc_u32(0), W.enc_string("{}")]
        )
        assert st == 0 and ret.value == 0, (st, ret)
        text = sp.log_text()
        assert "browser_engine_global_init(" in text, "set_config did not init"
        assert "callbacks: client=0 trampoline=2" in text, text
        st, ret, _i, _m = c.request(W.MOCK_INIT_COUNT)
        assert ret.value == 1, f"init count {ret.value}"
        c.close()
    finally:
        assert sp.stop() == 0, sp.log_text()

    # C. BE_PREINIT_SAFE extends: mock_add is now served without init.
    sp, sock = start(server, tmp, mock, "extend", {"BE_PREINIT_SAFE": "mock_add"})
    try:
        c = W.Client(sock)
        st, ret, _i, _m = c.request(W.MOCK_ADD, [W.enc_u32(2), W.enc_u32(3)])
        assert st == 0 and ret.value == 5, (st, ret)
        assert not initialized(sp), "BE_PREINIT_SAFE extension was ignored"
        st, ret, _i, _m = c.request(
            W.FN_SET_CONFIG, [W.enc_u32(0), W.enc_string("{}")]
        )
        assert st == 0 and initialized(sp)
        st, ret, _i, _m = c.request(W.MOCK_INIT_COUNT)
        assert ret.value == 1
        c.close()
    finally:
        assert sp.stop() == 0, sp.log_text()

    # D. BE_PREINIT_SAFE=!... replaces the built-in list: mock_add now inits.
    sp, sock = start(server, tmp, mock, "override", {"BE_PREINIT_SAFE": "!mock_echo"})
    try:
        c = W.Client(sock)
        st, ret, _i, _m = c.request(W.MOCK_ADD, [W.enc_u32(2), W.enc_u32(3)])
        assert st == 0 and ret.value == 5, (st, ret)
        assert initialized(sp), "override did not remove the built-in whitelist"
        st, ret, _i, _m = c.request(W.MOCK_INIT_COUNT)
        assert ret.value == 1
        c.close()
    finally:
        assert sp.stop() == 0, sp.log_text()

    print("ok: pre-init-safe whitelist (get_version/set_config/extend/override)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
