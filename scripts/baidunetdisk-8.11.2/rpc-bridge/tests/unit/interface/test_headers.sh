#!/usr/bin/env bash
#
# T00: compile ALL public headers with zig cc for both targets.
#
# zig 0.17.1 has a bug: `zig cc -fsyntax-only` still asks the driver to
# rename an object file that clang never wrote, so it fails with
#   error: failed to rename 'tmp/xxxx.o' ... FileNotFound
# The test probes for that once and falls back to `-c -o <obj>` (a full
# compile, still no link), which validates exactly the same declarations.
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
. "$HERE/../../common.sh"

be_init_test interface_headers
be_require zig

ROOT=$BE_ROOT
PROXY_TARGET=loongarch64-linux-gnu
SERVER_TARGET=x86_64-linux-gnu.2.28
FLAGS=(-std=c11 -Wall -Wextra -Werror -I"$ROOT")

probe="$BE_TEST_TMP/probe.c"
printf 'int be_probe(void){return 0;}\n' >"$probe"
SYNTAX=(-fsyntax-only)
if ! zig cc -target "$PROXY_TARGET" -fsyntax-only "$probe" -o "$BE_TEST_TMP/probe.o" \
      >/dev/null 2>&1; then
  SYNTAX=(-c)
  be_log "zig -fsyntax-only is broken; using -c -o (compile only, no link)"
fi

compile_combined() {
  local target=$1 def=$2 out=$3
  local flags=("${FLAGS[@]}" "$def")
  if [[ "${SYNTAX[0]}" == "-fsyntax-only" ]]; then
    zig cc -target "$target" "${flags[@]}" -fsyntax-only "$HERE/test_headers.c"
  else
    zig cc -target "$target" "${flags[@]}" -c -o "$out" "$HERE/test_headers.c"
  fi
}

be_log "compiling test_headers.c (all headers together)"
compile_combined "$PROXY_TARGET" -DBE_PROXY "$BE_TEST_TMP/all-proxy.o"
compile_combined "$SERVER_TARGET" -DBE_SERVER "$BE_TEST_TMP/all-server.o"

# Each header on its own, so a missing #include cannot hide behind another
# header that happened to be included first.
be_log "compiling each public header separately"
count=0
for h in common/*.h proxy/*.h server/*.h; do
  [[ -f "$ROOT/$h" ]] || continue
  printf '#include "%s"\n' "$h" >"$BE_TEST_TMP/one.c"
  for target in "$PROXY_TARGET" "$SERVER_TARGET"; do
    if [[ "$target" == "$PROXY_TARGET" ]]; then def=-DBE_PROXY; else def=-DBE_SERVER; fi
    if [[ "${SYNTAX[0]}" == "-fsyntax-only" ]]; then
      zig cc -target "$target" "${FLAGS[@]}" "$def" -fsyntax-only "$BE_TEST_TMP/one.c"
    else
      zig cc -target "$target" "${FLAGS[@]}" "$def" -c \
        -o "$BE_TEST_TMP/one-$target.o" "$BE_TEST_TMP/one.c"
    fi
  done
  count=$((count + 1))
done

# generated/*.h appears only after T03; check it when present.
if compgen -G "$ROOT/generated/*.h" >/dev/null; then
  be_log "compiling generated headers"
  for h in "$ROOT"/generated/*.h; do
    printf '#include "%s"\n' "$h" >"$BE_TEST_TMP/one.c"
    for target in "$PROXY_TARGET" "$SERVER_TARGET"; do
      if [[ "$target" == "$PROXY_TARGET" ]]; then def=-DBE_PROXY; else def=-DBE_SERVER; fi
      if [[ "${SYNTAX[0]}" == "-fsyntax-only" ]]; then
        zig cc -target "$target" "${FLAGS[@]}" "$def" -fsyntax-only "$BE_TEST_TMP/one.c"
      else
        zig cc -target "$target" "${FLAGS[@]}" "$def" -c \
          -o "$BE_TEST_TMP/gen-$target.o" "$BE_TEST_TMP/one.c"
      fi
    done
    count=$((count + 1))
  done
fi

be_log "headers ok: $count header(s), both targets"
