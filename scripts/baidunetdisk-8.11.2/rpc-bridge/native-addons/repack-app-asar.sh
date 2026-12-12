#!/usr/bin/env bash
#
# Repack a staged app.asar tree and verify that no JavaScript changed.
#
#   repack-app-asar.sh --src <staged-tree> --out <resources-dir> \
#       --original <original app.asar> --reference <original extracted tree> \
#       [--asar-cli <path-to-asar>]
#
# Output:
#   <out>/app.asar
#   <out>/app.asar.unpacked/            (*.node + original windows-quiet-hours)
#   <out>/app.asar.sha256
#   <out>/reports/{asar-filelist.txt,asar-unpacked-filelist.txt,
#                  js-hashes-before.txt,js-hashes-after.txt,js-changed.txt,
#                  node-changed.txt,files-added.txt,verify.json,verify-summary.txt}
#
# The pack command is the same as the documented `npx @electron/asar pack`;
# the CLI is pinned/cached so the build works offline after the first run.

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

SRC=""
OUT=""
ORIGINAL=""
REFERENCE=""
ASAR_CLI="${BE_T07_ASAR_CLI:-${BE_T07_DEPS:-${HOME}/.cache/baidunetdisk-rpc/t07}/asar-tool/node_modules/.bin/asar}"

while [ $# -gt 0 ]; do
  case "$1" in
    --src) SRC="$2"; shift 2 ;;
    --out) OUT="$2"; shift 2 ;;
    --original) ORIGINAL="$2"; shift 2 ;;
    --reference) REFERENCE="$2"; shift 2 ;;
    --asar-cli) ASAR_CLI="$2"; shift 2 ;;
    -h|--help) sed -n '2,20p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

[ -n "$SRC" ] || { echo "--src is required" >&2; exit 2; }
[ -n "$OUT" ] || { echo "--out is required" >&2; exit 2; }
[ -n "$ORIGINAL" ] || { echo "--original is required" >&2; exit 2; }
[ -n "$REFERENCE" ] || { echo "--reference is required" >&2; exit 2; }
[ -f "${SRC}/package.json" ] || { echo "staged tree looks wrong: ${SRC}/package.json" >&2; exit 2; }
[ -x "$ASAR_CLI" ] || { echo "asar CLI not found: $ASAR_CLI" >&2; exit 2; }

REPORTS="${OUT}/reports"
mkdir -p "$OUT" "$REPORTS"

echo "[T07] packing ${SRC} -> ${OUT}/app.asar"
rm -f "${OUT}/app.asar"
rm -rf "${OUT}/app.asar.unpacked"

#  * .node files must stay outside the archive so dlopen() can map them;
#  * node_modules/windows-quiet-hours was unpacked in the original archive too
#    (only relevant on Windows, but kept byte-for-byte compatible).
"$ASAR_CLI" pack "$SRC" "${OUT}/app.asar" \
  --unpack '*.node' \
  --unpack-dir 'node_modules/windows-quiet-hours'

( cd "$OUT" && sha256sum app.asar > app.asar.sha256 )
echo "[T07] app.asar sha256: $(cut -d' ' -f1 "${OUT}/app.asar.sha256")"
echo "[T07] app.asar size:   $(stat -c '%s' "${OUT}/app.asar") bytes"

verify() {
  node "${HERE}/verify-asar-js-hashes.mjs" \
    --asar "${OUT}/app.asar" \
    --reference "$REFERENCE" \
    --out "$REPORTS"
}

verify

{
  echo "src=${SRC}"
  echo "original=${ORIGINAL}"
  echo "reference=${REFERENCE}"
  echo "asar_cli=$("$ASAR_CLI" --version)"
  echo "unpack=*.node,node_modules/windows-quiet-hours"
  echo "app_asar_sha256=$(cut -d' ' -f1 "${OUT}/app.asar.sha256")"
  echo "app_asar_size=$(stat -c '%s' "${OUT}/app.asar")"
  echo "unpacked_files=$(find "${OUT}/app.asar.unpacked" -type f | wc -l)"
} >"${REPORTS}/pack.json"

echo "[T07] verification report: ${REPORTS}/verify-summary.txt"
