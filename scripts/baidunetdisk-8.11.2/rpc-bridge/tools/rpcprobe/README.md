# tools/rpcprobe/ — T18

Shared “direct x86 library vs RPC bridge” equivalence checker. Owner: T18.
Other tasks only read/run it; they add cases in `tests/cases/<task>/`.

## Commands

```bash
export BE_TASK=T18

# one function / one case
tools/rpcprobe/rpcprobe check \
  --fn browser_engine_get_param_by_id \
  --case tests/cases/T18/browser_engine_get_param_by_id__0.json \
  --lib mock --out build/T18/rpcprobe/check

# whole case directory (full matrix)
tools/rpcprobe/rpcprobe suite \
  --cases tests/cases/T18 --lib mock --out build/T18/rpcprobe

# real-library subset (auto-selects get_version/get_param_by_id/
# encrypt/decrypt/get_cmdline; temp HOME, no login)
tools/rpcprobe/rpcprobe suite \
  --cases tests/cases/T18 --lib real --out build/T18/rpcprobe/real

# keep the three trace files for one case
tools/rpcprobe/rpcprobe trace --fn <name> --case <json> --out build/T18/trace

# callback-ABI / regeneration / negative self-test
tools/rpcprobe/rpcprobe gen-cases --out tests/cases/T18
tools/rpcprobe/rpcprobe gen-cases --check
tools/rpcprobe/rpcprobe selftest
```

Exit codes: `0` equivalent/ok, `1` mismatch (minimal repro printed),
`2` tool/environment error.

Every run creates a unique temp HOME/XDG/socket under `$TMPDIR`
(`/tmp/opencode` by default), starts and stops its own `be-server` through the
proxy lifecycle, never starts Electron, never needs `DISPLAY`, and never
writes the real HOME or `/opt`.

`--full DIR` (or `BE_FULL_DIR`) selects the build to load; default
`build/T18-full` from `./build.sh --full --out build/T18-full`.
`--json` prints the machine-readable result; `--max-diffs N` bounds output.
`--fast N` runs only the first N selected function cases (development only;
acceptance uses the full run).

## Files

| file | purpose |
| --- | --- |
| `rpcprobe` | CLI (this directory) |
| `gen_direct_harness.py` | emits the x86_64 C direct harness (typed call sites + callback trampolines) |
| `bridge_harness.py` | loong64 ctypes harness loading `libbrowserengine-proxy.so` |
| `../compare_trace.py` | canonicalisation + three-layer comparison |

## Layers

`rpcprobe suite` produces, per case:

* `trace_direct.jsonl` — x86_64 harness, `dlopen()`s the library directly;
* `trace_bridge.jsonl` — loong64 ctypes caller-visible args/ret/inout and
  ordered callback events;
* `trace_all.jsonl` — the combined `BE_TRACE_FILE`: `server-c` (what the x86
  server passed to the same library) + `proxy-c` (wire decode) + wire layers.

`compare_trace.py` normalises all of them to one value schema and compares:
direct ↔ server-c ↔ proxy-c, plus direct ↔ bridge callback event lists.
String values compare as exact bytes (hex) and length; f32/f64 compare as IEEE
bit patterns (NaN unified, `-0.0` distinct); pointers compare null/non-null;
callback tokens/addresses are never compared, only proto/order/args.

## Negative self-test

`rpcprobe selftest` runs a small baseline, then re-runs with one argument
intentionally corrupted (`--perturb SEQ:ARG:MODE`), requires exit 1 with a
minimal repro (`seq`, `fn`, `field`, `expected`, `actual`), then restores and
requires exit 0. Without this, the tool is not accepted.

## Case ownership

`tests/cases/T18/*` is T18-owned (default/full matrix). Other tasks may add
`tests/cases/<task-id>/*` and call:

```bash
tools/rpcprobe/rpcprobe suite --cases tests/cases/T11 --lib mock --out build/T11/rpcprobe
```
