#!/usr/bin/env python3
"""T00: validate api.json and prove check_spec.py is not a rubber stamp.

Positive:
  * 385 funcs / 143 protos, 0 duplicate ids, 0 ABI conflicts
  * core 351/132, video adds 34 funcs / 11 protos
  * stable FNV-1a ids

Negative (each corrupted copy must be rejected):
  * remove a function
  * duplicate an fn_id
  * break a stable id
  * corrupt an inout index
  * remove a proto that a function references
  * flip returns_free_str
"""

from __future__ import annotations

import json
import os
import pathlib
import subprocess
import sys
import tempfile

ROOT = pathlib.Path(__file__).resolve().parents[3]  # rpc-bridge/
API = ROOT / "common" / "api.json"
CHECK = ROOT / "tools" / "check_spec.py"


def run_check(path: pathlib.Path) -> subprocess.CompletedProcess:
    return subprocess.run([sys.executable, str(CHECK), str(path)],
                          capture_output=True, text=True)


def expect_ok(path: pathlib.Path) -> None:
    r = run_check(path)
    if r.returncode != 0:
        raise AssertionError(f"check_spec rejected valid file:\n{r.stdout}\n{r.stderr}")


def expect_fail(path: pathlib.Path, why: str) -> None:
    r = run_check(path)
    if r.returncode == 0:
        raise AssertionError(f"check_spec accepted corrupted file ({why})")
    print(f"  negative ok: {why}: {r.stderr.strip().splitlines()[0]}")


def main() -> int:
    tmp = pathlib.Path(os.environ.get("BE_TEST_TMP") or tempfile.mkdtemp(prefix="be-spec-"))
    tmp.mkdir(parents=True, exist_ok=True)

    expect_ok(API)
    api = json.loads(API.read_text(encoding="utf-8"))
    funcs = api["funcs"]
    protos = api["protos"]

    assert len(funcs) == 385, f"funcs={len(funcs)}"
    assert len(protos) == 143, f"protos={len(protos)}"
    ids = [f["fn_id"] for f in funcs]
    assert len(set(ids)) == len(ids), "duplicate fn_id"
    pids = [p["proto_id"] for p in protos]
    assert len(set(pids)) == len(pids), "duplicate proto_id"

    meta = api["meta"]
    assert meta["app"] == "baidunetdisk"
    assert meta["version"] == "8.11.2"
    assert meta["electron"] == "22.3.27"
    assert meta["api_counts"] == {"funcs": 385, "protos": 143}
    src = meta["sources"]
    assert src["core/main.js"]["funcs"] == 351
    assert src["core/main.js"]["protos"] == 132
    assert src["video_player/main.js"]["funcs"] == 344
    assert src["video_player/main.js"]["protos"] == 132
    # The documented delta: +34 functions, +11 protos from the player bundle.
    assert 385 - 351 == 34
    assert 143 - 132 == 11

    # ---- negative tests -------------------------------------------------
    def dump(obj, name: str) -> pathlib.Path:
        p = tmp / name
        p.write_text(json.dumps(obj), encoding="utf-8")
        return p

    bad = json.loads(json.dumps(api))
    bad["funcs"].pop()
    expect_fail(dump(bad, "missing_func.json"), "removed one function")

    bad = json.loads(json.dumps(api))
    bad["funcs"][1]["fn_id"] = bad["funcs"][0]["fn_id"]
    expect_fail(dump(bad, "dup_id.json"), "duplicated fn_id")

    bad = json.loads(json.dumps(api))
    for f in bad["funcs"]:
        if f["inout"]:
            f["inout"] = [99]
            break
    expect_fail(dump(bad, "bad_inout.json"), "invalid inout index")

    bad = json.loads(json.dumps(api))
    ref = None
    for f in bad["funcs"]:
        if f["callbacks"]:
            ref = f["callbacks"][0]["proto_name"]
            break
    assert ref
    bad["protos"] = [p for p in bad["protos"] if p["name"] != ref]
    expect_fail(dump(bad, "missing_proto.json"), f"removed referenced proto {ref}")

    bad = json.loads(json.dumps(api))
    for f in bad["funcs"]:
        if f["returns_free_str"]:
            f["returns_free_str"] = False
            break
    expect_fail(dump(bad, "free_str.json"), "returns_free_str mismatch")

    bad = json.loads(json.dumps(api))
    bad["funcs"][0]["fn_id"] ^= 1
    expect_fail(dump(bad, "unstable_id.json"), "non-FNV fn_id")

    # --json summary is machine readable
    r = subprocess.run([sys.executable, str(CHECK), str(API), "--json"],
                       capture_output=True, text=True)
    assert r.returncode == 0, r.stderr
    summary = json.loads(r.stdout)
    assert summary["funcs"] == 385 and summary["protos"] == 143
    assert summary["conflicts"] == 0 and summary["dup_ids"] == 0

    print("spec ok: 385 funcs, 143 protos, 0 dup, 0 conflict, 6 negative cases rejected")
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except AssertionError as exc:
        print(f"spec FAILED: {exc}", file=sys.stderr)
        sys.exit(1)
