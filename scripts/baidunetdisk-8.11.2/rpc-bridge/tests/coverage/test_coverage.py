#!/usr/bin/env python3
"""T17: verify the coverage matrix checker itself.

Runs the committed ``--check`` and exercises each negative invariant in
memory: missing/duplicated functions, a P0 without T18 or E2E evidence, an
unknown degradation reference, and a wrong 385-function count.
"""

from __future__ import annotations

import copy
import subprocess
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))

import check_coverage as C  # noqa: E402


def fail(msg: str) -> None:
    print(f"FAIL: {msg}", file=sys.stderr)
    raise SystemExit(1)


def expect_errors(errors: list[str], needle: str, label: str) -> None:
    if not any(needle in err for err in errors):
        fail(f"{label}: expected an error containing {needle!r}; got {errors!r}")


def main() -> int:
    # 1. committed matrix + real invariants -------------------------------
    p = subprocess.run(
        [sys.executable, str(HERE / "check_coverage.py"), "--check"],
        cwd=C.ROOT,
        text=True,
        capture_output=True,
    )
    if p.returncode != 0:
        fail(f"--check failed:\n{p.stdout}{p.stderr}")

    api = C.load_api()
    cases = C.load_case_funcs()
    degs = C.load_degradations()
    matrix = C.build_matrix(api)

    if len(matrix) != C.EXPECTED_FUNCS:
        fail(f"derived {len(matrix)} rows, expected {C.EXPECTED_FUNCS}")
    if len(api["funcs"]) != C.EXPECTED_FUNCS:
        fail("api.json count changed")
    if len(api["protos"]) != C.EXPECTED_PROTOS:
        fail("api.json proto count changed")

    if C.validate(matrix, api, cases, degs):
        fail(f"valid matrix rejected: {C.validate(matrix, api, cases, degs)}")

    # 2. deterministic, sorted generation --------------------------------
    again = C.build_matrix(api)
    if matrix != again:
        fail("matrix derivation is not deterministic")
    if [r["fn_id"] for r in matrix] != sorted(r["fn_id"] for r in matrix):
        fail("matrix is not sorted by fn_id")
    if C.render(matrix, api) != C.render(again, api):
        fail("rendered document is not deterministic")

    # 3. (a) missing / duplicated function -------------------------------
    missing = matrix[:-1]
    expect_errors(C.validate(missing, api, cases, degs), "expected 385", "missing")
    expect_errors(C.validate(missing, api, cases, degs), "missing functions", "missing")

    duplicated = matrix + [copy.deepcopy(matrix[0])]
    expect_errors(
        C.validate(duplicated, api, cases, degs),
        "duplicate",
        "duplicate",
    )

    # 4. (b) P0 without a T18 case and without an E2E marker -------------
    p0 = next(row for row in matrix if row["priority"] == "P0")
    gapped = copy.deepcopy(matrix)
    for row in gapped:
        if row["fn_id"] == p0["fn_id"]:
            row["verification"] = "not applicable"
    gap_cases = set(cases)
    gap_cases.discard(p0["name"])
    expect_errors(
        C.validate(gapped, api, gap_cases, degs),
        "P0 gap",
        "P0 gap",
    )

    # 5. (c) unknown degradation -----------------------------------------
    bad_deg = copy.deepcopy(matrix)
    bad_deg[0]["notes"] = "D99 (docs/rpc-bridge/degradations/T99.md)"
    expect_errors(
        C.validate(bad_deg, api, cases, degs),
        "unknown degradation D99",
        "unknown degradation",
    )

    # 6. (d) count differs from 385 --------------------------------------
    expect_errors(
        C.validate(matrix, api, cases, degs, expected_funcs=386),
        "expected 386",
        "count",
    )

    # 7. committed table duplicate/missing rows are rejected -------------
    committed = C.DOC_PATH.read_text(encoding="utf-8")
    rows = C.parse_committed(committed)[0]
    if len(rows) != C.EXPECTED_FUNCS:
        fail(f"committed table has {len(rows)} rows")
    text_missing = committed.replace(
        next(line for line in committed.splitlines() if f"`{p0['name']}`" in line) + "\n",
        "",
        1,
    )
    expect_errors(
        C.validate_committed(text_missing, matrix),
        "expected 385",
        "committed missing row",
    )

    # 8. P0 coverage is non-trivial and D01 is attached where it matters --
    p0_rows = [r for r in matrix if r["priority"] == "P0"]
    if not p0_rows:
        fail("no P0 functions classified")
    if not all("T18 equivalence" in r["verification"] for r in p0_rows):
        fail("a P0 row is missing T18 equivalence evidence")
    gi = next(r for r in matrix if r["name"] == "browser_engine_global_init")
    if "D01" not in gi["notes"]:
        fail("D01 is not attached to browser_engine_global_init")

    print(
        "coverage selftest: ok "
        f"({len(matrix)} functions, P0 {len(p0_rows)}, "
        f"D01 on browser_engine_global_init)"
    )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
