#!/usr/bin/env python3
"""T04: real koffi JS-callback validation.

Loads the built loong64 proxy .so through the koffi version shipped with the
app and runs a real x86_64 be-server with tests/mock/mock_cb_lib.c:

  JS callback -> proxy token -> REQUEST -> server libffi closure
              -> library worker thread -> CALLBACK -> pump -> JS
  plus a synchronous JS->library call from inside the callback and the
  string-returning browserEnginePlayerBufCallback.

Threading evidence: the proxy auto-promotes to MAIN when libuv symbols are
visible (Node/Electron).  We run once with that default and once with
BE_CB_THREAD_MODE=inline, and record the mode each run reports.  MAIN drives
the queue from a uv_async callback on the JS loop thread; INLINE must still
work for comparison.
"""

from __future__ import annotations

import os
import pathlib
import shutil
import subprocess
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import cb_proto as P  # noqa: E402

_CACHE = pathlib.Path(os.environ.get("XDG_CACHE_HOME", pathlib.Path.home() / ".cache"))
KOFFI_JS = pathlib.Path(
    os.environ.get("KOFFI_JS_DIR",
                   _CACHE / "baidunetdisk-rpc" / "app-asar" / "node_modules" / "koffi"))
KOFFI_NODE = pathlib.Path(
    os.environ.get(
        "KOFFI_NODE",
        str(pathlib.Path(__file__).resolve().parents[3] /
            "native-addons/build/resources/app.asar.unpacked/node_modules/koffi/"
            "build/koffi/linux_loong64/koffi.node")))
ELECTRON = pathlib.Path(
    os.environ.get("BE_ELECTRON",
                   _CACHE / "baidunetdisk-rpc" / "electron" / "electron"))


def prepare_koffi(tmp: pathlib.Path) -> pathlib.Path:
    """koffi's index.js looks for <parent>/koffi/build/..., so keep the name."""
    vendor = tmp / "koffi-vendor"
    pkg = vendor / "koffi"
    if pkg.exists():
        shutil.rmtree(pkg)
    shutil.copytree(KOFFI_JS, pkg)
    dest = pkg / "build/koffi/linux_loong64"
    dest.mkdir(parents=True, exist_ok=True)
    shutil.copy(KOFFI_NODE, dest / "koffi.node")
    return pkg


def main() -> int:
    if not KOFFI_JS.is_dir() or not KOFFI_NODE.is_file():
        print(f"SKIP koffi assets missing ({KOFFI_JS}, {KOFFI_NODE})")
        return 77
    root = pathlib.Path(os.environ.get("BE_ROOT", pathlib.Path(__file__).resolve().parents[3]))
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP", "/tmp/opencode/be-T04-koffi"))
    tmp.mkdir(parents=True, exist_ok=True)
    pkg = prepare_koffi(tmp)
    so = P.compile_proxy_so(root, tmp / "build")
    exe = P.compile_server(root, tmp / "build")
    lib = P.compile_mock_lib(root, tmp / "build")
    script = pathlib.Path(__file__).resolve().parent / "koffi_validate.js"

    if ELECTRON.is_file():
        runner_name, runner = "electron-node", [str(ELECTRON)]
    else:
        node = shutil.which("node")
        assert node, "neither Electron nor node found"
        runner_name, runner = "node", [node]

    def run_case(name: str, mode: str | None):
        sock = tmp / f"koffi-{name}.sock"
        env = dict(os.environ)
        env.update({
            "KOFFI_DIR": str(pkg),
            "PROXY_SO": str(so),
            "BE_PROXY_SOCK": str(sock),
        })
        env.pop("BE_TRACE", None)
        env.pop("BE_TRACE_FILE", None)
        if runner_name.startswith("electron"):
            env["ELECTRON_RUN_AS_NODE"] = "1"
        if mode:
            env["BE_CB_THREAD_MODE"] = mode
        else:
            env.pop("BE_CB_THREAD_MODE", None)
        proc = P.start_server(exe, sock, lib)
        try:
            p = subprocess.run(runner + [str(script)], env=env,
                               capture_output=True, text=True, timeout=60)
        finally:
            P.stop_process(proc)
        out = p.stdout.strip()
        if out:
            print(out)
        assert p.returncode == 0, f"{name}: rc={p.returncode}\n{p.stderr[-1500:]}"
        assert "KOFFI_RESULT" in out, out
        reported = None
        for line in out.splitlines():
            if line.startswith("KOFFI_MODE "):
                reported = int(line.split()[1])
        assert reported is not None, out
        return reported

    default_mode = run_case("default", None)
    inline_mode = run_case("inline", "inline")
    assert inline_mode == 0, inline_mode
    # Inside Node/Electron libuv is exported, so the auto default must be MAIN.
    assert default_mode == 1, f"expected uv-driven MAIN, got {default_mode}"
    print(f"PASS koffi JS callbacks (runner={runner_name}, "
          f"default_mode={default_mode} MAIN via uv_async, inline_mode={inline_mode})")
    print("PASS koffi validation: JS callback, worker callback, string result, reentrancy")
    return 0


if __name__ == "__main__":
    sys.exit(main())
