#!/usr/bin/env python3
"""loong64 bridge harness for rpcprobe (T18 phase 2).

Loads build/<full>/libbrowserengine-proxy.so with ctypes, executes the cases
in a manifest in order, and records canonical JSONL.  The server child is
spawned by the proxy lifecycle and uses whatever BE_LIB_PATH points at
(tests/mock/build/libmockabi.so for the mock matrix, the real library for the
real subset).

Canonical trace lines (same value schema as the direct harness):

  {"schema":1,"layer":"bridge","seq":N,"event":"call","case":...,
   "fn":...,"fn_id":...,"args":[...],"ret":...,"status":0}
  {"schema":1,"layer":"bridge","seq":N,"event":"callback","index":K,
   "proto":...,"proto_name":...,"args":[...],"ret":...}

Strings use exact bytes in hex, floats use IEEE bit patterns, pointers use
null/non-null, callbacks are ordered events.

--perturb SEQ:ARG:MODE intentionally corrupts one value before the call; the
selftest uses it to prove rpcprobe really detects wrapper/encoding bugs.
"""

from __future__ import annotations

import argparse
import ctypes
import json
import os
import struct
import sys
import traceback
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]

CTYPES_SCALAR = {
    "i32": ctypes.c_int32,
    "int": ctypes.c_int32,
    "u32": ctypes.c_uint32,
    "i64": ctypes.c_int64,
    "u64": ctypes.c_uint64,
    "bool": ctypes.c_bool,
    "f32": ctypes.c_float,
    "f64": ctypes.c_double,
}


def hexstr(data: bytes | None) -> str:
    return data.hex() if data else ""


def cstr_prefix(data: bytes) -> bytes:
    i = data.find(b"\x00")
    return data if i < 0 else data[:i]


def f32_bits(v) -> int:
    return struct.unpack("<I", struct.pack("<f", float(v)))[0]


def f64_bits(v) -> int:
    return struct.unpack("<Q", struct.pack("<d", float(v)))[0]


def float_value(v):
    if isinstance(v, str):
        return float(v)
    return float(v)


def canon_scalar(t: str, v) -> dict:
    if t in ("i32", "int"):
        return {"kind": "i32", "v": int(v)}
    if t == "u32":
        return {"kind": "u32", "v": int(v) & 0xFFFFFFFF}
    if t == "i64":
        return {"kind": "i64", "v": int(v)}
    if t == "u64":
        return {"kind": "u64", "v": int(v) & 0xFFFFFFFFFFFFFFFF}
    if t == "bool":
        return {"kind": "bool", "v": bool(v)}
    if t == "f32":
        return {"kind": "f32", "bits": f32_bits(v)}
    if t == "f64":
        return {"kind": "f64", "bits": f64_bits(v)}
    if t == "string":
        b = v.encode("utf-8") if isinstance(v, str) else bytes(v)
        b = cstr_prefix(b)
        return {"kind": "string", "len": len(b), "hex": hexstr(b)}
    raise ValueError(f"bad scalar type {t!r}")


def canon_string_bytes(kind: str, data: bytes | None) -> dict:
    if data is None:
        return {"kind": kind, "len": 0, "hex": "", "null": True}
    data = cstr_prefix(data)
    return {"kind": kind, "len": len(data), "hex": hexstr(data)}


class BridgeHarness:
    def __init__(self, api: dict, proxy_path: Path, out_path: Path,
                 perturb: tuple[int, int, str] | None):
        self.api = api
        self.funcs = {f["fn_id"]: f for f in api["funcs"]}
        self.protos = {p["proto_id"]: p for p in api["protos"]}
        self.out = out_path.open("w", encoding="utf-8")
        self.lib = ctypes.CDLL(str(proxy_path), mode=ctypes.RTLD_GLOBAL)
        self.libc = ctypes.CDLL(None)
        self.libc.free.argtypes = [ctypes.c_void_p]
        self.seq = 0
        self.cb_index = 0
        self.cb_count = 0
        self._keep: list = []
        self._cb_objs: dict[int, object] = {}
        self._prepared: dict[int, object] = {}
        self.perturb = perturb
        self.perturb_arg = perturb[1] if perturb else -1
        self.perturb_mode = perturb[2] if perturb else ""

    def emit(self, obj: dict) -> None:
        self.out.write(json.dumps(obj, ensure_ascii=True, separators=(",", ":")))
        self.out.write("\n")

    # ---------------- callbacks ----------------

    def _callback_class(self, proto: dict):
        pid = proto["proto_id"]
        if pid in self._cb_objs:
            return self._cb_objs[pid]

        argtypes = [self._ctype(a) for a in proto["args"]]
        ret = proto["ret"]
        if ret["kind"] == "void":
            restype = None
        elif ret["kind"] == "inout" and ret.get("type") == "string":
            restype = ctypes.c_void_p
        else:
            restype = self._ctype(ret)
        CF = ctypes.CFUNCTYPE(restype, *argtypes)
        self._cb_objs[pid] = CF
        return CF

    def _callback_instance(self, proto: dict):
        pid = proto["proto_id"]
        cache = getattr(self, "_cb_instances", None)
        if cache is None:
            cache = self._cb_instances = {}
        if pid in cache:
            return cache[pid]
        CF = self._callback_class(proto)

        def handler(*args, _proto=proto, _pid=pid):
            idx = self.cb_index
            self.cb_index += 1
            self.cb_count += 1
            vals = []
            for a, v in zip(_proto["args"], args):
                vals.append(self._canon_cb_arg(a, v))
            event = {
                "schema": 1,
                "layer": "bridge",
                "seq": self.seq,
                "event": "callback",
                "index": idx,
                "proto": _pid,
                "proto_name": _proto["name"],
                "args": vals,
            }
            ret = _proto["ret"]
            if ret["kind"] == "void":
                event["ret"] = {"kind": "void"}
                self.emit(event)
                return None
            if ret["kind"] == "inout" and ret.get("type") == "string":
                # browserEnginePlayerBufCallback: same deterministic string as
                # the direct C trampoline.
                a0 = int(args[0]) if len(args) > 0 else 0
                a1 = int(args[1]) & 0xFFFFFFFF if len(args) > 1 else 0
                a2 = int(args[2]) if len(args) > 2 else 0
                text = f"cb-player-buf:{a0}:{a1}:{a2}".encode()
                event["ret"] = canon_string_bytes("string", text)
                self.emit(event)
                buf = ctypes.create_string_buffer(text)
                self._keep.append(buf)
                return ctypes.addressof(buf)
            event["ret"] = {"kind": "void"}
            self.emit(event)
            return None

        obj = CF(handler)
        cache[pid] = obj
        return obj

    def _canon_cb_arg(self, a: dict, v) -> dict:
        k = a["kind"]
        if k == "value":
            t = a["type"]
            if t == "string":
                return canon_string_bytes("string", v if isinstance(v, bytes) else None)
            return canon_scalar(t, v)
        if k == "ptr":
            return {"kind": "ptr", "null": not bool(v)}
        raise ValueError(f"unsupported callback arg kind {k!r}")

    # ---------------- ctypes type mapping ----------------

    def _ctype(self, desc: dict):
        k = desc["kind"]
        if k == "value":
            return CTYPES_SCALAR.get(desc["type"], ctypes.c_char_p)
        if k == "inout":
            return ctypes.POINTER(CTYPES_SCALAR[desc["type"]])
        if k == "callback":
            return self._callback_class(self.protos[desc["proto"]])
        if k == "string_array":
            return ctypes.POINTER(ctypes.c_char_p)
        if k == "ptr":
            return ctypes.c_void_p
        raise ValueError(f"bad arg kind {k!r}")

    def _ret_ctype(self, ret: dict):
        k = ret["kind"]
        if k == "void":
            return None
        if k == "free_str":
            return ctypes.c_void_p
        if k == "value":
            if ret["type"] == "string":
                return ctypes.c_char_p
            return CTYPES_SCALAR[ret["type"]]
        if k == "inout" and ret.get("type") == "string":
            return ctypes.c_void_p
        raise ValueError(f"bad ret {ret!r}")

    def _prepare(self, fn: dict):
        fid = fn["fn_id"]
        if fid in self._prepared:
            return self._prepared[fid]
        raw = getattr(self.lib, fn["name"])
        raw.argtypes = [self._ctype(a) for a in fn["args"]]
        raw.restype = self._ret_ctype(fn["ret"])
        self._prepared[fid] = raw
        return raw

    # ---------------- argument construction ----------------

    def _build_args(self, fn: dict, case: dict, perturb: bool):
        keep = []
        call_args = []
        meta: list[dict] = []
        for i, (a, desc) in enumerate(zip(fn["args"], case["args"])):
            kind = a["kind"]
            value = desc.get("value")
            init = desc.get("init")
            p_this = bool(perturb and i == self.perturb_arg)
            if kind == "value":
                if a["type"] == "string":
                    b = value.encode("utf-8")
                    if p_this:
                        b += b"-PERTURB"
                    obj = ctypes.c_char_p(b)
                    call_args.append(obj)
                    keep.append(b)
                    meta.append({"kind": "value", "type": "string", "data": b})
                elif a["type"] in ("f32", "f64"):
                    v = float_value(value)
                    if p_this:
                        v += 1.0
                    obj = CTYPES_SCALAR[a["type"]](v)
                    call_args.append(obj)
                    meta.append({"kind": "value", "type": a["type"], "v": v})
                elif a["type"] == "bool":
                    bv = bool(value)
                    if p_this:
                        bv = not bv
                    call_args.append(ctypes.c_bool(bv))
                    meta.append({"kind": "value", "type": "bool", "v": bv})
                else:
                    iv = int(value)
                    if p_this:
                        iv += 1
                    call_args.append(CTYPES_SCALAR[a["type"]](iv))
                    meta.append({"kind": "value", "type": a["type"], "v": iv})
            elif kind == "inout":
                t = a["type"]
                v = float_value(init) if t in ("f32", "f64") else (
                    bool(init) if t == "bool" else int(init)
                )
                if p_this:
                    if t == "bool":
                        v = not v
                    elif t in ("f32", "f64"):
                        v = float(v) + 1.0
                    else:
                        v = int(v) + 1
                obj = CTYPES_SCALAR[t](v)
                call_args.append(ctypes.byref(obj))
                meta.append({"kind": "inout", "type": t, "obj": obj})
            elif kind == "string_array":
                items = [x.encode("utf-8") for x in desc["values"]]
                if p_this and items:
                    items[0] = items[0] + b"-PERTURB"
                if items:
                    arr = (ctypes.c_char_p * len(items))(*items)
                    keep.extend(items)
                    keep.append(arr)
                    call_args.append(arr)
                else:
                    call_args.append(None)
                meta.append({"kind": "string_array", "items": items})
            elif kind == "ptr":
                call_args.append(ctypes.c_void_p(None))
                meta.append({"kind": "ptr", "null": True})
            elif kind == "callback":
                if p_this:
                    call_args.append(None)
                else:
                    call_args.append(self._callback_instance(self.protos[a["proto"]]))
                meta.append(
                    {"kind": "callback", "proto": a["proto"],
                     "proto_name": a["proto_name"]}
                )
            else:
                raise ValueError(kind)
        return call_args, keep, meta

    def _canon_args(self, meta: list[dict]) -> list[dict]:
        out = []
        for m in meta:
            k = m["kind"]
            if k == "value":
                t = m["type"]
                if t == "string":
                    b = cstr_prefix(m["data"])
                    out.append({"kind": "string", "len": len(b), "hex": hexstr(b)})
                else:
                    out.append(canon_scalar(t, m["v"]))
            elif k == "inout":
                t = m["type"]
                v = m["obj"].value
                if t == "bool":
                    v = bool(v)
                out.append(canon_scalar(t, v))
            elif k == "string_array":
                items = []
                for b in m["items"]:
                    items.append(hexstr(cstr_prefix(b)))
                out.append(
                    {"kind": "string_array", "count": len(items), "items": items}
                )
            elif k == "ptr":
                out.append({"kind": "ptr", "null": True})
            elif k == "callback":
                out.append(
                    {"kind": "callback", "proto": m["proto"],
                     "proto_name": m["proto_name"]}
                )
        return out

    def _canon_ret(self, ret: dict, rv) -> dict:
        k = ret["kind"]
        if k == "void":
            return {"kind": "void"}
        if k == "free_str":
            if not rv:
                return {"kind": "free_str", "len": 0, "hex": "", "null": True}
            data = ctypes.string_at(rv)
            self.libc.free(ctypes.c_void_p(rv))
            return canon_string_bytes("free_str", data)
        if k == "value":
            if ret["type"] == "string":
                return canon_string_bytes("string", rv)
            return canon_scalar(ret["type"], rv)
        raise ValueError(f"bad ret {ret!r}")

    # ---------------- main loop ----------------

    def run(self, cases: list[dict]) -> dict:
        for item in cases:
            seq = int(item["seq"])
            stem = item["stem"]
            case = item["case"]
            fn = self.funcs[case["fn_id"]]
            raw = self._prepare(fn)
            self.seq = seq
            self.cb_index = 0
            self._keep = []
            perturb = bool(
                self.perturb and self.perturb[0] == seq
            )
            call_args, keep, meta = self._build_args(fn, case, perturb)
            try:
                rv = raw(*call_args)
                status = 0
            except Exception:  # noqa: BLE001
                traceback.print_exc()
                raise SystemExit(2)
            canon_args = self._canon_args(meta)
            ret = self._canon_ret(fn["ret"], rv)
            self.emit(
                {
                    "schema": 1,
                    "layer": "bridge",
                    "seq": seq,
                    "event": "call",
                    "case": stem,
                    "fn": fn["name"],
                    "fn_id": fn["fn_id"],
                    "args": canon_args,
                    "ret": ret,
                    "status": status,
                }
            )
            self._keep = []
        self.out.close()
        return {"cases": len(cases), "callbacks": self.cb_count}


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--manifest", type=Path, required=True)
    ap.add_argument("--api", type=Path, default=ROOT / "common" / "api.json")
    ap.add_argument("--proxy", type=Path, required=True)
    ap.add_argument("--out", type=Path, required=True)
    ap.add_argument("--perturb", default="")
    args = ap.parse_args(argv)

    api = json.loads(args.api.read_text(encoding="utf-8"))
    manifest = json.loads(args.manifest.read_text(encoding="utf-8"))
    perturb = None
    if args.perturb:
        seq_s, arg_s, mode = args.perturb.split(":", 2)
        perturb = (int(seq_s), int(arg_s), mode)
    h = BridgeHarness(api, args.proxy, args.out, perturb)
    stats = h.run(manifest["cases"])
    print(json.dumps(stats, sort_keys=True))
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
