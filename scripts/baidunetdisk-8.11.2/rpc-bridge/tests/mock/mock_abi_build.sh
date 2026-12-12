#!/usr/bin/env bash
#
# T18: build the x86_64 ABI mock library.
#
#   bash tests/mock/mock_abi_build.sh [--out DIR] [--check]
#
# Default output: tests/mock/build/libmockabi.so
# The library is deliberately x86_64: it stands in for the closed-source
# libbrowserengine.so and is loaded by an x86_64 server or direct harness.
#
# Environment:
#   ZIG            zig executable (default: zig)
#   MOCK_ABI_SKIP_GEN_CHECK=1   do not verify mock_abi.c is up to date
#
set -euo pipefail
export LC_ALL=C

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
cd "$ROOT"

ZIG=${ZIG:-zig}
OUT="$HERE/build"
MODE=build

while [[ $# -gt 0 ]]; do
  case "$1" in
    --out) OUT=${2:?--out needs a directory}; shift 2 ;;
    --check) MODE=check; shift ;;
    -h|--help)
      sed -n '2,20p' "$0" | sed 's/^# \{0,1\}//'
      exit 0
      ;;
    *) echo "mock_abi_build.sh: unknown argument: $1" >&2; exit 2 ;;
  esac
done

command -v "$ZIG" >/dev/null 2>&1 || {
  echo "mock_abi_build.sh: zig not found (set ZIG=...)" >&2
  exit 2
}

if [[ "${MOCK_ABI_SKIP_GEN_CHECK:-0}" != "1" ]]; then
  if ! python3 tools/gen_mock_abi.py --check >/dev/null; then
    echo "mock_abi_build.sh: tests/mock/mock_abi.c is stale." >&2
    echo "  run: python3 tools/gen_mock_abi.py" >&2
    exit 2
  fi
fi

SRC="$HERE/mock_abi.c"
mkdir -p "$OUT"
LIB="$OUT/libmockabi.so"

echo "mock_abi_build: compiling $SRC"
echo "mock_abi_build: target x86_64-linux-gnu.2.28 -> $LIB"
"$ZIG" cc \
  -target x86_64-linux-gnu.2.28 \
  -shared -fPIC -O2 \
  -fvisibility=hidden \
  -Wall -Wextra -Wno-unused-parameter \
  -Wno-missing-field-initializers \
  -Wl,-soname,libmockabi.so \
  -o "$LIB" "$SRC"

# Verify the architecture.  `file` is localised on some hosts; match the
# stable machine token instead of the prose around it.
if ! file "$LIB" | grep -q 'x86-64'; then
  echo "mock_abi_build: $LIB is not an x86-64 object:" >&2
  file "$LIB" >&2
  exit 1
fi

# Verify the exported symbol set is exactly the 385 browser_engine_* funcs.
EXPECTED=$(python3 - <<'PY'
import json, pathlib
api = json.loads((pathlib.Path("common/api.json")).read_text())
print("\n".join(sorted(f["name"] for f in api["funcs"])))
PY
)
GOT=$(nm -D --defined-only "$LIB" | awk '$2 == "T" && $3 ~ /^browser_engine_/ {print $3}' | sort)
if [[ "$EXPECTED" != "$GOT" ]]; then
  echo "mock_abi_build: exported browser_engine_* symbols do not match api.json" >&2
  diff <(printf '%s\n' "$EXPECTED") <(printf '%s\n' "$GOT") | head -40 >&2 || true
  exit 1
fi
count=$(printf '%s\n' "$GOT" | wc -l | tr -d ' ')
echo "mock_abi_build: ok: $(basename "$LIB") x86-64, $count exported browser_engine_* symbols"

if [[ "$MODE" == "check" ]]; then
  echo "mock_abi_build: check ok"
fi
