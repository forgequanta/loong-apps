#!/usr/bin/env bash
#
# T03: run generated/server_dispatch.c against a tiny fake server runtime.
#
# The dispatcher is plain C: compile it for the host (loongarch64) with
# -DBE_SERVER and execute it.  This exercises every dispatch shape:
#   - exact dlsym pointer cast + call
#   - arena NUL-termination of non-NUL wire strings
#   - callback token -> native pointer materialization (T04 hook)
#   - inout write-back into the argument vector
#   - FreeStr copy+free, borrowed plain-string return
#   - special-first ordering, missing symbol, unknown fn, argc mismatch
#   - be_generated_make_closure weak stub
# A second link for the real x86_64 target with -Wl,--no-undefined proves the
# server side is link-complete there too (execution stays on the host).
#
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../../.." && pwd)
cd "$ROOT"

TMP=$(mktemp -d "${TMPDIR:-/tmp/opencode}/be-T03-server-XXXXXX")
trap 'rm -rf "$TMP"' EXIT

command -v "${ZIG:-zig}" >/dev/null 2>&1 || { echo "zig not found" >&2; exit 77; }
ZIG=${ZIG:-zig}
FLAGS=(-std=c11 -O1 -g -Wall -Wextra -Werror -I"$ROOT")

echo "== link + run runtime_server_driver (host, -DBE_SERVER)"
"$ZIG" cc -target loongarch64-linux-gnu "${FLAGS[@]}" -DBE_SERVER \
    -o "$TMP/runtime_server_driver" \
    tests/unit/codegen/runtime_server_driver.c \
    generated/server_dispatch.c \
    tests/unit/codegen/fake_server_runtime.c
"$TMP/runtime_server_driver"

echo "== link x86_64 dispatch .so with --no-undefined"
"$ZIG" cc -target x86_64-linux-gnu.2.28 "${FLAGS[@]}" -DBE_SERVER \
    -fPIC -shared -Wl,--no-undefined \
    -o "$TMP/libdispatch-test.so" \
    generated/server_dispatch.c \
    tests/unit/codegen/fake_server_runtime.c

echo "server runtime: ok"
