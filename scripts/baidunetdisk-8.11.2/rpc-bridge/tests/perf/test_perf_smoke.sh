#!/usr/bin/env bash
#
# T23 smoke test -- fast startup + 100 bridge calls.
#
# Run by:  tests/run_all.sh --suite perf
# Direct:  tests/perf/test_perf_smoke.sh
#
# Exits 77 (run_all SKIP) when neither a private Xvfb nor a usable DISPLAY is
# available.  The full harness is tests/perf/run.sh.
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib.sh
. "$HERE/lib.sh"

STAGE=${BE_PERF_STAGE:-$PERF_RB/build/T22/stage}
if [[ -x "$STAGE/opt/baidunetdisk/baidunetdisk" ]]; then
  APP="$STAGE/opt/baidunetdisk"
elif [[ -x "$STAGE/baidunetdisk" ]]; then
  APP="$STAGE"
else
  perf_log "FAIL: staged app not found under $STAGE (set BE_PERF_STAGE)"
  exit 1
fi

if ! perf_have Xvfb; then
  if ! perf_display_available; then
    echo "[SKIP] no Xvfb and no usable DISPLAY"
    exit 77
  fi
  PERF_USE_EXISTING_DISPLAY=1
fi

perf_init
perf_lock
perf_log "smoke stage: $APP"

if ! perf_measure_startup "$APP" smoke 1000; then
  perf_log "FAIL: app did not reach a main window"
  exit 1
fi
STARTUP_MS=$PERF_STARTUP_MS
MAIN_MB=$(awk -v kb="$PERF_MAIN_RSS_KB" 'BEGIN{printf "%.1f", kb/1024}')
SERVER_MB=$(awk -v kb="$PERF_SERVER_RSS_KB" 'BEGIN{printf "%.1f", kb/1024}')

LAT_JSON="$PERF_TMP/smoke-latency.json"
if ! python3 "$HERE/latency.py" --app-dir "$APP" --calls 100 --warmup 20 \
     --param-id 9 --tmp-base "$PERF_TMP" --out "$LAT_JSON"; then
  perf_log "FAIL: latency harness failed"
  exit 1
fi
V_AVG=$(jq -r '.get_version_us.avg' "$LAT_JSON")
P_AVG=$(jq -r '.get_param_by_id_us.avg' "$LAT_JSON")

perf_log "startup ${STARTUP_MS} ms, main ${MAIN_MB} MB, server ${SERVER_MB} MB"
perf_log "get_version ${V_AVG} us, get_param_by_id ${P_AVG} us (100 calls)"

FAILED=0
if (( STARTUP_MS < 5000 )); then
  echo "[PASS] startup ${STARTUP_MS} ms < 5000 ms"
else
  echo "[FAIL] startup ${STARTUP_MS} ms >= 5000 ms"
  FAILED=1
fi
if awk -v v="$V_AVG" 'BEGIN{exit !(v < 2000)}'; then
  echo "[PASS] get_version avg ${V_AVG} us < 2000 us"
else
  echo "[FAIL] get_version avg ${V_AVG} us >= 2000 us"
  FAILED=1
fi
if awk -v v="$P_AVG" 'BEGIN{exit !(v < 2000)}'; then
  echo "[PASS] get_param_by_id avg ${P_AVG} us < 2000 us"
else
  echo "[FAIL] get_param_by_id avg ${P_AVG} us >= 2000 us"
  FAILED=1
fi

if (( FAILED != 0 )); then
  perf_log "T23 SMOKE FAIL"
  exit 1
fi
perf_log "T23 SMOKE PASS"
