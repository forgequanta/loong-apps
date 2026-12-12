#!/usr/bin/env bash
#
# T07 - native addon / app.asar verification suite.
#
# Checks, without touching /opt/baidunetdisk:
#   1. all four native addons are LoongArch ELF (new world, ABI 0x43);
#   2. the addons inside resources/app.asar.unpacked match the staged ones;
#   3. app.asar still contains byte-identical JavaScript (0 changed .js);
#   4. test-app runs on the loong64 Electron runtime, loads every module from
#      the repacked app.asar, exercises its entry points and exits 0.
#
# Auto-builds T07 artifacts (idempotent, cache based) when they are missing.
#
# Usage: bash tests/unit/native_addons/test_native_addons.sh
# Env:   BE_T07_OUT, BE_ELECTRON, BE_T07_CACHE

set -uo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$SCRIPT_DIR"
while [ ! -d "${ROOT}/scripts/baidunetdisk-8.11.2" ]; do
  if [ "$ROOT" = "/" ]; then
    echo "test_native_addons: cannot locate repository root" >&2
    exit 1
  fi
  ROOT="$(dirname "$ROOT")"
done

NATIVE_DIR="${ROOT}/scripts/baidunetdisk-8.11.2/rpc-bridge/native-addons"
BUILD="${BE_T07_OUT:-${NATIVE_DIR}/build}"
# The shared cache lives in the real user's home; run_all.sh overrides HOME.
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
ELECTRON_BIN="${BE_ELECTRON:-${CACHE}/electron/electron}"
FIXTURE="${SCRIPT_DIR}/fixtures/bettercompare_cases.json"
APP_EXTRACT="${BE_APP_EXTRACT:-${CACHE}/app-asar}"

PASS=0
FAIL=0

ok()   { PASS=$((PASS + 1)); printf '  ok   %s\n' "$*"; }
bad()  { FAIL=$((FAIL + 1)); printf '  FAIL %s\n' "$*"; }
info() { printf '[native_addons] %s\n' "$*"; }

check_eq() {
  local name="$1" expected="$2" actual="$3"
  if [ "$expected" = "$actual" ]; then
    ok "$name ($actual)"
  else
    bad "$name: expected '$expected', got '$actual'"
  fi
}

# ---------------------------------------------------------------------------
# Per-module .node files (relative paths inside app.asar)
# ---------------------------------------------------------------------------

NODE_FILES=(
  "node_modules/koffi/build/koffi/linux_loong64/koffi.node"
  "node_modules/uiohook-napi/build/Release/uiohook_napi.node"
  "node_modules/@baidu/electron-panel-window/build/Release/NativeExtension.node"
  "node_modules/@baidu/pc-electron-native-util/build/Release/native-util.node"
)

TMP="$(mktemp -d "${TMPDIR:-/tmp}/be-T07-native-addons-XXXXXX")"
trap 'rm -rf "$TMP"' EXIT

# ---------------------------------------------------------------------------
# Build if needed
# ---------------------------------------------------------------------------

if [ ! -f "${BUILD}/resources/app.asar" ] || [ ! -d "${BUILD}/test-app" ]; then
  info "build artifacts missing, running native-addons/build.sh (cached)"
  if ! bash "${NATIVE_DIR}/build.sh" >"${TMP}/build.log" 2>&1; then
    bad "native-addons/build.sh failed"
    tail -40 "${TMP}/build.log"
    echo "native_addons: FAIL"
    exit 1
  fi
  ok "native-addons/build.sh completed"
fi

if [ ! -x "$ELECTRON_BIN" ]; then
  bad "loong64 Electron binary not found: $ELECTRON_BIN"
  echo "native_addons: FAIL"
  exit 1
fi

# ---------------------------------------------------------------------------
# 1. ELF checks
# ---------------------------------------------------------------------------

info "checking ELF architecture of the four addons"
for relative in "${NODE_FILES[@]}"; do
  staged="${BUILD}/stage-app/${relative}"
  unpacked="${BUILD}/resources/app.asar.unpacked/${relative}"

  if [ ! -f "$staged" ]; then
    bad "missing staged addon: $relative"
    continue
  fi

  file_line="$(LC_ALL=C file -b "$staged")"
  case "$file_line" in
    *"ELF 64-bit"*"LoongArch"*) ok "file: $relative is LoongArch ELF" ;;
    *"Invalid ELF"*) bad "file: $relative is an invalid ELF ($file_line)" ;;
    *) bad "file: $relative has wrong architecture ($file_line)" ;;
  esac

  machine="$(LC_ALL=C readelf -h "$staged" 2>/dev/null | awk -F: '/Machine:/{gsub(/^ +/,"",$2); print $2}')"
  check_eq "readelf Machine: $relative" "LoongArch" "$machine"

  flags="$(LC_ALL=C readelf -h "$staged" 2>/dev/null | awk -F: '/Flags:/{gsub(/^ +/,"",$2); print $2}')"
  case "$flags" in
    0x43*) ok "readelf Flags: $relative is new-world ABI2.0 (0x43)" ;;
    *) bad "readelf Flags: $relative is '$flags', expected 0x43 (ABI2.0, matches loong64 Electron)" ;;
  esac

  if [ ! -f "$unpacked" ]; then
    bad "missing unpacked addon next to app.asar: $relative"
    continue
  fi
  if cmp -s "$staged" "$unpacked"; then
    ok "app.asar.unpacked copy matches staged: $(basename "$relative")"
  else
    bad "app.asar.unpacked copy differs from staged: $relative"
  fi
done

# koffi picks this path from its untouched index.js.
if grep -q 'linux_loong64' "${BUILD}/stage-app/node_modules/koffi/index.js" 2>/dev/null; then
  ok "koffi index.js still has the (unmodified) linux_loong64 branch"
else
  bad "koffi index.js does not mention linux_loong64"
fi

# No other x86_64 addon sneaks into a Linux require path.
for module in "@baidu/round-corners" "macos-notification-state" "windows-notification-state"; do
  if [ -d "${BUILD}/stage-app/node_modules/${module}" ]; then
    if grep -rqs "require(.*${module}" "${BUILD}/stage-app/dist" 2>/dev/null; then
      bad "app code references ${module} unconditionally"
    else
      ok "${module} is not required on Linux"
    fi
  fi
done

# ---------------------------------------------------------------------------
# 2. JavaScript hash policy
# ---------------------------------------------------------------------------

info "verifying app.asar JavaScript hashes (0 changes allowed)"
if [ ! -f "${APP_EXTRACT}/package.json" ]; then
  bad "original app.asar extraction not available at ${APP_EXTRACT}"
else
  if node "${NATIVE_DIR}/verify-asar-js-hashes.mjs" \
      --asar "${BUILD}/resources/app.asar" \
      --reference "$APP_EXTRACT" \
      --out "${TMP}/verify" >"${TMP}/verify.log" 2>&1; then
    ok "verify-asar-js-hashes.mjs passed"
  else
    bad "verify-asar-js-hashes.mjs failed"
    tail -40 "${TMP}/verify.log"
  fi

  if [ -f "${TMP}/verify/verify.json" ]; then
    js_total="$(node -p "require('${TMP}/verify/verify.json').js_files")"
    js_changed="$(node -p "require('${TMP}/verify/verify.json').js_changed")"
    violations="$(node -p "require('${TMP}/verify/verify.json').violations.length")"
    check_eq "*.js files counted in repacked asar" "31367" "$js_total"
    check_eq "*.js files changed" "0" "$js_changed"
    check_eq "asar content violations" "0" "$violations"

    if [ "$(node -p "require('${TMP}/verify/verify.json').node_files_changed")" = "3" ]; then
      ok "exactly 3 x86_64 .node files were replaced"
    else
      bad "unexpected number of replaced .node files"
    fi
    if [ "$(node -p "require('${TMP}/verify/verify.json').files_added")" = "1" ]; then
      ok "exactly 1 file was added (koffi linux_loong64/koffi.node)"
    else
      bad "unexpected number of added files"
    fi
  fi

  if [ -f "${BUILD}/resources/app.asar.sha256" ]; then
    recorded="$(cut -d' ' -f1 "${BUILD}/resources/app.asar.sha256")"
    actual="$(sha256sum "${BUILD}/resources/app.asar" | cut -d' ' -f1)"
    check_eq "app.asar sha256 matches recorded value" "$recorded" "$actual"
  else
    bad "missing ${BUILD}/resources/app.asar.sha256"
  fi
fi

# ---------------------------------------------------------------------------
# 3. Test application on the real loong64 Electron runtime
# ---------------------------------------------------------------------------

info "running test-app on loong64 Electron (headless)"
if [ ! -f "${BUILD}/test-app/main.js" ] || [ ! -f "${BUILD}/test-app/libt07_trivial.so" ]; then
  bad "test-app is not built"
else
  mkdir -p "${TMP}/home" "${TMP}/xdg-config" "${TMP}/xdg-cache" "${TMP}/xdg-runtime"
  chmod 700 "${TMP}/xdg-runtime"

  RUNNER=()
  if [ -z "${DISPLAY:-}" ] || ! xdpyinfo >/dev/null 2>&1; then
    # Xvfb on LoongArch crashes while initialising the GLX/gsgpu winsys, so
    # GLX is disabled; the test only needs plain X11 windows and XTest.
    RUNNER=(xvfb-run -a -s "-screen 0 1280x1024x24 -extension GLX")
  fi

  # Serialise GUI runs with other suites (guideline 2.6.4).
  GUI_LOCK="${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock"
  run_gui() {
    env HOME="${TMP}/home" \
        XDG_CONFIG_HOME="${TMP}/xdg-config" \
        XDG_CACHE_HOME="${TMP}/xdg-cache" \
        XDG_RUNTIME_DIR="${TMP}/xdg-runtime" \
        BE_APP_ASAR="${BUILD}/resources/app.asar" \
        BE_BETTERCOMPARE_FIXTURE="$FIXTURE" \
        BE_T07_REPORT="${TMP}/test-app-report.json" \
        timeout 180 "${RUNNER[@]}" "$ELECTRON_BIN" "${BUILD}/test-app" \
          --no-sandbox --disable-gpu --disable-dev-shm-usage
  }

  if command -v flock >/dev/null 2>&1; then
    ( flock -x 9; run_gui ) 9>"${GUI_LOCK}" >"${TMP}/test-app.log" 2>&1
    rc=$?
  else
    run_gui >"${TMP}/test-app.log" 2>&1
    rc=$?
  fi

  if [ "$rc" -eq 0 ] && grep -q 'T07 TEST-APP OK' "${TMP}/test-app.log"; then
    ok "test-app exited 0 on Electron $(grep -o 'electron [0-9.]*' "${TMP}/test-app.log" | head -1)"
  else
    bad "test-app failed (exit $rc)"
    tail -40 "${TMP}/test-app.log"
  fi

  if grep -q 'koffi loads and calls a loong64 .so' "${TMP}/test-app.log"; then
    ok "koffi loaded and executed a loong64 .so from the repacked asar"
  else
    bad "koffi test did not run"
  fi
  if grep -q 'BetterCompare matches original x86_64 addon' "${TMP}/test-app.log"; then
    ok "BetterCompare matches original x86_64 addon and JS reference"
  else
    bad "BetterCompare equivalence test did not run"
  fi
  if grep -q 'uiohook-napi starts/stops the X11 hook' "${TMP}/test-app.log"; then
    ok "uiohook-napi loaded and started/stopped"
  else
    bad "uiohook-napi test did not run"
  fi
  if grep -q 'panel-window MakeKeyWindow/MakePanel/MakeWindow' "${TMP}/test-app.log"; then
    ok "electron-panel-window loaded and ran MakeKeyWindow/MakePanel/MakeWindow"
  else
    bad "electron-panel-window test did not run"
  fi

  if [ -f "${TMP}/test-app-report.json" ]; then
    arch="$(node -p "require('${TMP}/test-app-report.json').arch" 2>/dev/null)"
    check_eq "test-app process arch" "loong64" "$arch"
  fi
fi

# ---------------------------------------------------------------------------

echo
if [ "$FAIL" -eq 0 ]; then
  echo "native_addons: PASS (${PASS} checks)"
  exit 0
fi
echo "native_addons: FAIL (${FAIL} failed, ${PASS} passed)"
exit 1
