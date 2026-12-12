#!/usr/bin/env bash
#
# T03: the generated sources must compile cleanly for BOTH frozen targets with
# full warnings.  This is stricter than ./build.sh --codegen-only (which keeps
# -Wno-unused-parameter): we want -Wall -Wextra -Werror clean code.
#
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
cd "$ROOT"

TMP=$(mktemp -d "${TMPDIR:-/tmp/opencode}/be-T03-compile-XXXXXX")
trap 'rm -rf "$TMP"' EXIT

command -v "${ZIG:-zig}" >/dev/null 2>&1 || { echo "zig not found" >&2; exit 77; }
ZIG=${ZIG:-zig}

CFLAGS=(-std=c11 -O2 -Wall -Wextra -Werror -I"$ROOT")
PROXY_TARGET=loongarch64-linux-gnu
SERVER_TARGET=x86_64-linux-gnu.2.28

echo "== proxy_exports.c (loongarch64, -Werror)"
"$ZIG" cc -target "$PROXY_TARGET" "${CFLAGS[@]}" -DBE_PROXY \
    -c -o "$TMP/proxy.o" generated/proxy_exports.c

echo "== server_dispatch.c (x86_64, -Werror)"
"$ZIG" cc -target "$SERVER_TARGET" "${CFLAGS[@]}" -DBE_SERVER \
    -c -o "$TMP/server.o" generated/server_dispatch.c

echo "== trace-disabled build (both targets)"
"$ZIG" cc -target "$PROXY_TARGET" "${CFLAGS[@]}" -DBE_PROXY -DBE_TRACE_DISABLED \
    -c -o "$TMP/proxy-notrace.o" generated/proxy_exports.c
"$ZIG" cc -target "$SERVER_TARGET" "${CFLAGS[@]}" -DBE_SERVER -DBE_TRACE_DISABLED \
    -c -o "$TMP/server-notrace.o" generated/server_dispatch.c

echo "== generated headers standalone (both targets)"
for h in generated/fn_ids.h generated/callbacks.h; do
  for target in "$PROXY_TARGET" "$SERVER_TARGET"; do
    if [[ "$target" == "$PROXY_TARGET" ]]; then def=-DBE_PROXY; else def=-DBE_SERVER; fi
    printf '#include "%s"\nint be_probe(void){return 0;}\n' "$h" >"$TMP/one.c"
    "$ZIG" cc -target "$target" "${CFLAGS[@]}" "$def" -c -o "$TMP/one.o" "$TMP/one.c"
  done
done

echo "compile: ok"
