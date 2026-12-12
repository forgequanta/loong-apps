#!/usr/bin/env bash
#
# T07 - native Node addons for Baidu Netdisk 8.11.2 on loong64 Electron 22.3.27
#
# Reproduces, in one shot:
#   1. koffi            -> loong64 koffi.node from the Loongnix 2.16.3 package
#   2. uiohook-napi     -> rebuilt from the 1.5.4 sources (N-API, X11)
#   3. electron-panel-window -> rebuilt from upstream sources + X11 impl
#   4. pc-electron-native-util -> compatible N-API addon (BetterCompare)
#   5. staging copy of the extracted app.asar with only the .node files replaced
#   6. repacked resources/app.asar (+ app.asar.unpacked) with *.node unpacked
#   7. a minimal Electron test application (build/test-app)
#
# Nothing inside the packaged JavaScript is modified.  The verification step
# fails if any .js hash differs from the original app.asar.
#
# Usage:
#   bash native-addons/build.sh [--out DIR] [--skip-repack]
#
# Environment overrides (all optional):
#   BE_T07_CACHE   shared artifact cache (default ~/.cache/baidunetdisk-rpc)
#   BE_T07_DEPS    source tarball cache       (default $BE_T07_CACHE/t07)
#   BE_T07_OUT     output directory           (default native-addons/build)
#   BE_ELECTRON    loong64 Electron binary
#   BE_APP_ASAR    original app.asar
#   BE_APP_EXTRACT original app.asar extraction

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# run_all.sh points HOME at a throw-away directory; keep using the shared
# artifact cache of the real user unless BE_T07_CACHE is given explicitly.
REAL_HOME="$(getent passwd "$(id -u)" 2>/dev/null | cut -d: -f6)"
[ -n "$REAL_HOME" ] || REAL_HOME="${HOME}"
CACHE="${BE_T07_CACHE:-}"
if [ -z "$CACHE" ]; then
  if [ -d "${HOME}/.cache/baidunetdisk-rpc" ]; then
    CACHE="${HOME}/.cache/baidunetdisk-rpc"
  else
    CACHE="${REAL_HOME}/.cache/baidunetdisk-rpc"
  fi
fi
DEPS="${BE_T07_DEPS:-${CACHE}/t07}"
OUT="${BE_T07_OUT:-${HERE}/build}"
ELECTRON_DIR="${BE_ELECTRON_DIR:-${CACHE}/electron}"
ELECTRON_BIN="${BE_ELECTRON:-${ELECTRON_DIR}/electron}"
APP_ASAR="${BE_APP_ASAR:-/opt/baidunetdisk/resources/app.asar}"
APP_EXTRACT="${BE_APP_EXTRACT:-${CACHE}/app-asar}"

SKIP_REPACK=0
while [ $# -gt 0 ]; do
  case "$1" in
    --out) OUT="$2"; shift 2 ;;
    --out=*) OUT="${1#*=}"; shift ;;
    --skip-repack) SKIP_REPACK=1; shift ;;
    -h|--help) sed -n '2,30p' "$0"; exit 0 ;;
    *) echo "unknown argument: $1" >&2; exit 2 ;;
  esac
done

KOFFI_TGZ="${DEPS}/koffi-2.16.3.tgz"
UIOHOOK_TGZ="${DEPS}/uiohook-napi-1.5.4.tgz"
HEADERS_TGZ="${DEPS}/electron-headers-22.3.27.tgz"
KOFFI_URL="https://registry.loongnix.cn:5873/koffi/-/koffi-2.16.3.tgz"
UIOHOOK_URL="https://registry.npmjs.org/uiohook-napi/-/uiohook-napi-1.5.4.tgz"
HEADERS_URL="https://artifacts.electronjs.org/headers/dist/v22.3.27/node-v22.3.27-headers.tar.gz"

KOFFI_DIR="${DEPS}/koffi"
UIOHOOK_DIR="${DEPS}/uiohook-napi"
HEADERS_DIR="${DEPS}/electron-headers"
ASAR_TOOL="${DEPS}/asar-tool"
ASAR_CLI="${ASAR_TOOL}/node_modules/.bin/asar"

ADDONS_OUT="${OUT}/addons"
STAGE="${OUT}/stage-app"
REPORTS="${OUT}/reports"

log()  { printf '[T07] %s\n' "$*"; }
fail() { printf '[T07] ERROR: %s\n' "$*" >&2; exit 1; }

mkdir -p "$DEPS" "$OUT" "$ADDONS_OUT" "$REPORTS"

# ---------------------------------------------------------------------------
# Locally cached dependencies (network is only used when the cache is cold)
# ---------------------------------------------------------------------------

fetch() {
  local url="$1" dest="$2"
  if [ -s "$dest" ]; then
    return 0
  fi
  log "downloading $(basename "$dest")"
  curl -fsSL --retry 3 --retry-delay 2 -o "${dest}.part" "$url" \
    || { rm -f "${dest}.part"; fail "download failed: $url"; }
  mv "${dest}.part" "$dest"
}

prepare_deps() {
  log "dependencies in ${DEPS}"

  fetch "$KOFFI_URL" "$KOFFI_TGZ"
  if [ ! -f "${KOFFI_DIR}/package/build/koffi/linux_loong64/koffi.node" ]; then
    mkdir -p "$KOFFI_DIR"
    tar xzf "$KOFFI_TGZ" -C "$KOFFI_DIR"
  fi
  [ -f "${KOFFI_DIR}/package/build/koffi/linux_loong64/koffi.node" ] \
    || fail "koffi loong64 binary missing after extraction"

  fetch "$UIOHOOK_URL" "$UIOHOOK_TGZ"
  if [ ! -f "${UIOHOOK_DIR}/package/binding.gyp" ]; then
    mkdir -p "$UIOHOOK_DIR"
    tar xzf "$UIOHOOK_TGZ" -C "$UIOHOOK_DIR"
  fi
  [ -f "${UIOHOOK_DIR}/package/src/lib/addon.c" ] \
    || fail "uiohook-napi sources missing after extraction"

  fetch "$HEADERS_URL" "$HEADERS_TGZ"
  if [ ! -f "${HEADERS_DIR}/node_headers/include/node/node_api.h" ]; then
    mkdir -p "$HEADERS_DIR"
    tar xzf "$HEADERS_TGZ" -C "$HEADERS_DIR"
  fi
  [ -f "${HEADERS_DIR}/node_headers/include/node/node_api.h" ] \
    || fail "Electron headers missing after extraction"

  # @electron/asar (same tool as `npx @electron/asar`, pinned version)
  if [ ! -x "$ASAR_CLI" ]; then
    log "installing @electron/asar@4.3.4 into ${ASAR_TOOL}"
    npm install --prefix "$ASAR_TOOL" --no-audit --no-fund --silent \
      "@electron/asar@4.3.4" >/dev/null 2>&1 \
      || fail "failed to install @electron/asar"
  fi
  [ -x "$ASAR_CLI" ] || fail "@electron/asar CLI not found at $ASAR_CLI"

  if [ ! -f "${APP_EXTRACT}/package.json" ]; then
    log "extracting ${APP_ASAR} (one time)"
    rm -rf "$APP_EXTRACT"
    "$ASAR_CLI" extract "$APP_ASAR" "$APP_EXTRACT" >/dev/null
  fi
  [ -f "${APP_EXTRACT}/package.json" ] || fail "app.asar extraction missing"

  [ -x "$ELECTRON_BIN" ] || fail "loong64 Electron binary not found: $ELECTRON_BIN"
}

# ---------------------------------------------------------------------------
# Helpers
# ---------------------------------------------------------------------------

assert_loongarch() {
  local file="$1"
  [ -f "$file" ] || fail "missing binary: $file"
  local machine
  machine="$(LC_ALL=C readelf -h "$file" | awk -F: '/Machine:/{gsub(/^ +/,"",$2); print $2}')"
  [ "$machine" = "LoongArch" ] || fail "$file is not LoongArch (Machine=$machine)"
}

sha256() { sha256sum "$1" | awk '{print $1}'; }

# ---------------------------------------------------------------------------
# 1. koffi - drop in the official loong64 prebuilt (index.js already knows it)
# ---------------------------------------------------------------------------

build_koffi() {
  local src="${KOFFI_DIR}/package/build/koffi/linux_loong64/koffi.node"
  local dst="${ADDONS_OUT}/koffi/build/koffi/linux_loong64/koffi.node"
  mkdir -p "$(dirname "$dst")"
  cp -f "$src" "$dst"
  assert_loongarch "$dst"
  log "koffi: loong64 prebuilt from koffi 2.16.3"
}

# ---------------------------------------------------------------------------
# 2. uiohook-napi - rebuild from source (N-API, so it is Electron-agnostic)
# ---------------------------------------------------------------------------

build_uiohook() {
  local src="${UIOHOOK_DIR}/package"
  local dst="${ADDONS_OUT}/uiohook-napi/build/Release/uiohook_napi.node"
  local headers="${HEADERS_DIR}/node_headers/include/node"
  mkdir -p "$(dirname "$dst")"
  ( set -x
    gcc -shared -fPIC -O2 -std=gnu99 \
      -DUSE_XRANDR -DUSE_EVDEV -DUSE_XT \
      -I"$headers" \
      -I"${src}/libuiohook/include" \
      -I"${src}/libuiohook/src" \
      -I"${src}/src/lib" \
      -o "$dst" \
      "${src}/src/lib/addon.c" \
      "${src}/src/lib/napi_helpers.c" \
      "${src}/src/lib/uiohook_worker.c" \
      "${src}/libuiohook/src/logger.c" \
      "${src}/libuiohook/src/x11/input_helper.c" \
      "${src}/libuiohook/src/x11/input_hook.c" \
      "${src}/libuiohook/src/x11/post_event.c" \
      "${src}/libuiohook/src/x11/system_properties.c" \
      -lX11 -lXrandr -lXtst -lXt -lpthread
  ) || fail "uiohook-napi build failed"
  assert_loongarch "$dst"
  log "uiohook-napi: rebuilt from 1.5.4 sources (N-API)"
}

# ---------------------------------------------------------------------------
# 3. @baidu/electron-panel-window - NAN addon rebuilt against Electron headers
# ---------------------------------------------------------------------------

build_panel_window() {
  local nan="${APP_EXTRACT}/node_modules/nan"
  local headers="${HEADERS_DIR}/node_headers/include/node"
  local src="${HERE}/electron-panel-window"
  local dst="${ADDONS_OUT}/electron-panel-window/build/Release/NativeExtension.node"
  [ -f "${nan}/nan.h" ] || fail "nan headers not found at ${nan}"
  mkdir -p "$(dirname "$dst")"
  ( set -x
    g++ -shared -fPIC -O2 -std=c++17 \
      -I"$nan" -I"$headers" \
      -DNODE_GYP_MODULE_NAME=NativeExtension \
      -DBUILDING_NODE_EXTENSION \
      -o "$dst" \
      "${src}/NativeExtension.cc" \
      "${src}/functions_linux.cc" \
      -lX11
  ) || fail "electron-panel-window build failed"
  assert_loongarch "$dst"
  log "electron-panel-window: rebuilt (NAN, Electron 22.3.27 headers, X11)"
}

# ---------------------------------------------------------------------------
# 4. @baidu/pc-electron-native-util - compatible N-API addon
# ---------------------------------------------------------------------------

build_native_util() {
  local headers="${HEADERS_DIR}/node_headers/include/node"
  local dst="${ADDONS_OUT}/pc-electron-native-util/build/Release/native-util.node"
  mkdir -p "$(dirname "$dst")"
  ( set -x
    gcc -shared -fPIC -O2 \
      -I"$headers" \
      -o "$dst" \
      "${HERE}/pc-native-util/native-util.c"
  ) || fail "pc-electron-native-util build failed"
  assert_loongarch "$dst"
  log "pc-electron-native-util: compatible N-API addon (BetterCompare, SortByKey)"
}

# ---------------------------------------------------------------------------
# 5. staging tree: extracted app.asar + only the .node files replaced
# ---------------------------------------------------------------------------

stage_app() {
  if [ ! -f "${STAGE}/package.json" ]; then
    log "staging app.asar extraction (first run, ~350 MiB)"
    rm -rf "$STAGE"
    cp -a "$APP_EXTRACT" "$STAGE"
  fi

  install -D -m 0644 "${ADDONS_OUT}/koffi/build/koffi/linux_loong64/koffi.node" \
    "${STAGE}/node_modules/koffi/build/koffi/linux_loong64/koffi.node"
  install -D -m 0755 "${ADDONS_OUT}/uiohook-napi/build/Release/uiohook_napi.node" \
    "${STAGE}/node_modules/uiohook-napi/build/Release/uiohook_napi.node"
  install -D -m 0755 "${ADDONS_OUT}/electron-panel-window/build/Release/NativeExtension.node" \
    "${STAGE}/node_modules/@baidu/electron-panel-window/build/Release/NativeExtension.node"
  install -D -m 0755 "${ADDONS_OUT}/pc-electron-native-util/build/Release/native-util.node" \
    "${STAGE}/node_modules/@baidu/pc-electron-native-util/build/Release/native-util.node"

  log "staged: $(du -sh "$STAGE" | cut -f1)"
}

# ---------------------------------------------------------------------------
# 6. test application
# ---------------------------------------------------------------------------

build_test_app() {
  local dst="${OUT}/test-app"
  rm -rf "$dst"
  mkdir -p "$dst"
  cp "${HERE}/test-app/main.js" "${HERE}/test-app/package.json" \
     "${HERE}/test-app/reference-strverscmp.js" "${HERE}/test-app/trivial.c" "$dst/"
  gcc -shared -fPIC -O2 -o "${dst}/libt07_trivial.so" "${dst}/trivial.c"
  assert_loongarch "${dst}/libt07_trivial.so"
  log "test-app: ${dst}"
}

# ---------------------------------------------------------------------------
# 7. repack + verification
# ---------------------------------------------------------------------------

repack() {
  bash "${HERE}/repack-app-asar.sh" \
    --src "$STAGE" \
    --out "${OUT}/resources" \
    --original "$APP_ASAR" \
    --reference "$APP_EXTRACT" \
    --asar-cli "$ASAR_CLI"
}

write_addon_report() {
  local report="${REPORTS}/addons.json"
  {
    printf '{\n'
    printf '  "electron": "%s",\n' "$("$ELECTRON_BIN" --version 2>/dev/null | tr -d '\n' || echo unknown)"
    printf '  "generated_at_utc": "%s",\n' "$(date -u +%Y-%m-%dT%H:%M:%SZ)"
    printf '  "addons": [\n'
    local first=1
    for entry in \
      "koffi|node_modules/koffi/build/koffi/linux_loong64/koffi.node|${APP_EXTRACT}/node_modules/koffi/build/koffi/linux_loong64/koffi.node|loong64 prebuilt (Loongnix koffi 2.16.3 tarball)" \
      "uiohook-napi|node_modules/uiohook-napi/build/Release/uiohook_napi.node|${APP_EXTRACT}/node_modules/uiohook-napi/build/Release/uiohook_napi.node|rebuilt from 1.5.4 sources, N-API, Electron 22.3.27 headers" \
      "@baidu/electron-panel-window|node_modules/@baidu/electron-panel-window/build/Release/NativeExtension.node|${APP_EXTRACT}/node_modules/@baidu/electron-panel-window/build/Release/NativeExtension.node|rebuilt from sources, NAN, Electron 22.3.27 headers, X11" \
      "@baidu/pc-electron-native-util|node_modules/@baidu/pc-electron-native-util/build/Release/native-util.node|${APP_EXTRACT}/node_modules/@baidu/pc-electron-native-util/build/Release/native-util.node|compatible N-API addon (BetterCompare/SortByKey)" \
    ; do
      IFS='|' read -r name rel original method <<<"$entry"
      local staged="${STAGE}/${rel}"
      local before="absent" after="absent"
      [ -f "$original" ] && before="$(sha256 "$original")"
      [ -f "$staged" ] && after="$(sha256 "$staged")"
      [ $first -eq 1 ] || printf ',\n'
      first=0
      printf '    {"name": "%s", "path": "%s", "method": "%s", "sha256_before": "%s", "sha256_after": "%s"}' \
        "$name" "$rel" "$method" "$before" "$after"
    done
    printf '\n  ]\n}\n'
  } >"$report"
  log "addon report: ${report}"
}

# ---------------------------------------------------------------------------

main() {
  mkdir -p "$OUT"

  # BE_T07_ONLY lets rebuild-uiohook.sh (and friends) reuse the exact same
  # compile commands without duplicating them.
  case "${BE_T07_ONLY:-all}" in
    koffi)        prepare_deps; build_koffi; log "done: $OUT"; exit 0 ;;
    uiohook)      prepare_deps; build_uiohook; log "done: $OUT"; exit 0 ;;
    panel)        prepare_deps; build_panel_window; log "done: $OUT"; exit 0 ;;
    native-util)  prepare_deps; build_native_util; log "done: $OUT"; exit 0 ;;
    all) ;;
    *) fail "unknown BE_T07_ONLY=${BE_T07_ONLY}" ;;
  esac

  prepare_deps
  build_koffi
  build_uiohook
  build_panel_window
  build_native_util
  stage_app
  build_test_app
  write_addon_report
  if [ "$SKIP_REPACK" -eq 0 ]; then
    repack
  else
    log "skipping app.asar repack (--skip-repack)"
  fi
  log "done: $OUT"
}

main "$@"
