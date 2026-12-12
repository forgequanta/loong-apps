#!/usr/bin/env bash
#
# T03: run generated/proxy_exports.c against a tiny fake proxy runtime.
#
# Two artefacts are produced:
#   1. a host-native executable (loongarch64) that calls the generated wrappers
#      and asserts encoding/decoding, special-first ordering, failure returns
#      and the callback-invoke decoders;
#   2. a shared object linked with -Wl,--no-undefined to prove the generated
#      code only needs the frozen interface, then checked with nm through
#      tools/check_symbols.py for >= 385 exported browser_engine_* symbols.
#
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
cd "$ROOT"

TMP=$(mktemp -d "${TMPDIR:-/tmp/opencode}/be-T03-proxy-XXXXXX")
trap 'rm -rf "$TMP"' EXIT

command -v "${ZIG:-zig}" >/dev/null 2>&1 || { echo "zig not found" >&2; exit 77; }
ZIG=${ZIG:-zig}
TARGET=loongarch64-linux-gnu
FLAGS=(-std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT")

echo "== link + run runtime_proxy_driver"
"$ZIG" cc -target "$TARGET" "${FLAGS[@]}" \
    -o "$TMP/runtime_proxy_driver" \
    tests/unit/codegen/runtime_proxy_driver.c \
    generated/proxy_exports.c \
    tests/unit/codegen/fake_proxy_runtime.c
"$TMP/runtime_proxy_driver"

echo "== link proxy .so with --no-undefined"
"$ZIG" cc -target "$TARGET" "${FLAGS[@]}" -fPIC -shared -Wl,--no-undefined \
    -o "$TMP/libproxy-test.so" \
    generated/proxy_exports.c \
    tests/unit/codegen/fake_proxy_runtime.c

COUNT=$(nm -D --defined-only "$TMP/libproxy-test.so" \
        | awk '$3 ~ /^browser_engine_/ {print $3}' | sort -u | wc -l)
echo "   browser_engine_* exports: $COUNT"
if [[ "$COUNT" -lt 385 ]]; then
  echo "expected >= 385 exported symbols, got $COUNT" >&2
  exit 1
fi

echo "== tools/check_symbols.py --so (nm path)"
python3 tools/check_symbols.py --so "$TMP/libproxy-test.so" --quiet

echo "proxy runtime: ok"
