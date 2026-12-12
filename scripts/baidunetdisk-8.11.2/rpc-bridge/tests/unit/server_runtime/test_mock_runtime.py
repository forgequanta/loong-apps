#!/usr/bin/env python3
"""T02: server-runtime tests against the x86_64 mock library.

Covers the frozen wire protocol end to end: handshake, ping, real dlsym ->
invoke -> encode for scalars/strings/inout/FreeStr, idempotent global_init,
unknown fn, malformed payloads, version mismatch, NO_REPLY, socket mode,
trace JSONL, and clean SIGTERM shutdown.
"""

from __future__ import annotations

import json
import os
import pathlib
import stat
import struct
import subprocess
import sys
import time

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import be_client_t02 as W  # noqa: E402

ROOT = W.root_dir()
MOCK_SRC = ROOT / "tests" / "mock" / "mock_t02_lib.c"


def build_mock(tmp: pathlib.Path) -> pathlib.Path:
    out = tmp / "libmock_t02.so"
    subprocess.run(
        [
            "zig",
            "cc",
            "-target",
            "x86_64-linux-gnu.2.28",
            "-shared",
            "-fPIC",
            "-O2",
            "-Wall",
            "-Wextra",
            str(MOCK_SRC),
            "-o",
            str(out),
        ],
        check=True,
    )
    return out


def expect(cond, msg, sp=None):
    if not cond:
        extra = ""
        if sp is not None:
            extra = f"\n--- server log ---\n{sp.log_text()}"
        raise AssertionError(msg + extra)


def read_trace(path: pathlib.Path):
    lines = []
    if not path.exists():
        return lines
    for raw in path.read_text(errors="replace").splitlines():
        raw = raw.strip()
        if not raw:
            continue
        lines.append(json.loads(raw))
    return lines


def main() -> int:
    if not MOCK_SRC.exists():
        print(f"missing {MOCK_SRC}")
        return 1
    try:
        server = W.ensure_server()
    except Exception as exc:  # noqa: BLE001
        print(f"cannot build server: {exc}")
        return 1

    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP") or "/tmp/opencode")
    tmp.mkdir(parents=True, exist_ok=True)
    home = W.tmp_home(tmp)
    sock = tmp / "run" / "be.sock"
    trace = tmp / "trace.jsonl"
    mock = build_mock(tmp)
    cmdline = "baidunetdisk|--no-sandbox|--type=renderer|--lang=zh-CN"

    env = {
        **home,
        "BE_LIB_PATH": str(mock),
        "BE_SERVER_TEST_DISPATCH": "1",
        "BE_SERVER_AUTO_INIT": "1",  # opt-in: these cases test trampoline lazy init
        "BE_CLIENT_CMDLINE": cmdline,
        "BE_TRACE_FILE": str(trace),
        "DISPLAY": os.environ.get("DISPLAY", ":0"),
    }

    sp = W.ServerProcess(server, sock, env_extra=env)
    try:
        sp.wait_ready()

        mode = stat.S_IMODE(sock.stat().st_mode)
        expect(mode == 0o600, f"socket mode is {oct(mode)}, expected 0o600", sp)

        # Lazy init: listening must not touch global_init, handshake/ping are
        # reserved control frames and must not initialise either.
        text = sp.log_text()
        expect("browser_engine_global_init(" not in text,
               "global_init ran before the first real request", sp)
        c = W.Client(sock)

        hs = c.handshake()
        expect(hs["server_version"] == W.VERSION, f"handshake version {hs}", sp)
        expect(hs["lib_version"] == "mock-1.0.0", f"lib version {hs}", sp)
        expect(hs["pid"] == sp.proc.pid, f"handshake pid {hs['pid']} != {sp.proc.pid}", sp)
        expect(hs["server_version_max"] == W.VERSION_MAX, f"max version {hs}", sp)
        expect(hs["server_flags"] & W.FLAG_VERSION_MISMATCH == 0, f"unexpected mismatch {hs}", sp)

        expect(c.ping() == 0, "ping failed", sp)
        expect("browser_engine_global_init(" not in sp.log_text(),
               "handshake/ping triggered lazy init", sp)

        # First real call: lazy trampoline init, exactly once, with the
        # forwarded cmdline.  No client callbacks exist in this build.
        st, ret, _in, _m = c.request(W.MOCK_INIT_COUNT)
        expect(st == 0 and ret.value == 1, f"init count {st}/{ret}", sp)
        text = sp.log_text()
        expect("callbacks: client=0 trampoline=2" in text,
               f"lazy init was not the trampoline path:\n{text}", sp)
        st, ret, _in, _m = c.request(W.MOCK_CMDLINE_MATCHES, [W.enc_string(cmdline)])
        expect(st == 0 and ret.value == 1, "forwarded cmdline not passed to global_init", sp)

        # client global_init is idempotent: status recorded, library not re-entered
        gid = 366880711  # FNV-1a32("browser_engine_global_init") from api.json
        st, ret, _in, _m = c.request(gid, [W.enc_u64(0), W.enc_u64(0), W.enc_string(cmdline)])
        expect(st == 0 and ret.kind == W.U32 and ret.value == 0, f"client global_init {st}/{ret}", sp)
        st, ret, _in, _m = c.request(gid, [W.enc_u64(0), W.enc_u64(0), W.enc_string(cmdline)])
        expect(st == 0 and ret.value == 0, "second client global_init failed", sp)
        st, ret, _in, _m = c.request(W.MOCK_INIT_COUNT)
        expect(ret.value == 1, f"library global_init re-entered: count={ret.value}", sp)
        expect("cannot replace the registered callbacks" in sp.log_text(),
               "later client global_init did not log the D01 warning", sp)

        # scalars
        st, ret, _in, _m = c.request(W.MOCK_ADD, [W.enc_u32(2), W.enc_u32(3)])
        expect(st == 0 and ret.kind == W.U32 and ret.value == 5, f"mock_add {st}/{ret}", sp)

        # plain string return
        st, ret, _in, _m = c.request(W.MOCK_ECHO, [W.enc_string("hello 百度")])
        expect(st == 0 and ret.kind == W.STRING and ret.value == "hello 百度".encode(), f"mock_echo {st}/{ret}", sp)

        # FreeStr return
        st, ret, _in, _m = c.request(W.MOCK_FREESTR, [W.enc_u32(42)])
        expect(st == 0 and ret.kind == W.FREE_STR and ret.value == b"freestr:42", f"mock_freestr {st}/{ret}", sp)

        # inout round trip
        st, ret, inouts, _m = c.request(
            W.MOCK_INOUT, [W.enc_i32(5), W.enc_inout_i32(7)]
        )
        expect(st == 0 and ret.value == 12, f"mock_inout ret {st}/{ret}", sp)
        expect(len(inouts) == 1 and inouts[0].value == 10, f"inout echo {inouts}", sp)
        expect(inouts[0].flags & W.F_INOUT != 0, "inout flag missing in response", sp)

        # callback trampoline invoked from inside a library call must not hang
        st, ret, _in, _m = c.request(W.MOCK_TRIGGER_CB, [W.enc_u32(3)])
        expect(st == 0 and ret.value == 3, f"trigger callback {st}/{ret}", sp)
        # The trampoline forwards the log via a CALLBACK frame (pseudo token);
        # it only falls back to stderr when the send fails.  Accept either.
        cb_tick = any(
            any(getattr(a, "value", None) == b"mock callback tick" for a in cb["args"])
            for cb in c.last_callbacks
        )
        expect("mock callback tick" in sp.log_text() or cb_tick,
               "mock callback did not reach the server trampoline (no log line, "
               "no CALLBACK frame)", sp)

        # unknown fn -> clean BROWSER_ERROR status, void ret
        st, ret, _in, _m = c.request(0x12345678)
        expect(st == W.BE_ERR_UNKNOWN_FN and ret.kind == W.VOID, f"unknown fn {st}/{ret}", sp)

        # version mismatch is a warning and still served
        st, ret, _in, msg = c.request(W.MOCK_ADD, [W.enc_u32(1), W.enc_u32(1)], version=0)
        expect(st == 0 and ret.value == 2, f"version-mismatch request {st}/{ret}", sp)
        expect(msg["flags"] & W.FLAG_VERSION_MISMATCH != 0, "version mismatch flag not set", sp)

        # handshake with a different version also warns
        hs = c.handshake(client_version=0)
        expect(hs["server_flags"] & W.FLAG_VERSION_MISMATCH != 0, f"handshake mismatch flag {hs}", sp)

        # NO_REPLY request is fire-and-forget
        c.send(W.MSG_REQUEST, W.FN_PING, b"", flags=W.FLAG_NO_REPLY)
        st, ret, _in, msg = c.request(W.MOCK_ADD, [W.enc_u32(4), W.enc_u32(4)])
        expect(st == 0 and ret.value == 8 and msg["fn_id"] == W.MOCK_ADD, "NO_REPLY produced a response", sp)

        # malformed requests: bad argc, truncated value, trailing bytes
        st, ret, _m = c.request_raw(W.MOCK_ADD, struct.pack("<I", 5000))
        expect(st == W.BE_ERR_TOO_MANY_ARGS, f"argc limit {st}", sp)
        st, ret, _m = c.request_raw(W.MOCK_ADD, struct.pack("<I", 2) + W.enc_u32(1))
        expect(st == W.BE_ERR_DECODE, f"truncated args {st}", sp)
        st, ret, _m = c.request_raw(W.MOCK_ADD, struct.pack("<I", 0) + b"\x00\x00\x00\x00")
        expect(st == W.BE_ERR_BAD_VALUE, f"trailing bytes {st}", sp)

        # unknown callback token release is idempotently successful (no T04)
        rid = c.send(W.MSG_REQUEST, W.FN_CALLBACK_RELEASE, struct.pack("<Q", 0xDEADBEEF))
        msg = c.recv()
        expect(msg["type"] == W.MSG_RESPONSE and msg["request_id"] == rid, "callback release response", sp)
        expect(W.Reader(msg["payload"]).i32() == 0, "callback release status", sp)

        # trace: wire + C layer for mock_add present and well formed
        time.sleep(0.1)
        lines = read_trace(trace)
        expect(any(x.get("layer") == "server-wire" and x.get("dir") == "rx" for x in lines),
               "no server-wire rx trace", sp)
        expect(any(x.get("layer") == "server-wire" and x.get("dir") == "tx" for x in lines),
               "no server-wire tx trace", sp)
        cres = [x for x in lines if x.get("layer") == "server-c" and x.get("fn_id") == W.MOCK_ADD]
        expect(cres, "no server-c line for mock_add", sp)
        expect(cres[0].get("fn") == "mock_add", f"server-c fn name {cres[0]}", sp)
        expect(cres[0].get("symbol") == "mock_add", f"server-c symbol {cres[0]}", sp)
        expect(cres[0].get("status") == 0, f"server-c status {cres[0]}", sp)
        expect(any(a.get("kind") == "u32" and a.get("v") == 2 for a in cres[0].get("args", [])),
               f"server-c args {cres[0]}", sp)
        expect(cres[0].get("ret", {}).get("kind") == "u32", f"server-c ret {cres[0]}", sp)

        # server-c is emitted after dispatch: inout args show the library's
        # write-back (7 -> 10), not the request snapshot.
        iolines = [x for x in lines
                   if x.get("layer") == "server-c" and x.get("fn_id") == W.MOCK_INOUT]
        expect(iolines, "no server-c line for mock_inout", sp)
        io_args = iolines[-1].get("args", [])
        expect(len(io_args) == 2 and io_args[0].get("v") == 5 and
               io_args[1].get("v") == 10,
               f"server-c did not carry post-call inout: {iolines[-1]}", sp)

        # global_init goes through T02's special handler but must still name
        # the real symbol and carry its library status in server-c.
        gid = 366880711
        glines = [x for x in lines
                  if x.get("layer") == "server-c" and x.get("fn_id") == gid]
        expect(glines and glines[-1].get("symbol") == "browser_engine_global_init",
               f"global_init server-c symbol {glines[-1] if glines else None}", sp)
        expect(glines[-1].get("lib_status") == 0,
               f"global_init server-c lib_status {glines[-1]}", sp)

        c.close()
    finally:
        rc = sp.stop()
        # SIGTERM is re-raised after a clean shutdown (PDEATHSIG semantics), so
        # a normal stop may surface as -15.  Either way the log must say why.
        expect(rc in (0, -15),
               f"server exit code {rc} (expected 0 or -15/SIGTERM)\n{sp.log_text()}")
        expect("shutdown reason=" in sp.log_text(),
               "missing shutdown reason in log", sp)
        expect(not sock.exists(), "socket was not unlinked on clean shutdown")

    # bad magic is a fatal protocol error: the server must close, not crash
    sp2 = W.ServerProcess(server, sock, env_extra=env)
    try:
        sp2.wait_ready()
        c2 = W.Client(sock)
        rid = 99
        c2.sock.sendall(struct.pack(W.HEADER_FMT, 0xDEADBEEF, 1, 1, 0, rid, 0, 0))
        try:
            msg = c2.recv()
            expect(msg["type"] == W.MSG_ERROR, f"bad magic produced {msg['type']}", sp2)
        except EOFError:
            pass
        c2.close()
    finally:
        rc2 = sp2.stop()
        expect(rc2 == 0, f"server exit after protocol error was {rc2}\n{sp2.log_text()}")

    # a frame claiming >16 MiB is rejected with ERROR and the server survives
    sp3 = W.ServerProcess(server, sock, env_extra=env)
    try:
        sp3.wait_ready()
        c3 = W.Client(sock)
        rid = 7
        hdr = struct.pack(W.HEADER_FMT, W.MAGIC, 1, W.MSG_REQUEST, 0, rid, W.MOCK_ADD,
                          (16 * 1024 * 1024) + 1)
        c3.sock.sendall(hdr)
        msg = c3.recv()
        expect(msg["type"] == W.MSG_ERROR, f"oversized payload type {msg['type']}", sp3)
        st = struct.unpack("<i", msg["payload"][:4])[0]
        expect(st == W.BE_ERR_MSG_TOO_LARGE, f"oversized payload status {st}", sp3)
        c3.close()
    finally:
        rc3 = sp3.stop()
        expect(rc3 == 0, f"server exit after oversized frame was {rc3}\n{sp3.log_text()}")

    # --no-auto-init: the client's global_init initialises once, then is
    # idempotent exactly like the startup path.
    sp4 = W.ServerProcess(server, sock, env_extra=env, args_extra=["--no-auto-init"])
    try:
        sp4.wait_ready()
        c4 = W.Client(sock)
        st, ret, _in, _m = c4.request(W.MOCK_INIT_COUNT)
        expect(st == 0 and ret.value == 0, f"auto-init was not skipped: {ret}", sp4)
        gid = 366880711
        st, ret, _in, _m = c4.request(gid, [W.enc_u64(0), W.enc_u64(0), W.enc_string(cmdline)])
        expect(st == 0 and ret.kind == W.U32 and ret.value == 0, f"lazy global_init {st}/{ret}", sp4)
        st, ret, _in, _m = c4.request(W.MOCK_INIT_COUNT)
        expect(ret.value == 1, f"lazy init count {ret.value}", sp4)
        st, ret, _in, _m = c4.request(gid, [W.enc_u64(0), W.enc_u64(0), W.enc_string(cmdline)])
        expect(st == 0 and ret.value == 0, f"lazy global_init repeat {st}/{ret}", sp4)
        st, ret, _in, _m = c4.request(W.MOCK_INIT_COUNT)
        expect(ret.value == 1, f"lazy init repeated for real: {ret.value}", sp4)
        c4.close()
    finally:
        rc4 = sp4.stop()
        expect(rc4 == 0, f"no-auto-init server exit {rc4}\n{sp4.log_text()}")

    print("ok: mock runtime protocol, inout/FreeStr, idempotent global_init, trace, shutdown")
    return 0


if __name__ == "__main__":
    sys.exit(main())
