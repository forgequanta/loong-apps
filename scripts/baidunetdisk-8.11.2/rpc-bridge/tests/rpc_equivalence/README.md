# tests/rpc_equivalence — T18 rpcprobe substrate

This directory is owned by T18. Phase 1 (current) builds and validates the
**test substrate**: an x86_64 ABI mock library plus a generated case
catalogue. Phase 2 adds the trace comparison harness once T01/T02/T03/T04/T06
provide `BE_TRACE` and the bridge runtime.

Nothing here needs Electron, a display, login, the real libbrowserengine, or
the network.

## Layout

| path | purpose |
| --- | --- |
| `../../tools/gen_mock_abi.py` | generates `tests/mock/mock_abi.c` from `common/api.json` |
| `../../tests/mock/mock_abi.c` | generated x86_64 mock (385 exports) |
| `../../tests/mock/mock_abi_build.sh` | builds `tests/mock/build/libmockabi.so` |
| `../../tools/gen_cases.py` | generates / checks `tests/cases/T18/*.json` |
| `direct_selftest.c` | x86_64 `dlopen` harness for the mock |
| `test_mock_abi.py` | substrate self-check (build, symbols, callbacks, determinism) |
| `test_cases.py` | case schema, coverage, determinism, generator freshness |

Generated binaries live under `tests/mock/build/` and are gitignored.

## Running

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge
export BE_TASK=T18
bash tests/mock/mock_abi_build.sh          # -> tests/mock/build/libmockabi.so
python3 tools/gen_cases.py --out tests/cases/T18
python3 tools/gen_cases.py --check
./tests/run_all.sh --suite rpc_equivalence
```

`run_all.sh` supplies a unique `BE_TEST_TMP`, `HOME`, `XDG_*`. Tests never
write the real HOME or `/opt/baidunetdisk`.

## Case schema (tests/cases/T18/*.json)

Every file is UTF-8 JSON with `schema: 1`, `generator: "tools/gen_cases.py"`,
`kind`, `case`, and `args`.

### `kind: "function"`

```json
{
  "schema": 1,
  "generator": "tools/gen_cases.py",
  "kind": "function",
  "fn": "browser_engine_sharedir_dirsize",
  "fn_id": 3712058540,
  "case": "0",
  "args": [ ...one entry per api.json argument, same order... ]
}
```

`args[i]` variants (the `kind`/`type` always match api.json):

| descriptor | meaning |
| --- | --- |
| `{"kind":"value","type":"i32","value":0}` | scalar / string value |
| `{"kind":"inout","type":"i64","init":-1}` | pointer arg; request carries `init`, response carries the updated value |
| `{"kind":"string_array","count_arg":2,"values":["a","bb"]}` | `char**` plus the length argument at index `count_arg`; the generator also writes `len(values)` into that value argument |
| `{"kind":"ptr","value":null}` | `void*`; always null (INTERFACES.md §4.5) |
| `{"kind":"callback","proto":3174877388,"proto_name":"...","invoke":true}` | callback function pointer; `invoke:true` means the callee must actually call it |

Optional fields on callback-focused cases:
`"focus":"callback"`, `"callback_arg":<index>`.

Strings are JSON strings. Floats are either JSON numbers (`-0.0` is kept as a
negative zero) or one of the strings `"nan"`, `"inf"`, `"-inf"`. `u64` values
larger than 2^53 are written as JSON integers; readers must parse them with
arbitrary precision (`strtoull`, Python int), never as a double.

Embedded NUL: `"nul\u0000inside"` is intentionally present to prove that both
paths agree at the C ABI boundary. A `const char*` argument is NUL-terminated,
so the mock observes only the prefix before the first NUL; this is expected and
identical on both paths.

### `kind: "callback_proto"`

One case per proto (143), including the two protos no function references
(`browserEngineBackupDirStateCallback`, `sestonDragCallback`):

```json
{
  "schema": 1,
  "kind": "callback_proto",
  "proto": 4005943242,
  "proto_name": "sestonDragCallback",
  "case": "0",
  "args": []
}
```

These exercise the callback signature/argument encoding directly. A phase-2
runner that can only call exported functions should report them as
"callback-ABI only", not as bridge failures.

### Naming

```
<fn_name>__<n>.json          function cases, n = 0..N-1
<fn_name>__cb<arg_index>.json callback-focused case
proto__<proto_name>__0.json  callback-proto case
```

Names are sorted and stable; `--check` requires an exact file set (no stale
files) and byte-identical contents.

## Mock behaviour contract (what "expected" means in phase 2)

`tests/mock/mock_abi.c` is a pure ABI mock, not a business emulator.

* Every result is a deterministic function of `(fn_id, argument values,
  initial inout values, callback return values)`. There is no time,
  randomness, environment, or global mutable state.
* Integer/bool returns are FNV-1a folds of the observed inputs.
* `FreeStr` returns are `malloc()`ed strings of the form
  `mock-freestr:<fn>:<16-hex-hash>[:<first 96 chars of first string arg>]`.
  The caller frees them with libc `free`.
* The one plain `string` return (`browser_engine_get_version`) uses a
  thread-local buffer of the form
  `mock-string:<fn>:<16-hex-hash>[:<string arg>]`. It must **never** be freed.
* `inout` write-back is deterministic: integers add a hash-derived delta
  (unsigned arithmetic, no signed overflow), `bool` flips, `f64` adds 1.25 and
  maps NaN to `-0.0`. The updated value is folded into the return hash.
* Callbacks are invoked through the real C function pointer with the proto
  signature. Arguments are deterministic (`ch` derived from the running hash
  and proto id); string arguments look like `mock-cb:<proto_id>:<rep>:<hex>`.
  Each callback is called once, or **twice** for functions whose name contains
  `file_list`, `get_list`, `search`, `scan`, `dirsize`, or `page` (multi-page
  style). The string-returning `browserEnginePlayerBufCallback` result is
  folded into the return hash but never freed (the callback owns it).
* `void*` is opaque and always null in generated cases.

Phase 2 therefore compares the **direct** transcript against the **bridge**
transcript; it does not compare against a separate expected-value table. The
mock is the shared oracle on both sides.

## Phase 2 — implemented rpcprobe

The comparison harness now lives in `tools/rpcprobe/*` and consumes the §8
JSONL trace from T01/T02 (`BE_TRACE_FILE`):

```bash
export BE_TASK=T18
./build.sh --full --out build/T18-full
tools/rpcprobe/rpcprobe selftest
tools/rpcprobe/rpcprobe suite --cases tests/cases/T18 --lib mock --out build/T18/rpcprobe
tools/rpcprobe/rpcprobe suite --cases tests/cases/T18 --lib real --out build/T18/rpcprobe/real
./tests/run_all.sh --suite rpc_equivalence
```

Exit codes: `0` equivalent, `1` mismatch (minimal `seq/fn/field/expected/actual`
repro), `2` tool/environment error. `--json` emits the full result.

Outputs per run: `manifest.json`, `trace_direct.jsonl`, `trace_bridge.jsonl`,
`trace_all.jsonl` (combined `server-c`/`proxy-c`/wire), `result.json`, plus a
cached `direct_harness` binary. All under `build/` (gitignored).

Test files in this directory:

| file | what it proves |
| --- | --- |
| `test_cases.py` | generated case schema/coverage/determinism (phase 1) |
| `test_mock_abi.py` | x86_64 mock architecture/symbols/callback determinism (phase 1) |
| `test_rpcprobe.py` | full mock matrix + mandatory perturbation selftest |
| `test_rpcprobe_real.py` | optional real-library subset (SKIP if unavailable) |

Full mock result (2026-12-12): **1471 function cases, 385/385 functions,
141/143 protos end-to-end (2 unused by any function), 1200 callback events,
0 diffs**. `browser_engine_free` is compared as a control (`args`/status only;
ret is a bridge-local ownership operation). The two unbound protos
(`browserEngineBackupDirStateCallback`, `sestonDragCallback`) are covered by
`callback_proto` cases and T04 closures but cannot be invoked by any library
function.

Real-library subset: `get_version` and `get_param_by_id(0)` match exactly.
`encrypt`/`decrypt`/`get_cmdline` return `NULL` FreeStr before `global_init`;
the proxy adapter materialises an empty string instead of `NULL`. rpcprobe
reports this as a real difference (minimal repro), does not patch T06, and
the optional test exits 77 after reporting it.
