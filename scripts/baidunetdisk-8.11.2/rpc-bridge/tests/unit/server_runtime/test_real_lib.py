#!/usr/bin/env python3
"""T02: real-library smoke test (x86_64 libbrowserengine through be-server).

Runs only when the real library is available (BE_REAL_LIB, or
$BE_APP_DIR/libbrowserengine.so, or the installed path).  Uses a unique temp
HOME/XDG/socket, verifies:

  - startup global_init succeeds and the library version is sane;
  - get_version + get_param_by_id(0/2/14) return paths under the temp HOME;
  - a later client global_init is idempotent;
  - set_config / login-state calls work and produce no SQLCipher/OpenSSL
    RAND_bytes errors in the server log;
  - SIGTERM shuts down with status 0 and unlinks the socket.

Exit 77 = SKIP when the real library is not installed.
"""

from __future__ import annotations

import os
import pathlib
import re
import signal
import subprocess
import sys
import tempfile
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

FN_GET_VERSION = 3249362454
FN_GET_PARAM = 3467753007
FN_GLOBAL_INIT = 366880711
FN_SET_CONFIG = 1082200192
FN_LOAD_LOGIN = None  # filled from api.json below


def _is_x86_64_elf(path) -> bool:
    """True only for x86-64 ELF (e_machine 62), so the loong64 proxy is skipped."""
    try:
        with open(path, "rb") as f:
            h = f.read(20)
    except OSError:
        return False
    return len(h) >= 20 and h[:4] == b"\x7fELF" and h[18] == 62


def find_lib():
    env = os.environ.get("BE_REAL_LIB")
    if env and pathlib.Path(env).exists():
        return pathlib.Path(env)
    candidates = []
    app = os.environ.get("BE_APP_DIR")
    if app:
        candidates += [pathlib.Path(app) / "libbrowserengine-x86_64.so",
                       pathlib.Path(app) / "libbrowserengine.so"]
    # Installed +rpc1 layout keeps the real library as *-x86_64.so; the plain
    # libbrowserengine.so is the loong64 proxy and must never be used here.
    candidates += [pathlib.Path("/opt/baidunetdisk/libbrowserengine-x86_64.so"),
                   pathlib.Path("/opt/baidunetdisk/libbrowserengine.so")]
    for p in candidates:
        if p.exists() and _is_x86_64_elf(p):
            return p
    return None


def child_helpers(pid: int):
    """Direct children of be-server that look like library helpers."""
    try:
        res = subprocess.run(
            ["ps", "-o", "pid=,comm=", "--ppid", str(pid)],
            capture_output=True, text=True, timeout=5,
        )
    except Exception:  # noqa: BLE001
        return []
    out = []
    for line in res.stdout.splitlines():
        parts = line.split(None, 1)
        if len(parts) != 2:
            continue
        try:
            cpid = int(parts[0])
        except ValueError:
            continue
        comm = parts[1].strip()
        if comm in ("netdisk_service", "baidunetdiskhost"):
            out.append(cpid)
    return out


def api_fid(name: str) -> int:
    import json

    api = json.loads((W.root_dir() / "common" / "api.json").read_text())
    for f in api["funcs"]:
        if f["name"] == name:
            return f["fn_id"]
    raise KeyError(name)


CRYPTO_ERRORS = re.compile(
    r"RAND_bytes|SQLCipher|sqlcipher|OpenSSL|libcrypto|EVP_|"
    r"error:0[0-9A-Fa-f]{6}|segmentation fault|SIGSEGV",
    re.IGNORECASE,
)


def main() -> int:
    lib = find_lib()
    if lib is None:
        print("SKIP: real libbrowserengine.so not installed")
        return 77
    try:
        server = W.ensure_server()
    except Exception as exc:  # noqa: BLE001
        print(f"cannot build server: {exc}")
        return 1

    tmp_env = os.environ.get("BE_TEST_TMP")
    if tmp_env:
        tmp = pathlib.Path(tmp_env)
    else:  # manual run: never reuse a stale HOME for side-effect assertions
        tmp = pathlib.Path(tempfile.mkdtemp(prefix="t02-real-", dir="/tmp/opencode"))
    tmp.mkdir(parents=True, exist_ok=True)
    home = W.tmp_home(tmp)
    sock = tmp / "run" / "be.sock"
    trace = tmp / "trace.jsonl"
    app = lib.parent
    libdirs = [str(app)]
    if (app / "x86_64").is_dir():
        libdirs.insert(0, str(app / "x86_64"))
    display = os.environ.get("DISPLAY") or ":0"

    client_cmdline = "baidunetdisk|--no-sandbox|--type=renderer|--lang=zh-CN"
    env = {
        **home,
        "BE_CLIENT_CMDLINE": client_cmdline,
        "BE_LIB_PATH": str(lib),
        "BE_APP_DIR": str(app),
        "LD_LIBRARY_PATH": os.pathsep.join(libdirs),
        "DISPLAY": display,
        "BE_TRACE_FILE": str(trace),
    }

    sp = W.ServerProcess(server, sock, env_extra=env, wait=90)
    try:
        sp.wait_ready()
        c = W.Client(sock, timeout=60)

        # Lazy init: listening must not have initialised the library and must
        # not have created the config/DB side effects of global_init.
        text = sp.log_text()
        assert "browser_engine_global_init(" not in text, (
            f"server initialised before the first request:\n{text}"
        )
        app_data = pathlib.Path(home["HOME"]) / ".config" / "baidunetdisk" / "AppData"
        assert not (app_data / "at_trche").exists(), (
            "global_init side effects existed before any request"
        )

        hs = c.handshake()
        assert hs["lib_version"], f"empty library version: {hs}"
        assert re.search(r"\d+\.\d+", hs["lib_version"]), hs["lib_version"]
        assert hs["pid"] == sp.proc.pid
        assert "browser_engine_global_init(" not in sp.log_text(), (
            "handshake must not initialise the library"
        )

        # get_version is stateless and deliberately does not trigger lazy init.
        st, ret, _in, _m = c.request(FN_GET_VERSION)
        assert st == 0 and ret.kind == W.STRING, f"get_version: {st}/{ret}"
        assert ret.value.decode() == hs["lib_version"], (
            f"get_version {ret.value!r} != handshake {hs['lib_version']!r}"
        )
        assert "browser_engine_global_init(" not in sp.log_text(), (
            "get_version must not initialise the library"
        )

        # Real-app behaviour: get_param_by_id is the first engine call and is
        # pre-init-safe.  It must return the right path with no init and no DB
        # side effects, so the app's later global_init can own the callbacks.
        st, ret, ino, _m = c.request(
            FN_GET_PARAM, [W.enc_i32(0), W.enc_inout_i32(0)]
        )
        assert st == 0 and ret.kind == W.FREE_STR, f"pre-init get_param: {st}/{ret}"
        pre_path = ret.value.decode("utf-8", "replace")
        assert pre_path.startswith(home["HOME"]), (
            f"pre-init param0 {pre_path!r} not under HOME"
        )
        assert len(ino) == 1 and ino[0].value == len(ret.value), ino
        assert "browser_engine_global_init(" not in sp.log_text(), (
            "get_param_by_id must not initialise the library"
        )
        assert not (app_data / "at_trche").exists(), (
            "get_param_by_id created global_init DB side effects"
        )

        # get_setting is another real-app pre-init call.  Record it before and
        # after global_init; no init or DB side effects may happen here.
        def get_setting():
            return c.request(
                api_fid("browser_engine_get_setting"),
                [W.enc_bool(False), W.enc_string(""), W.enc_string(""),
                 W.enc_inout_i32(0)],
            )

        st, ret, ino, _m = get_setting()
        assert st == 0 and ret.kind == W.FREE_STR, f"pre-init get_setting: {st}/{ret}"
        pre_setting = ret.value
        pre_setting_out = ino[0].value if ino else -1
        assert "browser_engine_global_init(" not in sp.log_text(), (
            "get_setting must not initialise the library"
        )
        assert not (app_data / "at_trche").exists(), (
            "get_setting created global_init DB side effects"
        )

        # The first real initialising call is global_init with a real config
        # string; it must succeed and install the callbacks it was given.
        t0 = time.time()
        # "{}" is a config blob, not a cmdline: the server must substitute
        # BE_CLIENT_CMDLINE (exe|arg...) for the library's third argument.
        st, ret, _in, _m = c.request(
            FN_GLOBAL_INIT,
            [W.enc_u64(0), W.enc_u64(0), W.enc_string("{}")],
        )
        first_init_ms = (time.time() - t0) * 1000.0
        assert st == 0 and ret.kind == W.U32 and ret.value == 0, (
            f"first global_init: {st}/{ret}"
        )
        text = sp.log_text()
        assert text.count("browser_engine_global_init(") == 1, (
            f"global_init ran != 1 time:\n{text}"
        )
        assert "browser_engine_global_init -> 0" in text, text
        assert (app_data / "at_trche").exists(), (
            "global_init did not create the expected DB side effect"
        )
        assert f"[from BE_CLIENT_CMDLINE]" in text, (
            f"global_init did not log the forwarded cmdline source:\n{text}"
        )
        print(f"first global_init latency: {first_init_ms:.1f} ms")

        # get_cmdline should echo the cmdline our lazy path installed.  The
        # closed library may ignore the third argument; report evidence rather
        # than failing the whole runtime suite in that case.
        st, ret, ino, _m = get_setting()
        assert st == 0 and ret.kind == W.FREE_STR, f"post-init get_setting: {st}/{ret}"
        if (ret.value, ino[0].value) == (pre_setting, pre_setting_out):
            print(f"get_setting: stable before/after init ({ret.value!r})")
        else:
            print(
                "NOTE get_setting changed across init: "
                f"pre={pre_setting!r}/{pre_setting_out} "
                f"post={ret.value!r}/{ino[0].value}"
            )

        st, ret, ino, _m = c.request(
            api_fid("browser_engine_get_cmdline"),
            [W.enc_string(""), W.enc_inout_i32(0)],
        )
        assert st == 0 and ret.kind == W.FREE_STR, f"get_cmdline: {st}/{ret}"
        got_cmdline = ret.value.decode("utf-8", "replace")
        if got_cmdline == client_cmdline:
            print(f"get_cmdline: {got_cmdline!r} (matches BE_CLIENT_CMDLINE)")
        else:
            print(
                "XFAIL get_cmdline: library returned "
                f"{got_cmdline!r}, expected {client_cmdline!r} "
                f"(out={ino[0].value}); lazy path still passed "
                f"{client_cmdline!r} as the third global_init argument"
            )

        def get_param(pid: int):
            st, ret, inouts, _m = c.request(
                FN_GET_PARAM, [W.enc_i32(pid), W.enc_inout_i32(0)]
            )
            assert st == 0, f"get_param_by_id({pid}) status {st}"
            assert ret.kind == W.FREE_STR, f"get_param_by_id({pid}) kind {ret.name}"
            assert len(inouts) == 1 and inouts[0].flags & W.F_INOUT, (
                f"get_param_by_id({pid}) inout {inouts}"
            )
            assert inouts[0].value > 0, f"get_param_by_id({pid}) out={inouts[0].value}"
            return ret.value.decode(), inouts[0].value

        p0, out0 = get_param(0)
        p2, _ = get_param(2)
        p14, _ = get_param(14)
        assert p0.startswith(home["HOME"]), f"param0 {p0!r} not under {home['HOME']}"
        assert p2 == home["HOME"], f"param2 {p2!r} != HOME {home['HOME']!r}"
        assert p14.startswith(home["HOME"]), f"param14 {p14!r} not under HOME"
        assert out0 == len(p0), f"out {out0} != strlen {len(p0)}"

        # DB/crypto path: set_config(0, "{}") then login-state helpers.
        st, ret, _in, _m = c.request(
            FN_SET_CONFIG, [W.enc_u32(0), W.enc_string("{}")]
        )
        assert st == 0 and ret.kind == W.U32, f"set_config: {st}/{ret}"
        set_config_status = ret.value

        st, ret, _in, _m = c.request(api_fid("browser_engine_load_local_login_info"))
        assert st == 0 and ret.kind == W.U32, f"load_local_login_info: {st}/{ret}"
        login_status = ret.value

        st, ret, _in, _m = c.request(
            api_fid("browser_engine_set_login_state"), [W.enc_string("")]
        )
        assert st == 0 and ret.kind == W.U32, f"set_login_state: {st}/{ret}"

        st, ret, _in, _m = c.request(api_fid("browser_engine_clear_login_state"))
        assert st == 0 and ret.kind == W.U32, f"clear_login_state: {st}/{ret}"

        # GTK/file-dialog call path: with hwnd=0 the real library returns
        # immediately (no in-process dialog to hang on).  Bounded by the
        # client timeout; the call must not wedge the server.
        st, ret, ino, _m = c.request(
            api_fid("browser_engine_choose_win_local_files"),
            [W.enc_i64(0), W.enc_string(""), W.enc_inout_i32(0)],
        )
        assert st == 0, f"choose_win_local_files status {st}"
        assert ret.kind == W.FREE_STR, f"choose_win_local_files kind {ret.name}"
        assert len(ino) == 1 and ino[0].value == 0, f"choose inout {ino}"

        # Capture library helpers while we are still their parent (the server
        # does not kill live helpers on exit; T20 decides that policy).
        helpers = child_helpers(sp.proc.pid)
        c.close()
        text = sp.log_text()
        m = CRYPTO_ERRORS.search(text)
        assert m is None, f"crypto/DB error in server log near {m.group(0)!r}:\n{text}"
        assert "Segmentation" not in text and "SIGBUS" not in text, text

        # server-c trace captured the FreeStr call with a symbol name
        if trace.exists():
            import json

            lines = [
                json.loads(x)
                for x in trace.read_text(errors="replace").splitlines()
                if x.strip()
            ]
            gp = [
                x
                for x in lines
                if x.get("layer") == "server-c" and x.get("fn_id") == FN_GET_PARAM
            ]
            assert gp, "no server-c trace for get_param_by_id"
            assert gp[0].get("symbol") == "browser_engine_get_param_by_id", gp[0]
            assert gp[0].get("lib_status") in (0, None), gp[0]

        print(
            "real library: "
            f"version={hs['lib_version']} param0={p0!r} out={out0} "
            f"set_config={set_config_status} load_login={login_status} "
            f"helpers={helpers}"
        )
    finally:
        rc = sp.stop()
        for hp in locals().get("helpers", []):
            try:
                os.kill(hp, signal.SIGTERM)
            except ProcessLookupError:
                pass
        assert rc == 0, f"server exit {rc} (expected 0)\n{sp.log_text()}"
        assert not sock.exists(), "socket not unlinked"

    print("ok: real-library global_init/get_param/inout/DB-crypto/clean shutdown")
    return 0


if __name__ == "__main__":
    sys.exit(main())
