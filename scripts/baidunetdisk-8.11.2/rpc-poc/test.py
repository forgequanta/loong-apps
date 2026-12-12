#!/usr/bin/env python3
"""Smoke test for the libbrowserengine RPC PoC.

Starts the x86_64 server (through binfmt/LATX), then calls the loong64
proxy library with ctypes and prints the returned values.
"""
import ctypes
import os
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(HERE, "build", "be-server")
PROXY = os.path.join(HERE, "build", "libbrowserengine-proxy.so")
SOCK = "/tmp/be-poc.sock"


def main():
    if not os.path.exists(SERVER) or not os.path.exists(PROXY):
        sys.exit("run ./build.sh first")

    try:
        os.unlink(SOCK)
    except FileNotFoundError:
        pass

    app_dir = os.environ.get("BE_APP_DIR")
    if not app_dir:
        sys.exit("set BE_APP_DIR to the installed app directory "
                 "(e.g. BE_APP_DIR=/path/to/baidunetdisk)")

    home = tempfile.mkdtemp(prefix="be-poc-home-")
    env = os.environ.copy()
    env["HOME"] = home
    env["XDG_CONFIG_HOME"] = os.path.join(home, ".config")
    env["XDG_CACHE_HOME"] = os.path.join(home, ".cache")
    env["LD_LIBRARY_PATH"] = f"{app_dir}/x86_64:{app_dir}"
    env["BE_LIB_PATH"] = os.environ.get(
        "BE_LIB_PATH", os.path.join(app_dir, "libbrowserengine.so")
    )
    env.setdefault("DISPLAY", ":0")
    env["BE_PROXY_SOCK"] = SOCK
    os.environ["BE_PROXY_SOCK"] = SOCK

    server = subprocess.Popen(
        [SERVER, SOCK],
        env=env,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.STDOUT,
    )
    try:
        for _ in range(100):
            if os.path.exists(SOCK):
                break
            if server.poll() is not None:
                sys.exit(f"server exited early: {server.returncode}")
            time.sleep(0.1)
        else:
            sys.exit("server did not create socket")

        lib = ctypes.CDLL(PROXY)
        lib.browser_engine_get_version.restype = ctypes.c_char_p
        lib.browser_engine_get_param_by_id.argtypes = [
            ctypes.c_int32,
            ctypes.POINTER(ctypes.c_int32),
        ]
        lib.browser_engine_get_param_by_id.restype = ctypes.c_void_p

        libc = ctypes.CDLL(None)
        libc.free.argtypes = [ctypes.c_void_p]

        print("version:", lib.browser_engine_get_version().decode())

        for param_id in (0, 2, 14):
            out = ctypes.c_int32(0)
            ptr = lib.browser_engine_get_param_by_id(
                param_id, ctypes.byref(out)
            )
            value = ctypes.string_at(ptr).decode() if ptr else None
            print(f"param[{param_id}]: out={out.value} value={value!r}")
            if ptr:
                libc.free(ptr)
    finally:
        server.terminate()
        try:
            server.wait(timeout=5)
        except subprocess.TimeoutExpired:
            server.kill()
        try:
            os.unlink(SOCK)
        except FileNotFoundError:
            pass


if __name__ == "__main__":
    main()
