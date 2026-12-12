#!/usr/bin/env bash
#
# T23 -- performance & regression harness.
#
# Measures:
#   * cold startup-to-main-window (private Xvfb, fresh HOME);
#   * main Electron RSS + be-server RSS;
#   * proxy RPC latency (ctypes, 1000 calls: get_version / get_param_by_id);
#   * a soak with per-10s server count, request counter and RSS.
#
# Optional LATX baseline: /opt/baidunetdisk (read-only, cold translation).
#
# Usage (serialise with the shared GUI lock):
#   flock /tmp/opencode/be-gui.lock tests/perf/run.sh --stage build/T22/stage --soak 60
#   tests/perf/run.sh --stage build/T22/stage --soak 60 --baseline
#
# Output: build/T23/perf-<UTC>.json, build/T23/perf-latest.json,
#         build/T23/report.txt
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib.sh
. "$HERE/lib.sh"

STAGE=""
OUT=""
SOAK_SECONDS=60
CALLS=1000
SETTLE_MS=5000
PARAM_ID=9
BASELINE=0
BASELINE_APP=/opt/baidunetdisk
# +rpc1 installs the native package at the same path; then /opt is NOT a LATX
# baseline. Detect the bridged layout and skip instead of misreporting.
IS_RPC_INSTALL=0
if [[ -f "$BASELINE_APP/libbrowserengine-x86_64.so" && -f "$BASELINE_APP/be-server" ]]; then
  IS_RPC_INSTALL=1
fi

usage() {
  cat <<'EOF'
usage: run.sh --stage DIR [--baseline] [--soak SECONDS] [--calls N]

  --stage DIR      staged app root (contains opt/baidunetdisk) (required)
  --baseline       also measure /opt/baidunetdisk (LATX, read-only)
  --baseline-app   baseline app directory (default /opt/baidunetdisk)
  --soak SECONDS   soak duration; 0 disables (default 60)
  --calls N        measured bridge calls per function (default 1000)
  --settle-ms MS   RSS settle window after the window appears (default 5000)
  --param-id ID    browser_engine_get_param_by_id id for latency (default 9)
  --out DIR        output directory (default build/T23)
  -h, --help       this text

Passing --baseline performs a cold LATX run; its startup includes JIT
translation and is reported for comparison only, not asserted.
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --stage) STAGE=${2:?--stage needs DIR}; shift 2 ;;
    --baseline) BASELINE=1; shift ;;
    --baseline-app) BASELINE_APP=${2:?--baseline-app needs DIR}; shift 2 ;;
    --soak) SOAK_SECONDS=${2:?--soak needs SECONDS}; shift 2 ;;
    --calls) CALLS=${2:?--calls needs N}; shift 2 ;;
    --settle-ms) SETTLE_MS=${2:?--settle-ms needs MS}; shift 2 ;;
    --param-id) PARAM_ID=${2:?--param-id needs ID}; shift 2 ;;
    --out) OUT=${2:?--out needs DIR}; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) echo "run.sh: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

[[ -n $STAGE ]] || { usage >&2; exit 2; }
[[ $SOAK_SECONDS =~ ^[0-9]+$ ]] || perf_die "--soak must be an integer"
[[ $CALLS =~ ^[0-9]+$ ]] && (( CALLS > 0 )) || perf_die "--calls must be positive"
[[ $SETTLE_MS =~ ^[0-9]+$ ]] || perf_die "--settle-ms must be an integer"

for tool in Xvfb xwininfo xdpyinfo python3 jq flock; do
  perf_have "$tool" || perf_die "required tool not found: $tool"
done

STAGE=$(realpath "$STAGE")
if [[ -x "$STAGE/opt/baidunetdisk/baidunetdisk" ]]; then
  APP="$STAGE/opt/baidunetdisk"
elif [[ -x "$STAGE/baidunetdisk" ]]; then
  APP="$STAGE"
else
  perf_die "no staged app under $STAGE (expected opt/baidunetdisk/baidunetdisk)"
fi

OUT=${OUT:-$PERF_RB/build/T23}
mkdir -p "$OUT"
OUT=$(realpath "$OUT")

perf_init
perf_lock
perf_log "stage: $APP"
perf_log "output: $OUT"
perf_log "lock: ${PERF_LOCK_HELD}"

TS=$(date -u +%Y%m%dT%H%M%SZ)
NATIVE_JSON="$PERF_TMP/native.json"
BASELINE_JSON="$PERF_TMP/baseline.json"
LATENCY_JSON="$PERF_TMP/latency.json"
SOAK_JSON="$PERF_TMP/soak.json"
CHECKS_JSONL="$PERF_TMP/checks.jsonl"
: > "$CHECKS_JSONL"

kb_to_mb() { awk -v kb="$1" 'BEGIN { printf "%.1f", kb / 1024.0 }'; }

record_check() {
  local name=$1 status=$2 detail=$3
  jq -n --arg name "$name" --arg status "$status" --arg detail "$detail" \
    '{name:$name, status:$status, detail:$detail}' >> "$CHECKS_JSONL"
  if [[ $status == PASS ]]; then
    printf '   [PASS] %-18s %s\n' "$name" "$detail"
  elif [[ $status == SKIP ]]; then
    printf '   [SKIP] %-18s %s\n' "$name" "$detail"
  else
    printf '   [FAIL] %-18s %s\n' "$name" "$detail"
    FAILED=1
  fi
}
FAILED=0

# ---------------------------------------------------------------------------
# 1. native startup + RSS
# ---------------------------------------------------------------------------
perf_log "native: cold start on a private Xvfb"
if ! perf_measure_startup "$APP" native "$SETTLE_MS"; then
  perf_die "native app did not reach a main window"
fi
NATIVE_STARTUP_MS=$PERF_STARTUP_MS
NATIVE_WINDOW_ID=$PERF_WINDOW_ID
NATIVE_MAIN_KB=$PERF_MAIN_RSS_KB
NATIVE_SERVER_KB=$PERF_SERVER_RSS_KB
NATIVE_TOTAL_KB=$((NATIVE_MAIN_KB + NATIVE_SERVER_KB))
NATIVE_LEFTOVER=$PERF_STARTUP_LEFTOVER
perf_log "native: window ${NATIVE_STARTUP_MS} ms, main $(kb_to_mb "$NATIVE_MAIN_KB") MB, server $(kb_to_mb "$NATIVE_SERVER_KB") MB"

jq -n \
  --arg app "$APP" \
  --argjson startup_ms "$NATIVE_STARTUP_MS" \
  --arg window_id "$NATIVE_WINDOW_ID" \
  --argjson main_rss_kb "$NATIVE_MAIN_KB" \
  --argjson server_rss_kb "$NATIVE_SERVER_KB" \
  --argjson total_rss_kb "$NATIVE_TOTAL_KB" \
  --argjson leftover_servers "$NATIVE_LEFTOVER" \
  '{app:$app, startup_ms:$startup_ms, window_id:$window_id,
    main_rss_kb:$main_rss_kb, server_rss_kb:$server_rss_kb,
    total_rss_kb:$total_rss_kb, leftover_servers:$leftover_servers}' \
  > "$NATIVE_JSON"

# ---------------------------------------------------------------------------
# 2. bridge latency
# ---------------------------------------------------------------------------
perf_log "bridge latency: $CALLS calls via ctypes"
if ! python3 "$HERE/latency.py" \
      --app-dir "$APP" --calls "$CALLS" --param-id "$PARAM_ID" \
      --tmp-base "$PERF_TMP" --out "$LATENCY_JSON"; then
  perf_die "latency harness failed"
fi
LAT_VERSION_AVG=$(jq -r '.get_version_us.avg' "$LATENCY_JSON")
LAT_PARAM_AVG=$(jq -r '.get_param_by_id_us.avg' "$LATENCY_JSON")
perf_log "bridge: get_version ${LAT_VERSION_AVG} us, get_param_by_id ${LAT_PARAM_AVG} us"

# ---------------------------------------------------------------------------
# 3. optional LATX baseline
# ---------------------------------------------------------------------------
if [[ $BASELINE -eq 1 && $IS_RPC_INSTALL -eq 1 ]]; then
  perf_log "skip baseline: $BASELINE_APP is the native +rpc1 install, not LATX"
  BASELINE=0
fi

if [[ $BASELINE -eq 1 ]]; then
  [[ -x "$BASELINE_APP/baidunetdisk" ]] || perf_die "baseline app not found: $BASELINE_APP"
  perf_log "baseline: cold LATX start from $BASELINE_APP"
  if ! perf_measure_startup "$BASELINE_APP" baseline "$SETTLE_MS"; then
    perf_die "baseline app did not reach a main window"
  fi
  B_STARTUP=$PERF_STARTUP_MS
  B_MAIN=$PERF_MAIN_RSS_KB
  B_SERVER=$PERF_SERVER_RSS_KB
  B_TOTAL=$((B_MAIN + B_SERVER))
  jq -n \
    --arg app "$BASELINE_APP" \
    --argjson startup_ms "$B_STARTUP" \
    --argjson main_rss_kb "$B_MAIN" \
    --argjson server_rss_kb "$B_SERVER" \
    --argjson total_rss_kb "$B_TOTAL" \
    '{app:$app, startup_ms:$startup_ms, main_rss_kb:$main_rss_kb,
      server_rss_kb:$server_rss_kb, total_rss_kb:$total_rss_kb}' \
    > "$BASELINE_JSON"
  perf_log "baseline: window ${B_STARTUP} ms, main $(kb_to_mb "$B_MAIN") MB"
else
  echo 'null' > "$BASELINE_JSON"
fi

# ---------------------------------------------------------------------------
# 4. soak
# ---------------------------------------------------------------------------
SOAK_SERVER_MIN=0
SOAK_SERVER_MAX=0
SOAK_REQUESTS_START=0
SOAK_REQUESTS_END=0
SOAK_FIRST_KB=0
SOAK_BASE_KB=0
SOAK_LAST_KB=0
SOAK_GROWTH_KB=0
SOAK_MARGIN_KB=0
SOAK_LEFTOVER=0
SOAK_UNIQUE_SERVERS=0
SOAK_THREADS_LAST=0
SOAK_SAMPLES_JSONL="$PERF_TMP/soak-samples.jsonl"
: > "$SOAK_SAMPLES_JSONL"

if (( SOAK_SECONDS > 0 )); then
  perf_log "soak: ${SOAK_SECONDS}s, sampling every 10s"
  perf_start_xvfb || perf_die "could not start Xvfb for soak"
  PERF_APP=$APP
  perf_new_home soak
  TRACE="$PERF_TMP/soak-trace.jsonl"
  : > "$TRACE"
  perf_launch_app "$APP" "$PERF_TMP/soak.log" "$TRACE"
  PERF_APP_PID=$!
  if ! perf_wait_window 60000 "$PERF_APP_PID" >/dev/null; then
    perf_log "soak: no main window (log: $PERF_TMP/soak.log)"
    perf_quit_app "$APP"
    perf_stop_xvfb
    perf_die "soak app did not reach a main window"
  fi
  # Ensure the server is up before the first sample.
  for _ in $(seq 1 100); do
    perf_sample_processes "$APP"
    (( ${#PERF_SERVER_PIDS[@]} > 0 )) && break
    sleep 0.1
  done
  (( ${#PERF_SERVER_PIDS[@]} > 0 )) || perf_die "soak: be-server never appeared"

  SOAK_START_NS=$(date +%s%N)
  NEXT_MS=0
  SAMPLE_IDX=0
  while (( NEXT_MS <= SOAK_SECONDS * 1000 )); do
    now_ms=$(( ($(date +%s%N) - SOAK_START_NS) / 1000000 ))
    if (( now_ms < NEXT_MS )); then
      wait_ms=$(( NEXT_MS - now_ms ))
      sleep "$(printf '%d.%03d' $((wait_ms / 1000)) $((wait_ms % 1000)))"
      now_ms=$(( ($(date +%s%N) - SOAK_START_NS) / 1000000 ))
    fi
    perf_sample_processes "$APP"
    SAMPLE_MAIN=$PERF_MAIN_KB
    SAMPLE_SERVER=$PERF_SERVER_KB
    SAMPLE_TOTAL=$((SAMPLE_MAIN + SAMPLE_SERVER))
    SAMPLE_COUNT=${#PERF_SERVER_PIDS[@]}
    SAMPLE_REQUESTS=$(grep -c '"layer":"proxy-c"' "$TRACE" 2>/dev/null || true)
    SAMPLE_FDS=$(perf_fd_count "$PERF_APP_PID")
    SAMPLE_THREADS=0
    for p in "${PERF_SERVER_PIDS[@]:-}"; do
      [[ -n $p ]] || continue
      SAMPLE_THREADS=$((SAMPLE_THREADS + $(perf_thread_count "$p")))
    done

    jq -n \
      --argjson t_ms "$now_ms" \
      --argjson server_count "$SAMPLE_COUNT" \
      --argjson requests "$SAMPLE_REQUESTS" \
      --argjson main_rss_kb "$SAMPLE_MAIN" \
      --argjson server_rss_kb "$SAMPLE_SERVER" \
      --argjson total_rss_kb "$SAMPLE_TOTAL" \
      --argjson main_fds "$SAMPLE_FDS" \
      --argjson server_threads "$SAMPLE_THREADS" \
      '{t_ms:$t_ms, server_count:$server_count, requests:$requests,
        main_rss_kb:$main_rss_kb, server_rss_kb:$server_rss_kb,
        total_rss_kb:$total_rss_kb, main_fds:$main_fds,
        server_threads:$server_threads}' \
      >> "$SOAK_SAMPLES_JSONL"

    if (( SAMPLE_IDX == 0 )); then
      SOAK_SERVER_MIN=$SAMPLE_COUNT
      SOAK_SERVER_MAX=$SAMPLE_COUNT
      SOAK_REQUESTS_START=$SAMPLE_REQUESTS
      SOAK_FIRST_KB=$SAMPLE_TOTAL
    else
      (( SAMPLE_COUNT < SOAK_SERVER_MIN )) && SOAK_SERVER_MIN=$SAMPLE_COUNT
      (( SAMPLE_COUNT > SOAK_SERVER_MAX )) && SOAK_SERVER_MAX=$SAMPLE_COUNT
    fi
    # Leak growth starts after the 10s warm-up sample; startup allocation is
    # not a leak and would otherwise dominate a short soak.
    if (( SOAK_BASE_KB == 0 && now_ms >= 10000 )); then
      SOAK_BASE_KB=$SAMPLE_TOTAL
    fi
    SOAK_REQUESTS_END=$SAMPLE_REQUESTS
    SOAK_THREADS_LAST=$SAMPLE_THREADS
    SOAK_LAST_KB=$SAMPLE_TOTAL
    SAMPLE_IDX=$((SAMPLE_IDX + 1))
    NEXT_MS=$((NEXT_MS + 10000))
  done

  SOAK_UNIQUE_SERVERS=${#PERF_SERVER_SEEN[@]}
  perf_quit_app "$APP"
  SOAK_LEFTOVER=$PERF_LEFTOVER_SERVERS
  perf_stop_xvfb

  (( SOAK_BASE_KB == 0 )) && SOAK_BASE_KB=$SOAK_FIRST_KB
  SOAK_GROWTH_KB=$((SOAK_LAST_KB - SOAK_BASE_KB))
  (( SOAK_GROWTH_KB < 0 )) && SOAK_GROWTH_KB=0
  SOAK_MARGIN_KB=$((SOAK_BASE_KB / 10))
  (( SOAK_MARGIN_KB < 65536 )) && SOAK_MARGIN_KB=65536

  jq -s '.' "$SOAK_SAMPLES_JSONL" > "$PERF_TMP/soak-samples.json"
  jq -n \
    --argjson seconds "$SOAK_SECONDS" \
    --argjson interval_s 10 \
    --slurpfile samples "$PERF_TMP/soak-samples.json" \
    --argjson server_min "$SOAK_SERVER_MIN" \
    --argjson server_max "$SOAK_SERVER_MAX" \
    --argjson unique_servers "$SOAK_UNIQUE_SERVERS" \
    --argjson requests_start "$SOAK_REQUESTS_START" \
    --argjson requests_end "$SOAK_REQUESTS_END" \
    --argjson first_total_kb "$SOAK_FIRST_KB" \
    --argjson base_total_kb "$SOAK_BASE_KB" \
    --argjson last_total_kb "$SOAK_LAST_KB" \
    --argjson growth_kb "$SOAK_GROWTH_KB" \
    --argjson margin_kb "$SOAK_MARGIN_KB" \
    --argjson leftover_servers "$SOAK_LEFTOVER" \
    --argjson server_threads_last "$SOAK_THREADS_LAST" \
    '{seconds:$seconds, interval_s:$interval_s, samples:$samples[0],
      server_count_min:$server_min, server_count_max:$server_max,
      unique_server_pids:$unique_servers,
      requests_start:$requests_start, requests_end:$requests_end,
      first_total_rss_kb:$first_total_kb, base_total_rss_kb:$base_total_kb,
      last_total_rss_kb:$last_total_kb,
      rss_growth_kb:$growth_kb, rss_margin_kb:$margin_kb,
      server_threads_last:$server_threads_last,
      leak_baseline:"first sample at >= 10s (warm-up excluded)",
      leftover_servers:$leftover_servers}' \
    > "$SOAK_JSON"
else
  echo 'null' > "$SOAK_JSON"
fi

# ---------------------------------------------------------------------------
# 5. thresholds
# ---------------------------------------------------------------------------
NATIVE_TOTAL_MB=$(kb_to_mb "$NATIVE_TOTAL_KB")
NATIVE_MAIN_MB=$(kb_to_mb "$NATIVE_MAIN_KB")
NATIVE_SERVER_MB=$(kb_to_mb "$NATIVE_SERVER_KB")

if (( NATIVE_STARTUP_MS < 5000 )); then
  record_check startup PASS "native startup-to-window ${NATIVE_STARTUP_MS} ms < 5000 ms"
else
  record_check startup FAIL "native startup-to-window ${NATIVE_STARTUP_MS} ms >= 5000 ms"
fi

if awk -v v="$LAT_VERSION_AVG" 'BEGIN{exit !(v < 2000)}'; then
  record_check latency_version PASS "get_version avg ${LAT_VERSION_AVG} us < 2000 us"
else
  record_check latency_version FAIL "get_version avg ${LAT_VERSION_AVG} us >= 2000 us"
fi
if awk -v v="$LAT_PARAM_AVG" 'BEGIN{exit !(v < 2000)}'; then
  record_check latency_param PASS "get_param_by_id avg ${LAT_PARAM_AVG} us < 2000 us"
else
  record_check latency_param FAIL "get_param_by_id avg ${LAT_PARAM_AVG} us >= 2000 us"
fi

if awk -v v="$NATIVE_TOTAL_MB" 'BEGIN{exit !(v < 700)}'; then
  record_check rss PASS "total RSS ${NATIVE_TOTAL_MB} MB < 700 MB"
else
  record_check rss FAIL "total RSS ${NATIVE_TOTAL_MB} MB >= 700 MB"
fi

if (( SOAK_SECONDS > 0 )); then
  if (( SOAK_SERVER_MIN == SOAK_SERVER_MAX && SOAK_SERVER_MIN > 0 )); then
    record_check soak_server PASS "server count constant at ${SOAK_SERVER_MIN} (unique PID(s): ${SOAK_UNIQUE_SERVERS})"
  else
    record_check soak_server FAIL "server count changed: min=${SOAK_SERVER_MIN} max=${SOAK_SERVER_MAX}"
  fi
  if (( SOAK_LEFTOVER == 0 )); then
    record_check soak_leftover PASS "no be-server left after quit"
  else
    record_check soak_leftover FAIL "${SOAK_LEFTOVER} be-server process(es) left after quit"
  fi
  if (( SOAK_GROWTH_KB <= SOAK_MARGIN_KB )); then
    record_check soak_rss PASS "RSS growth $(kb_to_mb "$SOAK_GROWTH_KB") MB <= margin $(kb_to_mb "$SOAK_MARGIN_KB") MB"
  else
    record_check soak_rss FAIL "RSS growth $(kb_to_mb "$SOAK_GROWTH_KB") MB > margin $(kb_to_mb "$SOAK_MARGIN_KB") MB"
  fi
else
  record_check soak_server SKIP "soak disabled (--soak 0)"
  record_check soak_leftover SKIP "soak disabled (--soak 0)"
  record_check soak_rss SKIP "soak disabled (--soak 0)"
fi

# ---------------------------------------------------------------------------
# 6. JSON + human report
# ---------------------------------------------------------------------------
jq -s '.' "$CHECKS_JSONL" > "$PERF_TMP/checks.json"

REF_STARTUP=4740
REF_MAIN_MB=215
REF_SERVER_MB=155
REF_TOTAL_MB=370
REF_BASELINE_MS=9950
REF_BASELINE_MB=638
REF_LAT_VERSION=857
REF_LAT_PARAM=305

RESULT=PASS
[[ $FAILED -eq 1 ]] && RESULT=FAIL

jq -n \
  --arg task T23 \
  --arg generated "$(date -u +%Y-%m-%dT%H:%M:%SZ)" \
  --arg stage "$STAGE" \
  --arg app "$APP" \
  --arg result "$RESULT" \
  --arg uname "$(uname -m)" \
  --arg loadavg "$(cut -d' ' -f1-3 /proc/loadavg)" \
  --slurpfile native "$NATIVE_JSON" \
  --slurpfile baseline "$BASELINE_JSON" \
  --slurpfile latency "$LATENCY_JSON" \
  --slurpfile soak "$SOAK_JSON" \
  --slurpfile checks "$PERF_TMP/checks.json" \
  --argjson ref_startup "$REF_STARTUP" \
  --argjson ref_main_mb "$REF_MAIN_MB" \
  --argjson ref_server_mb "$REF_SERVER_MB" \
  --argjson ref_total_mb "$REF_TOTAL_MB" \
  --argjson ref_baseline_ms "$REF_BASELINE_MS" \
  --argjson ref_baseline_mb "$REF_BASELINE_MB" \
  --argjson ref_lat_version "$REF_LAT_VERSION" \
  --argjson ref_lat_param "$REF_LAT_PARAM" \
  '{
    task:$task, generated:$generated, result:$result,
    stage:$stage, app:$app,
    environment:{arch:$uname, loadavg:$loadavg,
                 flags:"--no-sandbox --disable-gpu --disable-dev-shm-usage",
                 display:"private Xvfb", home:"fresh temp HOME"},
    native:$native[0], baseline:$baseline[0],
    latency:$latency[0], soak:$soak[0], checks:$checks[0],
    thresholds:{startup_ms_max:5000, latency_us_max:2000,
                total_rss_mb_max:700,
                soak_server_count:"constant and > 0",
                soak_rss_growth_mb:"max(64, 10% of the post-warm-up sample)"},
    reference:{native_startup_ms:$ref_startup,
               native_main_rss_mb:$ref_main_mb,
               native_server_rss_mb:$ref_server_mb,
               native_total_rss_mb:$ref_total_mb,
               baseline_startup_ms:$ref_baseline_ms,
               baseline_rss_mb:$ref_baseline_mb,
               latency_get_version_us:$ref_lat_version,
               latency_get_param_by_id_us:$ref_lat_param}
  }' > "$OUT/perf-$TS.json"
cp "$OUT/perf-$TS.json" "$OUT/perf-latest.json"

REPORT="$OUT/report.txt"
{
  echo "T23 performance report  ($(date -u +%Y-%m-%dT%H:%M:%SZ))"
  echo "stage: $APP"
  echo "result: $RESULT"
  echo
  printf '%-28s %-16s %-16s %s\n' "metric" "native" "baseline" "lead ref"
  if [[ $BASELINE -eq 1 ]]; then
    printf '%-28s %-16s %-16s %s\n' "startup-to-window (ms)" "$NATIVE_STARTUP_MS" "$B_STARTUP" "$REF_BASELINE_MS (LATX)"
    printf '%-28s %-16s %-16s %s\n' "main RSS (MB)" "$NATIVE_MAIN_MB" "$(kb_to_mb "$B_MAIN")" "$REF_MAIN_MB"
    printf '%-28s %-16s %-16s %s\n' "server RSS (MB)" "$NATIVE_SERVER_MB" "$(kb_to_mb "$B_SERVER")" "$REF_SERVER_MB"
    printf '%-28s %-16s %-16s %s\n' "total RSS (MB)" "$NATIVE_TOTAL_MB" "$(kb_to_mb "$B_TOTAL")" "$REF_TOTAL_MB"
  else
    printf '%-28s %-16s %-16s %s\n' "startup-to-window (ms)" "$NATIVE_STARTUP_MS" "-" "$REF_STARTUP"
    printf '%-28s %-16s %-16s %s\n' "main RSS (MB)" "$NATIVE_MAIN_MB" "-" "$REF_MAIN_MB"
    printf '%-28s %-16s %-16s %s\n' "server RSS (MB)" "$NATIVE_SERVER_MB" "-" "$REF_SERVER_MB"
    printf '%-28s %-16s %-16s %s\n' "total RSS (MB)" "$NATIVE_TOTAL_MB" "-" "$REF_TOTAL_MB"
  fi
  printf '%-28s %-16s %-16s %s\n' "get_version avg (us)" "$LAT_VERSION_AVG" "-" "$REF_LAT_VERSION"
  printf '%-28s %-16s %-16s %s\n' "get_param_by_id avg (us)" "$LAT_PARAM_AVG" "-" "$REF_LAT_PARAM"
  if (( SOAK_SECONDS > 0 )); then
    printf '%-28s %s\n' "soak server count" "${SOAK_SERVER_MIN}..${SOAK_SERVER_MAX} (unique ${SOAK_UNIQUE_SERVERS})"
    printf '%-28s %s\n' "soak requests" "${SOAK_REQUESTS_START} -> ${SOAK_REQUESTS_END}"
    printf '%-28s %s MB (margin %s MB, from t=10s)\n' "soak RSS growth" "$(kb_to_mb "$SOAK_GROWTH_KB")" "$(kb_to_mb "$SOAK_MARGIN_KB")"
    printf '%-28s %s\n' "soak leftovers after quit" "$SOAK_LEFTOVER"
    printf '%-28s %s\n' "be-server threads (last)" "$SOAK_THREADS_LAST"
  fi
  echo
  echo "thresholds: startup < 5000 ms, latency avg < 2000 us, total RSS < 700 MB,"
  echo "            soak server count constant, RSS growth <= max(64 MB, 10% of t>=10s)"
  echo "note: baseline is a cold LATX run; translation cost is part of startup."
  echo
} | tee "$REPORT"

printf '\njson: %s\n' "$OUT/perf-$TS.json"
printf 'report: %s\n' "$REPORT"

if [[ $FAILED -eq 1 ]]; then
  echo "T23 PERF RESULT: FAIL" >&2
  exit 1
fi
echo "T23 PERF RESULT: PASS"
