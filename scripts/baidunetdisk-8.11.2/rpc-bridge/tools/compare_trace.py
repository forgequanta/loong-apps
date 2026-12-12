#!/usr/bin/env python3
"""Three-layer trace normalisation and comparison for rpcprobe (T18 phase 2).

Layers
------
direct : x86_64 harness that dlopen()s the library and calls it directly
server : server-c lines from BE_TRACE_FILE (the C values the x86 server passed
         to the same library)
proxy  : proxy-c lines from BE_TRACE_FILE (values decoded by the loong64 proxy)
bridge : loong64 ctypes harness (values the caller passed/observed)

All four are normalised to the same canonical value schema:

  scalars   {"kind":"i32","v":N} ...
  floats    {"kind":"f32","bits":N}  (NaN -> {"special":"nan"}, Inf -> inf)
  strings   {"kind":"string","hex":"...","null":bool}
  pointers  {"kind":"ptr","null":bool}
  arrays    {"kind":"string_array","items":["hex",...]}
  callback  {"kind":"callback","proto":N}   (tokens/addresses are NOT compared)
  void      {"kind":"void"}

Comparison is exact on canonical values.  Minimal diffs contain seq, case, fn,
field path, expected and actual.

Usage:
    python3 tools/compare_trace.py --direct D.jsonl --bridge B.jsonl \
        [--combined TRACE.jsonl] --api common/api.json [--json]
"""

from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
DEFAULT_API = ROOT / "common" / "api.json"

PROXY_LOCAL_ONLY = {"browser_engine_free"}
# Functions whose server-side handler intentionally has different return
# semantics from a raw direct call.  browser_engine_free is a local ownership
# operation (proxy/adapters.c and server/adapters.c intercept it).
CONTROL_ONLY_RET = {"browser_engine_free"}

SPECIAL_TOKEN_RE = re.compile(r'("v":)(-?inf|nan)([,}])')
NEG_ZERO_RE = re.compile(r'("v":)(-0)([,}])')


def f32_special(bits: int) -> str | None:
    exp = (bits >> 23) & 0xFF
    mant = bits & 0x7FFFFF
    if exp != 0xFF:
        return None
    if mant:
        return "nan"
    return "-inf" if bits >> 31 else "inf"


def f64_special(bits: int) -> str | None:
    exp = (bits >> 52) & 0x7FF
    mant = bits & ((1 << 52) - 1)
    if exp != 0x7FF:
        return None
    if mant:
        return "nan"
    return "-inf" if bits >> 63 else "inf"


def canon_float(kind: str, bits: int) -> dict:
    special = f32_special(bits) if kind == "f32" else f64_special(bits)
    if special:
        return {"kind": kind, "special": special}
    mask = 0xFFFFFFFF if kind == "f32" else 0xFFFFFFFFFFFFFFFF
    return {"kind": kind, "bits": bits & mask}


def norm_hex(h: str | None) -> str:
    return (h or "").lower()


def norm_harness_value(v: dict) -> dict:
    k = v.get("kind")
    if k in ("string", "free_str"):
        out = {"kind": k, "hex": norm_hex(v.get("hex"))}
        if v.get("null"):
            out["null"] = True
        return out
    if k in ("f32", "f64"):
        if "special" in v:
            return {"kind": k, "special": v["special"]}
        if "bits" in v:
            return canon_float(k, int(v["bits"]))
        if "v" in v and isinstance(v["v"], str) and v["v"] in ("nan", "inf", "-inf"):
            return {"kind": k, "special": v["v"]}
        # finite numeric fallback
        val = float(v["v"])
        if k == "f32":
            return canon_float(k, struct.unpack("<I", struct.pack("<f", val))[0])
        return canon_float(k, struct.unpack("<Q", struct.pack("<d", val))[0])
    if k == "ptr":
        return {"kind": "ptr", "null": bool(v.get("null"))}
    if k == "string_array":
        return {"kind": "string_array",
                "items": [norm_hex(x) for x in v.get("items", [])]}
    if k == "callback":
        return {"kind": "callback", "proto": int(v["proto"])}
    if k == "void":
        return {"kind": "void"}
    if k in ("i32", "u32", "i64", "u64"):
        return {"kind": k, "v": int(v["v"])}
    if k == "bool":
        return {"kind": "bool", "v": bool(v["v"])}
    if k == "bytes":
        return {"kind": "bytes", "len": int(v.get("len", 0)),
                "sha256": v.get("sha256") or v.get("hex")}
    return {"kind": "unknown", "raw": v}


def _trace_string_bytes(v) -> bytes | None:
    if v is None:
        return None
    if isinstance(v, str):
        return v.encode("utf-8")
    if isinstance(v, bytes):
        return v
    return str(v).encode("utf-8")


def norm_layer_value(v: dict) -> dict:
    if not isinstance(v, dict):
        return {"kind": "unknown", "raw": v}
    k = v.get("kind")
    if k in ("string", "free_str"):
        data = _trace_string_bytes(v.get("v"))
        if data is None:
            return {"kind": k, "hex": "", "null": True}
        return {"kind": k, "hex": data.hex()}
    if k in ("f32", "f64"):
        if "bits" in v and v["bits"] is not None:
            b = v["bits"]
            bits = int(b, 16) if isinstance(b, str) else int(b)
            return canon_float(k, bits)
        raw = v.get("v")
        if isinstance(raw, str) and raw in ("nan", "inf", "-inf"):
            return {"kind": k, "special": raw}
        if isinstance(raw, str) and raw == "-0":
            return canon_float(k, 1 << (31 if k == "f32" else 63))
        if raw is None:
            return {"kind": k, "special": "nan"}
        val = float(raw)
        if k == "f32":
            return canon_float(k, struct.unpack("<I", struct.pack("<f", val))[0])
        return canon_float(k, struct.unpack("<Q", struct.pack("<d", val))[0])
    if k == "ptr":
        raw = v.get("v")
        if isinstance(raw, str):
            try:
                n = int(raw, 16)
            except ValueError:
                n = 0
            return {"kind": "ptr", "null": n == 0}
        return {"kind": "ptr", "null": not bool(raw)}
    if k == "string_array":
        items = []
        for it in v.get("items") or []:
            if isinstance(it, dict):
                n = norm_layer_value(it)
                items.append(n.get("hex", ""))
            else:
                items.append(_trace_string_bytes(it).hex() if it is not None else "")
        return {"kind": "string_array", "items": items}
    if k == "void":
        return {"kind": "void"}
    if k in ("i32", "u32", "i64", "u64"):
        return {"kind": k, "v": int(v.get("v", 0))}
    if k == "bool":
        return {"kind": "bool", "v": bool(v.get("v"))}
    if k == "bytes":
        return {"kind": "bytes", "len": int(v.get("len", 0)),
                "sha256": v.get("sha256")}
    return {"kind": "unknown", "raw": v}


def read_jsonl(path: Path) -> list[dict]:
    out = []
    for line in path.read_text(encoding="utf-8").splitlines():
        line = line.strip()
        if not line:
            continue
        # json.loads() accepts -0 as the integer 0, losing the IEEE -0.0 sign
        # that both T01 and T02 print for float/double.  Quote it first.
        line = NEG_ZERO_RE.sub(r'\1"-0"\3', line)
        try:
            out.append(json.loads(line))
        except json.JSONDecodeError:
            # T02 server-c prints bare nan/inf for non-finite f32/f64 values;
            # quote them so the line is valid JSON, then normalise to a
            # special-value category (NaN payloads are not comparable anyway).
            fixed = SPECIAL_TOKEN_RE.sub(r'\1"\2"\3', line)
            try:
                out.append(json.loads(fixed))
            except json.JSONDecodeError:
                out.append({"layer": "unparsed", "raw": line})
    return out


def load_harness(path: Path) -> dict[int, dict]:
    records: dict[int, dict] = {}
    for obj in read_jsonl(path):
        seq = obj.get("seq")
        if seq is None:
            continue
        rec = records.setdefault(seq, {"callbacks": []})
        if obj.get("event") == "call":
            rec["call"] = {
                "seq": seq,
                "case": obj.get("case"),
                "fn": obj.get("fn"),
                "fn_id": obj.get("fn_id"),
                "args": [norm_harness_value(v) for v in obj.get("args", [])],
                "ret": norm_harness_value(obj.get("ret", {"kind": "void"})),
                "status": obj.get("status", 0),
            }
        elif obj.get("event") == "callback":
            rec["callbacks"].append(
                {
                    "index": obj.get("index"),
                    "proto": obj.get("proto"),
                    "proto_name": obj.get("proto_name"),
                    "args": [norm_harness_value(v) for v in obj.get("args", [])],
                    "ret": norm_harness_value(obj.get("ret", {"kind": "void"})),
                }
            )
    for rec in records.values():
        rec["callbacks"].sort(key=lambda x: x.get("index", 0))
    return records


def fn_meta(api: dict) -> dict[int, dict]:
    return {f["fn_id"]: f for f in api["funcs"]}


def callback_indices(fn: dict) -> set[int]:
    return {i for i, a in enumerate(fn["args"]) if a["kind"] == "callback"}


def normalize_layer_call(obj: dict, fn: dict) -> dict:
    cbidx = callback_indices(fn)
    args = []
    for i, v in enumerate(obj.get("args") or []):
        if i in cbidx:
            a = fn["args"][i]
            args.append({"kind": "callback", "proto": a["proto"]})
        else:
            args.append(norm_layer_value(v))
    return {
        "fn": obj.get("fn"),
        "fn_id": obj.get("fn_id"),
        "args": args,
        "ret": norm_layer_value(obj.get("ret") or {"kind": "void"}),
        "status": obj.get("status", 0),
        "request_id": obj.get("request_id"),
        "lib_status": obj.get("lib_status"),
    }


def load_layers(path: Path, api: dict) -> tuple[list[dict], list[dict]]:
    metas = fn_meta(api)
    proxy: list[dict] = []
    server: list[dict] = []
    for obj in read_jsonl(path):
        layer = obj.get("layer")
        if layer not in ("proxy-c", "server-c"):
            continue
        fid = obj.get("fn_id")
        fn = metas.get(fid)
        if fn is None:
            continue
        if layer == "proxy-c":
            # T01 emits one line from be_client_call (fn="") and one from the
            # generated wrapper (fn=<name>).  Keep the wrapper line only.
            if not obj.get("fn"):
                continue
            proxy.append(normalize_layer_call(obj, fn))
        else:
            server.append(normalize_layer_call(obj, fn))
    return proxy, server


def correlate(bridge: dict[int, dict], proxy: list[dict],
              server: list[dict]) -> tuple[dict[int, dict], list[str]]:
    """Attach server/proxy layer records to bridge call seqs by call order."""
    notes: list[str] = []
    layers: dict[int, dict] = {}
    pi = 0
    si = 0
    seqs = sorted(bridge)
    for seq in seqs:
        call = bridge[seq].get("call")
        if not call:
            continue
        fn = call["fn"]
        fid = call["fn_id"]
        # next proxy-c line for this fn
        while pi < len(proxy) and proxy[pi].get("fn_id") != fid:
            notes.append(
                f"unmatched proxy-c line at index {pi}: fn_id="
                f"{proxy[pi].get('fn_id')} while expecting {fid}"
            )
            pi += 1
        if pi < len(proxy):
            layers.setdefault(seq, {})["proxy"] = proxy[pi]
            pi += 1
        if fn not in PROXY_LOCAL_ONLY:
            while si < len(server) and server[si].get("fn_id") != fid:
                notes.append(
                    f"unmatched server-c line at index {si}: fn_id="
                    f"{server[si].get('fn_id')} while expecting {fid}"
                )
                si += 1
            if si < len(server):
                layers.setdefault(seq, {})["server"] = server[si]
                si += 1
    if pi != len(proxy):
        notes.append(f"{len(proxy) - pi} trailing proxy-c line(s)")
    if si != len(server):
        notes.append(f"{len(server) - si} trailing server-c line(s)")
    return layers, notes


def short(v) -> str:
    s = json.dumps(v, ensure_ascii=True, separators=(",", ":"))
    return s if len(s) <= 180 else s[:177] + "..."


def diff_value(path: str, expected, actual, out: list[dict], limit: int) -> None:
    if len(out) >= limit:
        return
    if type(expected) is not type(actual) and not (
        isinstance(expected, (int, float)) and isinstance(actual, (int, float))
    ):
        out.append({"field": path, "expected": expected, "actual": actual})
        return
    if isinstance(expected, dict):
        keys = set(expected) | set(actual)
        for k in sorted(keys):
            if len(out) >= limit:
                return
            if k not in expected or k not in actual:
                out.append(
                    {"field": f"{path}.{k}",
                     "expected": expected.get(k, "<missing>"),
                     "actual": actual.get(k, "<missing>")}
                )
            else:
                diff_value(f"{path}.{k}", expected[k], actual[k], out, limit)
        return
    if isinstance(expected, list):
        if len(expected) != len(actual):
            out.append(
                {"field": f"{path}.length",
                 "expected": len(expected), "actual": len(actual)}
            )
            return
        for i, (e, a) in enumerate(zip(expected, actual)):
            diff_value(f"{path}[{i}]", e, a, out, limit)
        return
    if expected != actual:
        out.append({"field": path, "expected": expected, "actual": actual})


def compare_records(seq: int, case: str, fn: str, expected: dict, actual: dict,
                    layer: str, limit: int) -> list[dict]:
    diffs: list[dict] = []
    diff_value(f"{layer}", expected, actual, diffs, limit)

    def tag(d: dict) -> dict:
        d = dict(d)
        d.update({"seq": seq, "case": case, "fn": fn, "layer": layer})
        return d

    return [tag(d) for d in diffs]


def strip_control_ret(rec: dict, fn_name: str) -> dict:
    if fn_name not in CONTROL_ONLY_RET:
        return rec
    r = dict(rec)
    r["ret"] = {"kind": "control"}
    return r


def compare_all(bridge: dict[int, dict], direct: dict[int, dict],
                layers: dict[int, dict], api: dict, max_diffs: int = 40):
    metas = fn_meta(api)
    diffs: list[dict] = []
    checked = 0
    control = 0
    callback_events = 0
    for seq in sorted(set(bridge) | set(direct)):
        if len(diffs) >= max_diffs:
            break
        b = bridge.get(seq)
        d = direct.get(seq)
        if not b or not d or "call" not in b or "call" not in d:
            diffs.append(
                {"seq": seq, "field": "record",
                 "expected": "call present", "actual": "missing"}
            )
            continue
        bc = b["call"]
        dc = d["call"]
        fn_name = bc["fn"]
        if bc["fn"] != dc["fn"] or bc["fn_id"] != dc["fn_id"]:
            diffs.append(
                {"seq": seq, "case": bc.get("case"), "fn": fn_name,
                 "field": "function",
                 "expected": (dc["fn"], dc["fn_id"]),
                 "actual": (bc["fn"], bc["fn_id"])}
            )
            continue
        checked += 1
        if fn_name in CONTROL_ONLY_RET:
            control += 1
        layer = layers.get(seq, {})
        # direct vs bridge caller-visible values
        dexp = strip_control_ret(dc, fn_name)
        bexp = strip_control_ret(bc, fn_name)
        diffs.extend(
            compare_records(seq, bc.get("case"), fn_name,
                            {"args": dexp["args"], "ret": dexp["ret"],
                             "status": dexp["status"]},
                            {"args": bexp["args"], "ret": bexp["ret"],
                             "status": bexp["status"]},
                            "bridge-vs-direct", max_diffs - len(diffs))
        )
        # server-c vs direct (what the x86 library actually saw)
        if "server" in layer and fn_name not in PROXY_LOCAL_ONLY:
            sv = strip_control_ret(layer["server"], fn_name)
            diffs.extend(
                compare_records(seq, bc.get("case"), fn_name,
                                {"args": dexp["args"], "ret": dexp["ret"]},
                                {"args": sv["args"], "ret": sv["ret"]},
                                "server-vs-direct", max_diffs - len(diffs))
            )
        # proxy-c vs server-c (wire round-trip)
        if "proxy" in layer and "server" in layer and fn_name not in PROXY_LOCAL_ONLY:
            pv = layer["proxy"]
            sv = strip_control_ret(layer["server"], fn_name)
            diffs.extend(
                compare_records(seq, bc.get("case"), fn_name,
                                {"args": sv["args"], "ret": sv["ret"]},
                                {"args": pv["args"], "ret": pv["ret"]},
                                "proxy-vs-server", max_diffs - len(diffs))
            )
        # proxy-c vs bridge harness (caller-visible round-trip)
        if "proxy" in layer:
            pv = strip_control_ret(layer["proxy"], fn_name)
            diffs.extend(
                compare_records(seq, bc.get("case"), fn_name,
                                {"args": bexp["args"], "ret": bexp["ret"]},
                                {"args": pv["args"], "ret": pv["ret"]},
                                "proxy-vs-bridge", max_diffs - len(diffs))
            )
        # ordered callback events (direct C trampolines vs bridge callbacks)
        dcbs = d.get("callbacks", [])
        bcbs = b.get("callbacks", [])
        callback_events += len(dcbs)
        if len(dcbs) != len(bcbs):
            diffs.append(
                {"seq": seq, "case": bc.get("case"), "fn": fn_name,
                 "layer": "callbacks", "field": "callbacks.length",
                 "expected": len(dcbs), "actual": len(bcbs)}
            )
        else:
            for i, (e, a) in enumerate(zip(dcbs, bcbs)):
                diffs.extend(
                    compare_records(seq, bc.get("case"), fn_name,
                                    {"proto": e["proto"], "args": e["args"],
                                     "ret": e["ret"]},
                                    {"proto": a["proto"], "args": a["args"],
                                     "ret": a["ret"]},
                                    f"callbacks[{i}]",
                                    max_diffs - len(diffs))
                )
    return {
        "diffs": diffs[:max_diffs],
        "checked": checked,
        "control_only": control,
        "callback_events": callback_events,
        "truncated": len(diffs) >= max_diffs,
    }


def main(argv: list[str]) -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--direct", type=Path, required=True)
    ap.add_argument("--bridge", type=Path, required=True)
    ap.add_argument("--combined", type=Path)
    ap.add_argument("--api", type=Path, default=DEFAULT_API)
    ap.add_argument("--json", action="store_true")
    ap.add_argument("--max-diffs", type=int, default=40)
    args = ap.parse_args(argv)

    api = json.loads(args.api.read_text(encoding="utf-8"))
    direct = load_harness(args.direct)
    bridge = load_harness(args.bridge)
    layers: dict[int, dict] = {}
    notes: list[str] = []
    if args.combined and args.combined.exists():
        proxy, server = load_layers(args.combined, api)
        layers, notes = correlate(bridge, proxy, server)
    result = compare_all(bridge, direct, layers, api, args.max_diffs)
    result["notes"] = notes
    result["equivalent"] = not result["diffs"]
    if args.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        print(
            f"compare: {result['checked']} calls, "
            f"{result['callback_events']} callback events, "
            f"{len(result['diffs'])} diff(s)"
        )
        for d in result["diffs"]:
            print(
                f"  seq={d.get('seq')} fn={d.get('fn')} "
                f"{d.get('layer', '')} {d.get('field')}: "
                f"expected={short(d.get('expected'))} "
                f"actual={short(d.get('actual'))}"
            )
    return 0 if result["equivalent"] else 1


if __name__ == "__main__":
    raise SystemExit(main(sys.argv[1:]))
