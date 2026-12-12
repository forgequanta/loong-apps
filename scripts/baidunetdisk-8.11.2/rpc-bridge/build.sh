#!/usr/bin/env bash
#
# T00: build driver for the libbrowserengine RPC bridge.
#
# Two artefacts:
#   build/libbrowserengine-proxy.so   loongarch64, loaded by koffi
#   build/be-server                   x86_64, runs through LATX
#
# The server is ALWAYS dynamically linked (never -static): the real library's
# glibc/libstdc++/TLS state must match LATX's dynamic glibc 2.28.
#
# Source discovery is wildcard based.  New files under proxy/, server/,
# generated/ and groups/ are picked up without editing this script.
#
# Modes (exactly one):
#   --check           validate headers/spec/toolchain; build nothing
#   --runtime-only    runtime.c/rpc_client.c/reader.c/values.c + server runtime
#   --codegen-only    compile generated/*.c for syntax only (T03)
#   --task Txx        only the sources that task needs (T01..T07, T18..)
#   --group gX        runtime + generated + groups/gX_*.c
#   --full            everything (T20/T24/integration)
#
# Always use your own output directory:
#   ./build.sh --task T01 --out build/T01
#   ./build.sh --group g1 --out build/G1
#   ./build.sh --check
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$HERE
cd "$ROOT"

ZIG=${ZIG:-zig}
PROXY_TARGET=loongarch64-linux-gnu
SERVER_TARGET=x86_64-linux-gnu.2.28

mkdir -p "${TMPDIR:-/tmp/opencode}"

OUT="build"
MODE=""
TASK=""
GROUP=""

# Runtime baselines (files owned by T01/T02).  Kept as explicit arrays so a
# partial task build does not accidentally compile another task's half-done
# file.  The full build uses wildcards instead.
PROXY_RUNTIME=(proxy/runtime.c proxy/rpc_client.c proxy/reader.c proxy/values.c)
SERVER_RUNTIME=(server/main.c server/rpc_server.c server/library.c server/values.c)
PROXY_GENERATED=(generated/proxy_exports.c proxy/export.c)
SERVER_GENERATED=(generated/server_dispatch.c server/dispatch.c)

# Common compiler flags.
BASE_FLAGS=(-std=c11 -O2 -g -Wall -Wextra -Wno-unused-parameter -I"$ROOT")
PROXY_CFLAGS=(-DBE_PROXY -fPIC)
SERVER_CFLAGS=(-DBE_SERVER)
PROXY_FLAGS=("${BASE_FLAGS[@]}" "${PROXY_CFLAGS[@]}" -shared)
SERVER_FLAGS=("${BASE_FLAGS[@]}" "${SERVER_CFLAGS[@]}" -no-pie
              "-Wl,-rpath,\$ORIGIN" "-Wl,-rpath,\$ORIGIN/x86_64")

usage() {
  cat <<'EOF'
usage: ./build.sh MODE [--out DIR]

modes:
  --check          validate api.json, headers and toolchain (no build)
  --runtime-only   build the proxy/server runtime only (no generated/groups)
  --codegen-only   compile generated/*.c for both targets (T03)
  --task Txx       build only what task Txx needs (T01,T02,T04,T05,T06,...)
  --group gX       runtime + generated + groups/gX_*.c
  --full           build everything (integration; T20/T24)

options:
  --out DIR        output directory (default: build)
                   subagents MUST pass build/<task-id>

env:
  ZIG              zig executable (default: zig)
  BE_STRICT=1      turn warnings into errors
EOF
}

die() { echo "build.sh: $*" >&2; exit 1; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --check) MODE=check; shift ;;
    --runtime-only) MODE=runtime; shift ;;
    --codegen-only) MODE=codegen; shift ;;
    --full) MODE=full; shift ;;
    --task) MODE=task; TASK=${2:?--task needs Txx}; shift 2 ;;
    --group) MODE=group; GROUP=${2:?--group needs gX}; shift 2 ;;
    --out) OUT=${2:?--out needs DIR}; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) die "unknown argument: $1 (see --help)" ;;
  esac
done

if [[ -z "$MODE" ]]; then
  MODE=full
fi

if [[ "${BE_STRICT:-0}" == "1" ]]; then
  BASE_FLAGS+=(-Werror)
fi

have() { command -v "$1" >/dev/null 2>&1; }
have zig || have "$ZIG" || die "zig not found (set ZIG)"

# Find sources matching a directory prefix, e.g. sources_in proxy '*.c'.
sources_in() {
  local dir=$1; shift
  local pat
  for pat in "$@"; do
    find "$dir" -maxdepth 1 -type f -name "$pat" 2>/dev/null || true
  done | sort -u
}

existing() {
  local f
  for f in "$@"; do
    [[ -f "$f" ]] && printf '%s\n' "$f"
  done
}

check_no_hardcoded_paths() {
  local hits
  # Runtime code only.  Comments in tests/docs may mention the default
  # install path; C/JS sources must not hardcode it.
  hits=$(grep -Rn --include='*.c' --include='*.h' \
           '/opt/baidunetdisk' common proxy server groups generated \
           tools/*.js 2>/dev/null || true)
  if [[ -n "$hits" ]]; then
    echo "build.sh: hardcoded /opt/baidunetdisk is forbidden:" >&2
    echo "$hits" >&2
    return 1
  fi
  return 0
}

check_headers() {
  local tmp rc=0
  tmp=$(mktemp -d "${TMPDIR:-/tmp/opencode}/be-hdr-XXXXXX")

  cat >"$tmp/all_headers.c" <<'EOF'
#include "common/protocol.h"
#include "common/values.h"
#include "proxy/runtime.h"
#include "proxy/callbacks.h"
#include "proxy/special.h"
#include "proxy/adapters.h"
#include "server/runtime.h"
#include "server/callbacks.h"
#include "server/special.h"
#include "server/adapters.h"
#ifdef BE_PROXY
int be_proxy_header_check(void) { return (int)sizeof(be_msg_header); }
#endif
#ifdef BE_SERVER
int be_server_header_check(void) { return (int)sizeof(be_value); }
#endif
EOF

  # zig 0.17.1's `zig cc -fsyntax-only` tries to rename a non-existent object
  # and fails.  Detect it once, then use `-c -o` which still only compiles
  # (no link) and is the closest working equivalent.
  local probe="$tmp/probe.c"
  printf 'int be_probe(void){return 0;}\n' >"$probe"
  local syntax_flag=-fsyntax-only
  if ! "$ZIG" cc -target "$PROXY_TARGET" "$syntax_flag" "$probe" -o "$tmp/probe.o" >/dev/null 2>&1; then
    syntax_flag=-c
  fi

  local target def
  for target in "$PROXY_TARGET" "$SERVER_TARGET"; do
    if [[ "$target" == "$PROXY_TARGET" ]]; then def=-DBE_PROXY; else def=-DBE_SERVER; fi
    local outobj="$tmp/hdr-$target.o"
    echo "  headers: zig cc -target $target $def $syntax_flag"
    if [[ "$syntax_flag" == "-fsyntax-only" ]]; then
      if ! "$ZIG" cc -target "$target" -std=c11 -Wall -Wextra -Werror "$def" \
             -I"$ROOT" -fsyntax-only "$tmp/all_headers.c"; then
        rc=1
      fi
    else
      if ! "$ZIG" cc -target "$target" -std=c11 -Wall -Wextra -Werror "$def" \
             -I"$ROOT" -c -o "$outobj" "$tmp/all_headers.c"; then
        rc=1
      fi
    fi
  done

  # Compile every public header on its own too, so a missing include in one
  # header cannot hide behind another header's includes.
  local h inc
  for h in common/*.h proxy/*.h server/*.h; do
    [[ -f "$h" ]] || continue
    printf '#include "%s"\n' "$h" >"$tmp/one.c"
    for target in "$PROXY_TARGET" "$SERVER_TARGET"; do
      if [[ "$target" == "$PROXY_TARGET" ]]; then def=-DBE_PROXY; else def=-DBE_SERVER; fi
      if ! "$ZIG" cc -target "$target" -std=c11 -Wall -Wextra -Werror "$def" \
             -I"$ROOT" -c -o "$tmp/one-$target.o" "$tmp/one.c" 2>"$tmp/err"; then
        echo "build.sh: header $h failed for $target:" >&2
        cat "$tmp/err" >&2
        rc=1
      fi
    done
  done

  if [[ -d generated ]]; then
    for h in generated/*.h; do
      [[ -f "$h" ]] || continue
      printf '#include "%s"\n' "$h" >"$tmp/one.c"
      for target in "$PROXY_TARGET" "$SERVER_TARGET"; do
        if [[ "$target" == "$PROXY_TARGET" ]]; then def=-DBE_PROXY; else def=-DBE_SERVER; fi
        if ! "$ZIG" cc -target "$target" -std=c11 -Wall -Wextra -Werror "$def" \
               -I"$ROOT" -c -o "$tmp/one-$target.o" "$tmp/one.c" 2>"$tmp/err"; then
          echo "build.sh: header $h failed for $target:" >&2
          cat "$tmp/err" >&2
          rc=1
        fi
      done
    done
  fi

  rm -rf "$tmp"
  return $rc
}

check_mode() {
  echo "build.sh --check"
  command -v "$ZIG" >/dev/null 2>&1 || have "$ZIG" || die "zig not found"
  local zver
  zver=$("$ZIG" version 2>/dev/null || true)
  echo "  zig: ${zver:-unknown} ($(command -v "$ZIG"))"
  command -v python3 >/dev/null 2>&1 || die "python3 is required for check_spec.py"
  [[ -f common/api.json ]] || die "common/api.json is missing (run tools/extract_api.sh)"
  echo "  api: validating common/api.json"
  python3 tools/check_spec.py --quiet
  echo "  api: $(python3 tools/check_spec.py --json)"
  echo "  paths: no hardcoded /opt/baidunetdisk"
  check_no_hardcoded_paths || exit 1
  echo "  headers: compiling every public header with zig cc (both targets)"
  check_headers || exit 1
  echo "  scripts: bash -n"
  bash -n build.sh || exit 1
  bash -n tests/run_all.sh 2>/dev/null || [[ ! -f tests/run_all.sh ]] || exit 1
  bash -n tests/common.sh 2>/dev/null || [[ ! -f tests/common.sh ]] || exit 1
  echo "check ok"
}

# ------------------------------------------------------------------ */
# source selection                                                   */
# ------------------------------------------------------------------ */

proxy_sources=()
server_sources=()

add_existing() {
  local side=$1; shift
  local f
  for f in "$@"; do
    [[ -f "$f" ]] || continue
    if [[ "$side" == proxy ]]; then proxy_sources+=("$f"); else server_sources+=("$f"); fi
  done
}

build_runtime() {
  add_existing proxy "${PROXY_RUNTIME[@]}"
  add_existing server "${SERVER_RUNTIME[@]}"
}

build_generated() {
  add_existing proxy "${PROXY_GENERATED[@]}"
  add_existing server "${SERVER_GENERATED[@]}"
}

case "$MODE" in
  check)
    check_mode
    exit 0
    ;;
  runtime)
    build_runtime
    ;;
  codegen)
    build_generated
    if [[ ${#proxy_sources[@]} -eq 0 && ${#server_sources[@]} -eq 0 ]]; then
      echo "build.sh: no generated sources yet (T03 has not run); nothing to check"
      exit 0
    fi
    # Compile-only pass for generated files, both targets.
    tmp=$(mktemp -d "${TMPDIR:-/tmp/opencode}/be-cg-XXXXXX")
    trap 'rm -rf "$tmp"' EXIT
    rc=0
    for f in "${proxy_sources[@]}"; do
      "$ZIG" cc -target "$PROXY_TARGET" "${BASE_FLAGS[@]}" "${PROXY_CFLAGS[@]}" -c -o "$tmp/p.o" "$f" || rc=1
    done
    for f in "${server_sources[@]}"; do
      "$ZIG" cc -target "$SERVER_TARGET" "${BASE_FLAGS[@]}" "${SERVER_CFLAGS[@]}" -c -o "$tmp/s.o" "$f" || rc=1
    done
    [[ $rc -eq 0 ]] || die "generated code failed to compile"
    echo "codegen check ok (${#proxy_sources[@]} proxy, ${#server_sources[@]} server files)"
    exit 0
    ;;
  task)
    TASK=${TASK^^}
    case "$TASK" in
      T01)
        build_runtime
        proxy_sources=()
        add_existing proxy "${PROXY_RUNTIME[@]}"
        server_sources=()
        ;;
      T02)
        server_sources=()
        add_existing server "${SERVER_RUNTIME[@]}"
        proxy_sources=()
        ;;
      T03)
        exec "$0" --codegen-only --out "$OUT"
        ;;
      T04)
        build_runtime; build_generated
        add_existing proxy proxy/callbacks.c
        add_existing server server/callbacks.c server/ffi_closure.c
        ;;
      T05)
        build_runtime
        add_existing proxy proxy/spawn.c proxy/lifecycle.c
        # T05 tests use tests/mock/mock_server.py; no server build needed.
        server_sources=()
        ;;
      T06)
        build_runtime; build_generated
        add_existing proxy proxy/adapters.c
        add_existing server server/adapters.c
        ;;
      T07|T18|T20|T21|T22|T23|T24)
        exec "$0" --full --out "$OUT"
        ;;
      *)
        die "unknown task '$TASK' (known: T01..T07,T18,T20..T24)"
        ;;
    esac
    ;;
  group)
    build_runtime; build_generated
    GROUP=${GROUP,,}
    mapfile -t gfiles < <(find groups -maxdepth 1 -type f -name "${GROUP}*.c" 2>/dev/null | sort)
    if [[ ${#gfiles[@]} -eq 0 ]]; then
      die "no group sources match groups/${GROUP}*.c"
    fi
    for f in "${gfiles[@]}"; do
      proxy_sources+=("$f"); server_sources+=("$f")
    done
    ;;
  full)
    mapfile -t p < <(sources_in proxy '*.c')
    mapfile -t s < <(sources_in server '*.c')
    mapfile -t gp < <(existing "${PROXY_GENERATED[@]}")
    mapfile -t gs < <(existing "${SERVER_GENERATED[@]}")
    mapfile -t gg < <(sources_in groups '*.c')
    proxy_sources=("${p[@]}" "${gp[@]}" "${gg[@]}")
    server_sources=("${s[@]}" "${gs[@]}" "${gg[@]}")
    ;;
  *)
    die "internal error: unknown mode $MODE"
    ;;
esac

# Drop empties and dedupe.
if [[ ${#proxy_sources[@]} -gt 0 ]]; then
  mapfile -t proxy_sources < <(printf '%s\n' "${proxy_sources[@]}" | awk 'NF' | sort -u)
fi
if [[ ${#server_sources[@]} -gt 0 ]]; then
  mapfile -t server_sources < <(printf '%s\n' "${server_sources[@]}" | awk 'NF' | sort -u)
fi

mkdir -p "$OUT"

built=0

if [[ ${#proxy_sources[@]} -gt 0 ]]; then
  echo "building loong64 proxy -> $OUT/libbrowserengine-proxy.so"
  printf '  %s\n' "${proxy_sources[@]}"
  "$ZIG" cc -target "$PROXY_TARGET" "${PROXY_FLAGS[@]}" \
    "${proxy_sources[@]}" -pthread -ldl \
    -o "$OUT/libbrowserengine-proxy.so"
  built=1
else
  echo "build.sh: no proxy sources yet; skipping proxy ($OUT)"
fi

if [[ ${#server_sources[@]} -gt 0 ]]; then
  echo "building x86_64 server -> $OUT/be-server"
  printf '  %s\n' "${server_sources[@]}"
  "$ZIG" cc -target "$SERVER_TARGET" "${SERVER_FLAGS[@]}" \
    "${server_sources[@]}" -pthread -ldl \
    -o "$OUT/be-server"
  built=1
  # Static glibc is forbidden (global_init SIGSEGV under LATX).
  if command -v file >/dev/null 2>&1; then
    if file "$OUT/be-server" | grep -q 'statically linked'; then
      die "be-server is statically linked; dynamic glibc is required"
    fi
  fi
  if command -v readelf >/dev/null 2>&1; then
    if ! readelf -d "$OUT/be-server" 2>/dev/null | grep -q 'NEEDED'; then
      die "be-server has no dynamic dependencies (static link?)"
    fi
  fi
else
  echo "build.sh: no server sources yet; skipping be-server ($OUT)"
fi

if [[ $built -eq 1 ]] && command -v file >/dev/null 2>&1; then
  echo
  file "$OUT"/libbrowserengine-proxy.so "$OUT"/be-server 2>/dev/null || true
fi

echo "build.sh: done ($MODE) -> $OUT"
