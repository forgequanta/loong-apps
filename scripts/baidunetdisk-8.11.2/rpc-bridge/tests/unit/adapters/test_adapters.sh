#!/usr/bin/env bash
#
# tests/unit/adapters/test_adapters.sh -- T06 special-type adapter suite.
#
# Builds and runs:
#   1. tests/mock/mock_adapters.c          (x86_64 shared library)
#   2. proxy adapter harness               (loongarch64, real proxy/values.c +
#                                           generated/proxy_exports.c + fakes)
#   3. server adapter harness              (x86_64, real server/values.c +
#                                           generated/server_dispatch.c + fakes)
# and then statically cross-checks common/api.json against the generated
# wrappers, so coverage cannot silently drift when T03 regenerates.
#
set -euo pipefail

. "$(cd "$(dirname "$0")/../../.." && pwd)/tests/common.sh"

be_init_test adapters
be_require zig python3

ROOT=${BE_ROOT}
OUT="$BE_TEST_TMP/build"
mkdir -p "$OUT"

PROXY_TARGET=${PROXY_TARGET:-loongarch64-linux-gnu}
SERVER_TARGET=${SERVER_TARGET:-x86_64-linux-gnu.2.28}

COMMON_FLAGS=(-std=c11 -O1 -g -Wall -Wextra -Wno-unused-parameter
              -I"$ROOT" -DBE_TRACE_DISABLED)

########################################################################
# 1. static coverage: api.json vs generated wrappers vs this suite
########################################################################
be_log "static coverage check (api.json / generated / mock)"
python3 - "$ROOT" <<'PY'
import json, re, sys, pathlib

root = pathlib.Path(sys.argv[1])
api = json.loads((root / "common/api.json").read_text())

free = [f["name"] for f in api["funcs"] if f["ret"].get("kind") == "free_str"]
plain = [f["name"] for f in api["funcs"]
         if f["ret"].get("kind") == "value" and f["ret"].get("type") == "string"]

assert free, "api.json has no FreeStr-returning functions?"
assert plain == ["browser_engine_get_version"], plain

def sections(path):
    src = (root / path).read_text()
    marks = list(re.finditer(r"/\* (browser_engine_\w+) \(fn_id 0x[0-9A-Fa-f]+\) \*/", src))
    out = {}
    for i, m in enumerate(marks):
        end = marks[i + 1].start() if i + 1 < len(marks) else len(src)
        out[m.group(1)] = src[m.end():end]
    return out

proxy = sections("generated/proxy_exports.c")
server = sections("generated/server_dispatch.c")
mock = (root / "tests/mock/mock_adapters.c").read_text()
harness = (root / "tests/unit/adapters/test_server_adapters.c").read_text()

missing = [n for n in free if n not in proxy]
assert not missing, "FreeStr functions missing from proxy_exports.c: %r" % missing

for n in free:
    body = proxy[n]
    assert "be_adapter_take_free_str(&ret)" in body, \
        "%s: proxy wrapper does not call be_adapter_take_free_str" % n
    assert "be_adapter_string(&ret)" not in body, \
        "%s: FreeStr wrapper wrongly uses be_adapter_string" % n
    # T03's server dispatcher uses its own static copy+free helper today.
    assert "be_gen_take_free_str_value(" in server[n], \
        "%s: server dispatcher does not take/free the FreeStr" % n
    assert ("char *%s(" % n) in mock, "%s: missing in tests/mock/mock_adapters.c" % n
    assert ('"%s"' % n) in harness, "%s: missing from the server table" % n

gv = proxy["browser_engine_get_version"]
assert "be_adapter_string(&ret)" in gv, \
    "get_version: proxy wrapper does not use be_adapter_string"
assert "be_adapter_take_free_str" not in gv, \
    "get_version: plain string must not go through FreeStr"
assert "browser_engine_get_version" in mock and "browser_engine_get_version" in harness

# browser_engine_free must be intercepted on the proxy and guarded on the
# server; the generated proxy wrapper must consult the special registry.
proxy_src = (root / "proxy/adapters.c").read_text()
server_src = (root / "server/adapters.c").read_text()
assert 'BE_REGISTER_SPECIAL("browser_engine_free"' in proxy_src, \
    "proxy/adapters.c does not register the browser_engine_free handler"
assert "be_adapter_free_str_owned" in proxy_src, \
    "proxy/adapters.c is missing the ownership helper"
assert 'BE_REGISTER_SPECIAL("browser_engine_free"' in server_src, \
    "server/adapters.c does not register the browser_engine_free guard"
assert "be_special_try_call" in proxy["browser_engine_free"], \
    "generated browser_engine_free wrapper does not consult specials"
assert "be_client_call" in proxy["browser_engine_free"], \
    "generated browser_engine_free wrapper shape changed unexpectedly"

print("api FreeStr functions: %d" % len(free))
print("plain string returns: %d (%s)" % (len(plain), plain[0]))
print("all FreeStr wrappers route through be_adapter_take_free_str; "
      "get_version routes through be_adapter_string")
print("browser_engine_free intercepted on proxy (local) and guarded on server")
PY

########################################################################
# 2. x86_64 mock library
########################################################################
be_log "build mock adapters library (x86_64)"
zig cc -target "$SERVER_TARGET" "${COMMON_FLAGS[@]}" -fPIC -shared \
    "$ROOT/tests/mock/mock_adapters.c" \
    -o "$OUT/libmock_adapters.so"

########################################################################
# 3. proxy harness (loongarch64, runs natively)
########################################################################
be_log "build proxy adapter harness (loongarch64)"
zig cc -target "$PROXY_TARGET" "${COMMON_FLAGS[@]}" -DBE_PROXY -fPIC \
    -pthread -ldl \
    "$ROOT/proxy/adapters.c" \
    "$ROOT/proxy/values.c" \
    "$ROOT/generated/proxy_exports.c" \
    "$ROOT/tests/unit/adapters/fake_proxy_runtime.c" \
    "$ROOT/tests/unit/adapters/fake_special_registry.c" \
    "$ROOT/tests/unit/adapters/alloc_probe.c" \
    "$ROOT/tests/unit/adapters/test_util.c" \
    "$ROOT/tests/unit/adapters/test_proxy_adapters.c" \
    -o "$OUT/test_proxy_adapters"

be_log "run proxy adapter harness"
"$OUT/test_proxy_adapters"

########################################################################
# 4. server harness (x86_64, runs through binfmt)
########################################################################
be_log "build server adapter harness (x86_64)"
zig cc -target "$SERVER_TARGET" "${COMMON_FLAGS[@]}" -DBE_SERVER \
    -pthread -ldl \
    "$ROOT/server/adapters.c" \
    "$ROOT/server/values.c" \
    "$ROOT/generated/server_dispatch.c" \
    "$ROOT/tests/unit/adapters/fake_server_env.c" \
    "$ROOT/tests/unit/adapters/fake_special_registry.c" \
    "$ROOT/tests/unit/adapters/alloc_probe.c" \
    "$ROOT/tests/unit/adapters/test_util.c" \
    "$ROOT/tests/unit/adapters/test_server_adapters.c" \
    -o "$OUT/test_server_adapters"

be_log "run server adapter harness"
"$OUT/test_server_adapters" "$OUT/libmock_adapters.so"

be_log "all adapter tests passed"
