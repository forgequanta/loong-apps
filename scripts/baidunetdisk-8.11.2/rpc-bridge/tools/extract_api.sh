#!/usr/bin/env bash
#
# T00: reproduce common/api.json from the installed app's asar bundles.
#
# The tool never hardcodes an installation prefix.  Point it at the app's
# resources directory (or at already-extracted core.asar / video_player.asar
# directories):
#
#   BE_APP_DIR=/path/to/app tools/extract_api.sh --resources "$BE_APP_DIR/resources"
#   tools/extract_api.sh --core /tmp/core --video /tmp/video_player
#   tools/extract_api.sh --resources "$APP_DIR/resources" --check
#
# --check regenerates into a temporary file and diffs against common/api.json
# without modifying the committed file (used by T24/T03 reproducibility gates).
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)

RESOURCES=${BE_RESOURCES:-}
if [[ -z "$RESOURCES" && -n "${BE_APP_DIR:-}" ]]; then
  RESOURCES="$BE_APP_DIR/resources"
fi
CORE=${BE_CORE_ASAR_DIR:-}
VIDEO=${BE_VIDEO_ASAR_DIR:-}
BASELINE="$ROOT/../rpc-poc/api-spec.jsonl"
OUT="$ROOT/common/api.json"
REPORT=""
CHECK=0
KEEP_CACHE=0
CACHE=""
EXTRA=()

usage() {
  cat <<'EOF'
Extract and normalize the libbrowserengine API from the app's asar bundles.
The tool never hardcodes an installation prefix.

usage:
  tools/extract_api.sh --resources DIR [--check]
  tools/extract_api.sh --core DIR --video DIR
  BE_APP_DIR=/path/to/app tools/extract_api.sh --resources "$BE_APP_DIR/resources"
EOF
  cat <<'EOF'

options:
  --resources DIR   directory containing core.asar and video_player.asar
  --core DIR        already-extracted core.asar directory
  --video DIR       already-extracted video_player.asar directory
  --cache DIR       asar extraction cache (default: unique temp dir)
  --out FILE        output file (default: common/api.json)
  --report FILE     write an extraction report JSON
  --check           regenerate and diff against --out; do not write
  --no-baseline     skip the rpc-poc/api-spec.jsonl cross-check
  --keep-cache      keep the asar extraction cache
  -h, --help        this help

env:
  BE_APP_DIR        app root (resources/ is used)
  BE_RESOURCES      same as --resources
  BE_CORE_ASAR_DIR  same as --core
  BE_VIDEO_ASAR_DIR same as --video
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --resources) RESOURCES=${2:?}; shift 2 ;;
    --core) CORE=${2:?}; shift 2 ;;
    --video) VIDEO=${2:?}; shift 2 ;;
    --cache) CACHE=${2:?}; shift 2 ;;
    --out) OUT=${2:?}; shift 2 ;;
    --report) REPORT=${2:?}; shift 2 ;;
    --baseline) BASELINE=${2:?}; shift 2 ;;
    --check) CHECK=1; shift ;;
    --no-baseline) BASELINE=""; shift ;;
    --keep-cache) KEEP_CACHE=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) EXTRA+=("$1"); shift ;;
  esac
done

command -v node >/dev/null 2>&1 || { echo "extract_api: node is required" >&2; exit 2; }

TMPBASE=${TMPDIR:-/tmp/opencode}
mkdir -p "$TMPBASE"
WORK=$(mktemp -d "$TMPBASE/be-api-XXXXXX")
cleanup() {
  if [[ $KEEP_CACHE -eq 0 ]]; then rm -rf "$WORK"; fi
}
trap cleanup EXIT

if [[ -z "$CORE" || -z "$VIDEO" ]]; then
  [[ -n "$RESOURCES" ]] || {
    echo "extract_api: need --core/--video, or --resources (or BE_APP_DIR/BE_RESOURCES)" >&2
    exit 2
  }
  CACHE=${CACHE:-"$WORK/cache"}
  mkdir -p "$CACHE"
  echo "extracting asar bundles from $RESOURCES"
  CORE=""
  VIDEO=""
fi

NODE_ARGS=()
[[ -n "$RESOURCES" && -z "$CORE" ]] && NODE_ARGS+=(--resources "$RESOURCES" --cache "$CACHE")
[[ -n "$CORE" ]] && NODE_ARGS+=(--core "$CORE")
[[ -n "$VIDEO" ]] && NODE_ARGS+=(--video "$VIDEO")
[[ -n "$BASELINE" ]] && NODE_ARGS+=(--baseline "$BASELINE")
[[ -n "$REPORT" ]] && NODE_ARGS+=(--report "$REPORT")
NODE_ARGS+=(--tmp "$WORK")
NODE_ARGS+=("${EXTRA[@]}")

if [[ $CHECK -eq 1 ]]; then
  GEN="$WORK/api.json"
  NODE_ARGS+=(--out "$GEN")
  node "$HERE/extract_api.js" "${NODE_ARGS[@]}"
  if diff -u "$OUT" "$GEN" >"$WORK/api.diff"; then
    echo "extract_api --check: OK ($OUT reproduces byte-for-byte)"
  else
    echo "extract_api --check: FAILED, diff follows" >&2
    sed -n '1,80p' "$WORK/api.diff" >&2
    exit 1
  fi
else
  NODE_ARGS+=(--out "$OUT")
  node "$HERE/extract_api.js" "${NODE_ARGS[@]}"
fi
