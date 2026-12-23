#!/usr/bin/env bash
# Smoke test for the Weft-bridged app tree.
# Usage: tests/smoke.sh [APP_DIR]   (default: build/stage/opt/baidunetdisk)
set -euo pipefail
HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
WB=$(cd "$HERE/.." && pwd)
APP=$(realpath -m "${1:-$WB/build/stage/opt/baidunetdisk}")
[[ -x "$APP/baidunetdisk" ]] || { echo "missing $APP/baidunetdisk" >&2; exit 2; }
[[ -f "$APP/weft/libweft.so" && -f "$APP/weft/libweft-engine.so" && -x "$APP/weft/weft-exec" ]] || {
  echo "missing Weft runtime in $APP/weft" >&2; exit 2;
}
[[ ! -e "$APP/nbl" ]] || { echo "unexpected nbl dir in $APP" >&2; exit 1; }

RUN=$(mktemp -d "${TMPDIR:-/tmp}/opencode/weft-smoke.XXXXXX")
XVFB_PID=""
APP_PID=""
cleanup() {
  if [[ -n ${APP_PID:-} ]]; then
    kill -TERM -- "-$APP_PID" 2>/dev/null || true
    sleep 0.5
    kill -KILL -- "-$APP_PID" 2>/dev/null || true
    wait "$APP_PID" 2>/dev/null || true
  fi
  [[ -n $XVFB_PID ]] && kill "$XVFB_PID" 2>/dev/null || true
  rm -rf "$RUN"
}
trap cleanup EXIT

DISPLAY_NUM=${WEFT_TEST_DISPLAY:-:99}
if ! DISPLAY="$DISPLAY_NUM" xdpyinfo >/dev/null 2>&1; then
  Xvfb "$DISPLAY_NUM" -screen 0 1280x800x24 -extension GLX >"$RUN/xvfb.log" 2>&1 &
  XVFB_PID=$!
  sleep 1
fi

mkdir -p "$RUN/home" "$RUN/xdg/run" "$RUN/xdg/config" "$RUN/xdg/cache"
env -u LD_PRELOAD -u LD_LIBRARY_PATH \
  DISPLAY="$DISPLAY_NUM" HOME="$RUN/home" \
  XDG_CONFIG_HOME="$RUN/xdg/config" XDG_CACHE_HOME="$RUN/xdg/cache" \
  XDG_RUNTIME_DIR="$RUN/xdg/run" BE_DEBUG=1 \
  setsid "$APP/baidunetdisk" --no-sandbox --disable-gpu >"$RUN/app.log" 2>&1 &
APP_PID=$!

ok=0
for _ in $(seq 1 35); do
  if grep -q 'browser engine version: 1\.3\.7\.42' "$RUN/app.log" 2>/dev/null &&
     DISPLAY="$DISPLAY_NUM" xwininfo -root -tree 2>/dev/null | grep -q '"百度网盘"'; then
    ok=1; break
  fi
  kill -0 "$APP_PID" 2>/dev/null || break
  sleep 1
done

echo "--- log excerpts ---"
grep -E '\[be-weft\]|browser engine version|weft-engine|Error:|SIGSEGV|core dumped' "$RUN/app.log" | head -30 || true

if [[ $ok -ne 1 ]]; then
  echo "SMOKE FAIL: window/version not ready" >&2
  tail -60 "$RUN/app.log" >&2 || true
  exit 1
fi
if ! grep -q "weft/libweft-engine.so" "/proc/$APP_PID/maps" 2>/dev/null; then
  echo "SMOKE FAIL: libweft-engine.so not mapped in app process" >&2; exit 1
fi
# Keep the app alive past the engine's background ExitManager exit(0)
# (~3-5 s after global_init) to verify the configured park policy works.
for _ in $(seq 1 10); do
  sleep 1
  if ! kill -0 "$APP_PID" 2>/dev/null; then
    echo "SMOKE FAIL: app exited during post-ready soak" >&2
    tail -60 "$RUN/app.log" >&2 || true
    exit 1
  fi
done
if grep -Eq 'Received signal 11|SIGSEGV|SIGABRT|core dumped|guest fatal signal' "$RUN/app.log"; then
  echo "SMOKE FAIL: crash marker in app log" >&2
  grep -E 'Received signal|SIGSEGV|SIGABRT|core dumped|guest fatal signal' "$RUN/app.log" | head -20 >&2
  exit 1
fi
if pgrep -x be-server >/dev/null 2>&1; then
  echo "SMOKE FAIL: unexpected be-server process" >&2; exit 1
fi
if find "$RUN/xdg/run" -type s 2>/dev/null | grep -q .; then
  echo "SMOKE FAIL: unexpected socket in runtime dir" >&2; exit 1
fi
if [[ ! -e "$RUN/home/.config/baidunetdisk/AppData/at_trche" ]]; then
  echo "SMOKE FAIL: global_init side effect missing" >&2; exit 1
fi
echo "SMOKE OK (pid $APP_PID, version 1.3.7.42, window 百度网盘, Weft in-process, no be-server)"
