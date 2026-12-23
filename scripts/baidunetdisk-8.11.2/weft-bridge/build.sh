#!/usr/bin/env bash
#
# Build the loong64 Weft shim (libbrowserengine.so) and a stripped runtime dir.
#
# Usage:
#   ./build.sh                       # build shim + copy/strip Weft runtime
#   ./build.sh --shim-only           # compile shim only (no runtime copy)
#   ./build.sh --out DIR             # output dir (default: build/weft)
#
# Env:
#   WEFT_DIR    Weft repository/build root (default: ../weft next to loong-apps)
#   WEFT_BUILD_DIR  Weft build directory holding libweft*.so
#                   (default: $WEFT_DIR/build)
#
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$HERE
cd "$ROOT"

OUT="build/weft"
SHIM_ONLY=0
WEFT_DIR=${WEFT_DIR:-$(realpath -m "$HERE/../../../../weft")}
WEFT_BUILD_DIR=${WEFT_BUILD_DIR:-$WEFT_DIR/build}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out) OUT=${2:?--out needs DIR}; shift 2 ;;
    --shim-only) SHIM_ONLY=1; shift ;;
    -h|--help) echo "usage: $0 [--out DIR] [--shim-only]"; exit 0 ;;
    *) echo "build.sh: unknown argument: $1" >&2; exit 2 ;;
  esac
done

OUT=$(realpath -m "$OUT")
mkdir -p "$OUT/generated" "$OUT/weft"

python3 tools/gen_shim.py --out "$ROOT/generated"
cp "$ROOT/generated/weft_shim.c" "$OUT/generated/weft_shim.c"

[[ -f "$WEFT_DIR/include/weft.h" ]] || {
  echo "build.sh: Weft headers not found at $WEFT_DIR/include/weft.h" >&2
  echo "  set WEFT_DIR to the weft repository" >&2
  exit 1
}
[[ -f "$WEFT_BUILD_DIR/libweft.so" && -f "$WEFT_BUILD_DIR/libweft-engine.so" && -f "$WEFT_BUILD_DIR/weft-exec" ]] || {
  echo "build.sh: missing Weft build artifacts in $WEFT_BUILD_DIR" >&2
  echo "  build Weft with cmake first or set WEFT_BUILD_DIR" >&2
  exit 1
}

if [[ $SHIM_ONLY -eq 0 ]]; then
  echo "staging stripped Weft runtime from $WEFT_BUILD_DIR"
  cp -f "$WEFT_BUILD_DIR/libweft.so" "$OUT/weft/libweft.so"
  cp -f "$WEFT_BUILD_DIR/libweft-engine.so" "$OUT/weft/libweft-engine.so"
  cp -f "$WEFT_BUILD_DIR/weft-exec" "$OUT/weft/weft-exec"
  strip --strip-unneeded "$OUT/weft/libweft.so" "$OUT/weft/libweft-engine.so"
  strip --strip-all "$OUT/weft/weft-exec"
  if [[ -f "$WEFT_DIR/third_party/box64/LICENSE" ]]; then
    cp -f "$WEFT_DIR/third_party/box64/LICENSE" "$OUT/weft/LICENSE.box64.txt"
  fi
  if [[ -f "$WEFT_DIR/THIRD-PARTY-NOTICES.txt" ]]; then
    cp -f "$WEFT_DIR/THIRD-PARTY-NOTICES.txt" "$OUT/weft/THIRD-PARTY-NOTICES.txt"
  fi
  echo "  libweft.so:        $(du -h "$OUT/weft/libweft.so" | cut -f1)"
  echo "  libweft-engine.so: $(du -h "$OUT/weft/libweft-engine.so" | cut -f1)"
  echo "  weft-exec:         $(du -h "$OUT/weft/weft-exec" | cut -f1)"
fi

echo "building libbrowserengine.so (loong64 Weft shim)"
gcc -std=c11 -O2 -g -fPIC -shared -Wall -Wextra -Wno-unused-parameter \
  -I"$ROOT" -I"$WEFT_DIR/include" \
  -Wl,-soname,libbrowserengine.so -Wl,-rpath,'$ORIGIN/weft' \
  "$ROOT/runtime/weft_runtime.c" "$OUT/generated/weft_shim.c" \
  -L"$OUT/weft" -lweft \
  -o "$OUT/libbrowserengine.so" -ldl -lpthread

echo "  exports: $(nm -D --defined-only "$OUT/libbrowserengine.so" | grep -c ' T browser_engine_')"
[[ $(nm -D --defined-only "$OUT/libbrowserengine.so" | grep -c ' T browser_engine_') -eq 385 ]] || {
  echo "build.sh: expected 385 browser_engine_* exports" >&2
  exit 1
}

echo "built: $OUT/libbrowserengine.so"
[[ -f "$OUT/weft/libweft.so" ]] && echo "weft:  $OUT/weft"
