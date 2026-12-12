#!/usr/bin/env python3
"""T02: library-path safety tests.

1. A loongarch64 .so passed as BE_LIB_PATH must be refused with a message
   that names the proxy-recursion risk (before dlopen, no crash).
2. A missing library must produce a clear error and no socket.
3. Default discovery never falls back to libbrowserengine.so (the loong64
   proxy); it looks for libbrowserengine-x86_64.so only.
"""

from __future__ import annotations

import os
import pathlib
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()


def run_expect_failure(server, tmp, sock, env_extra, needles):
    env = os.environ.copy()
    env.update(W.tmp_home(tmp))
    env.update({k: str(v) for k, v in env_extra.items()})
    log = tmp / "guard.log"
    with open(log, "wb") as fp:
        proc = subprocess.run(
            [str(server), "--socket", str(sock)],
            env=env,
            stdout=fp,
            stderr=subprocess.STDOUT,
            timeout=120,
        )
    text = log.read_text(errors="replace")
    assert proc.returncode != 0, f"server unexpectedly succeeded:\n{text}"
    assert not sock.exists(), f"server created {sock} despite a bad library:\n{text}"
    for needle in needles:
        assert needle in text, f"log does not contain {needle!r}:\n{text}"
    return text


def main() -> int:
    try:
        server = W.ensure_server()
    except Exception as exc:  # noqa: BLE001
        print(f"cannot build server: {exc}")
        return 1

    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP") or "/tmp/opencode")
    tmp.mkdir(parents=True, exist_ok=True)
    sock = tmp / "run" / "be.sock"

    # 1. wrong architecture
    la_src = tmp / "loong_proxy.c"
    la_so = tmp / "libbrowserengine.so"  # the name the proxy has in the app
    la_src.write_text(
        "void browser_engine_get_version(void){}\n"
        "void browser_engine_global_init(void){}\n"
        "void browser_engine_get_param_by_id(void){}\n"
    )
    subprocess.run(
        [
            "zig",
            "cc",
            "-target",
            "loongarch64-linux-gnu",
            "-shared",
            "-fPIC",
            str(la_src),
            "-o",
            str(la_so),
        ],
        check=True,
    )
    text = run_expect_failure(
        server,
        tmp,
        sock,
        {"BE_LIB_PATH": str(la_so), "BE_TASK": "T02"},
        ["not an x86-64 ELF", "loong64 proxy"],
    )
    assert "machine=" in text, text

    # 2. missing library
    run_expect_failure(
        server,
        tmp,
        sock,
        {"BE_LIB_PATH": str(tmp / "does-not-exist.so"), "BE_TASK": "T02"},
        ["cannot open", "does-not-exist.so"],
    )

    # 3. default discovery skips libbrowserengine.so (proxy) entirely
    app = tmp / "app"
    app.mkdir()
    (app / "libbrowserengine.so").write_bytes(la_so.read_bytes())
    run_expect_failure(
        server,
        tmp,
        sock,
        {"BE_APP_DIR": str(app), "BE_LIB_PATH": ""},
        ["libbrowserengine-x86_64.so"],
    )

    print("ok: library guards (wrong arch, missing file, no proxy fallback)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
