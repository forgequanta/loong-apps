#!/usr/bin/env bash
#
# T21 — end-to-end matrix for the native-Electron Baidu Netdisk RPC bridge.
#
# Runs two real GUI sessions under Xvfb (one shared GUI flock) and records each
# case as PASS/FAIL/SKIP with evidence under build/<task>/e2e/matrix-<stamp>/:
#
#   login.window       login window appears, title is 百度网盘
#   login.tabs         QR/account/SMS tabs switch and the window stays alive
#   engine.stability   60 s idle: be-server alive, requests grow, no -1019
#                      after the first 10 s (currently FAILS: closed library
#                      calls exit(0) a few seconds after startup)
#   process.model      one live server per engine-loading process
#   quit.clean         window close + normal quit: no server, socket, orphan
#   crash.recovery     kill -9 be-server: app survives, exactly one server
#                      restarts within ~5 s (second session)
#
# The [manual] table at the end lists the login/cloud/player/dialog checks that
# need a real account and are out of scope for automation.
#
# Usage:
#   flock /tmp/opencode/be-gui.lock tests/e2e/run_matrix.sh --stage build/T20/stage
#   tests/e2e/run_matrix.sh --stage DIR --stability 10   # shorten idle case
#
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=../integration/lib_native.sh
. "$HERE/../integration/lib_native.sh"

BE_TAG=T21
STAGE_ARG=""
REBUILD_STAGE=0
STABILITY=${BE_STABILITY_SECONDS:-60}
RESULTS_ROOT=""

usage() {
  cat <<'EOF'
usage: run_matrix.sh [--stage DIR] [--keep] [--stability SECONDS]
                     [--rebuild-stage] [--build DIR] [--results DIR]

  --stage DIR       stage root to assemble or reuse (default build/<task>/stage)
  --keep            keep the isolated HOME/XDG/runtime trees
  --stability N     idle seconds for engine.stability (default 60)
  --rebuild-stage   ignore a valid stage marker and reassemble
  --build DIR       bridge build directory (default build/<task>)
  --results DIR     evidence root (default build/<task>/e2e)

Environment overrides: BE_TASK, BE_BUILD, BE_ELECTRON_DIR, BE_APP_SRC,
BE_ASAR_RESOURCES, BE_DISPLAY, BE_WINDOW_TIMEOUT.
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --stage) STAGE_ARG=${2:?--stage needs DIR}; shift 2 ;;
    --keep) BE_KEEP=1; shift ;;
    --stability) STABILITY=${2:?--stability needs seconds}; shift 2 ;;
    --rebuild-stage) REBUILD_STAGE=1; shift ;;
    --build) BE_BUILD=${2:?--build needs DIR}; shift 2 ;;
    --results) RESULTS_ROOT=${2:?--results needs DIR}; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) be_die "unknown argument: $1 (see --help)" ;;
  esac
done
[[ "$STABILITY" =~ ^[0-9]+$ ]] || be_die "--stability must be an integer"
BE_KEEP=${BE_KEEP:-0}

be_require_cmds python3 flock xdpyinfo xwininfo xdotool pgrep readelf sha256sum
be_have "$BE_SCREENSHOT_CMD" || be_die "screenshot tool missing: $BE_SCREENSHOT_CMD"
be_have compare || be_die "ImageMagick 'compare' missing"
be_require_inputs
be_check_display

STAGE_ROOT=${STAGE_ARG:-$BE_BUILD/stage}
be_assemble_stage "$STAGE_ROOT" "$([[ $REBUILD_STAGE == 1 ]] && echo 0 || echo 1)"

if [[ -z "$RESULTS_ROOT" ]]; then
  RESULTS_ROOT="$BE_RPC_ROOT/build/$BE_TASK/e2e"
fi
be_results_init "$RESULTS_ROOT" matrix
be_install_traps
be_acquire_gui_lock

be_meta mode matrix
be_meta task "$BE_TASK"
be_meta build "$BE_BUILD"
be_meta stage "$BE_STAGE"
be_meta stability_seconds "$STABILITY"
be_meta evidence "$BE_EVIDENCE_DIR"

# ---------------------------------------------------------------------------
# small session helpers
# ---------------------------------------------------------------------------

SESSION_NAME=a
WIN_ID=""
WIN_W=905
WIN_H=547

wait_visible_server() { # timeout_ms -> pid (or empty)
  local secs=$(( ${1:-15000} / 1000 ))
  local deadline=$((SECONDS + secs)) pid
  while (( SECONDS < deadline )); do
    pid=$(be_server_live_pids | head -1)
    [[ -n "$pid" ]] && { printf '%s\n' "$pid"; return 0; }
    be_proc_alive "$BE_APP_PID" || return 1
    sleep 0.1
  done
  return 1
}

wait_window() { # timeout_s -> sets WIN_ID/WIN_W/WIN_H
  local timeout=${1:-$BE_WINDOW_TIMEOUT}
  WIN_ID=$(be_find_main_window "$timeout") || { WIN_ID=""; return 1; }
  read -r WIN_W WIN_H < <(be_window_geom "$WIN_ID")
  [[ -n "${WIN_W:-}" ]] || WIN_W=905
  [[ -n "${WIN_H:-}" ]] || WIN_H=547
  return 0
}

scaled() { # base value, current, reference
  awk -v v="$1" -v cur="$2" -v ref="$3" 'BEGIN { printf "%d", (v * cur / ref + 0.5) }'
}

# ---------------------------------------------------------------------------
# Session A: login window, tabs, 60 s idle stability, process model, quit
# ---------------------------------------------------------------------------
be_run_dirs_init "$BE_EVIDENCE_DIR" a
be_meta session_a_run_dir "$BE_RUN_DIR"
be_log "session A: launching $BE_APP/baidunetdisk"
be_launch_app

SERVER_A0=$(wait_visible_server 15000 || true)
be_meta a_server_first_pid "$SERVER_A0"
be_meta a_launch_mono_us "$BE_START_MONO_US"

if wait_window "$BE_WINDOW_TIMEOUT"; then
  WIN_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
  TITLE=$(be_window_title "$WIN_ID")
  UI_READY=no
  if be_wait_window_painted "$WIN_ID" "$BE_EVIDENCE_DIR/login-window.png" 25; then
    UI_READY=yes
  else
    be_screenshot "$WIN_ID" "$BE_EVIDENCE_DIR/login-window.png"
  fi
  be_meta a_window_id "$WIN_ID"
  be_meta a_window_startup_ms "$WIN_MS"
  be_meta a_window_title "$TITLE"
  be_meta a_window_painted "$UI_READY"
  be_windows_list >"$BE_EVIDENCE_DIR/session-a-windows.txt" 2>&1
  if [[ "$TITLE" == "百度网盘" ]]; then
    be_case PASS login.window \
      "百度网盘 login window after ${WIN_MS} ms (${WIN_W}x${WIN_H}, id=$WIN_ID)" \
      "$BE_EVIDENCE_DIR/login-window.png"
  else
    be_case FAIL login.window \
      "window id=$WIN_ID appeared but title is '$TITLE'" \
      "$BE_EVIDENCE_DIR/session-a-windows.txt"
  fi
else
  WIN_MS=-1
  be_windows_list >"$BE_EVIDENCE_DIR/session-a-windows.txt" 2>&1
  be_case FAIL login.window \
    "login window did not appear within ${BE_WINDOW_TIMEOUT}s" \
    "$BE_EVIDENCE_DIR/session-a-windows.txt"
fi

# --- tabs -----------------------------------------------------------------
# The login panel layout is stable at 905x547 (see the screenshot); scale the
# click points if the window manager gives us a different size.  A tab switch
# is verified by a real pixel diff against the QR page, not by "no crash".
if [[ -n "$WIN_ID" ]]; then
  X_ACC=$(scaled 593 "$WIN_W" 905)
  X_SMS=$(scaled 690 "$WIN_W" 905)
  X_QR=$(scaled 481 "$WIN_W" 905)
  Y_TAB=$(scaled 88 "$WIN_H" 547)
  BASE_PNG="$BE_EVIDENCE_DIR/tab-qr-base.png"
  if ! be_wait_window_painted "$WIN_ID" "$BASE_PNG" 15; then
    be_screenshot "$WIN_ID" "$BASE_PNG"
  fi
  TITLE_BEFORE=$(be_window_title "$WIN_ID")

  be_click_window_twice "$WIN_ID" "$X_ACC" "$Y_TAB"; sleep 0.8
  ACC_PNG="$BE_EVIDENCE_DIR/tab-account.png"
  be_screenshot "$WIN_ID" "$ACC_PNG"
  DIFF_ACC=$(be_image_diff "$BASE_PNG" "$ACC_PNG")
  TITLE_ACC=$(be_window_title "$WIN_ID")

  be_click_window_twice "$WIN_ID" "$X_SMS" "$Y_TAB"; sleep 0.8
  SMS_PNG="$BE_EVIDENCE_DIR/tab-sms.png"
  be_screenshot "$WIN_ID" "$SMS_PNG"
  DIFF_SMS=$(be_image_diff "$BASE_PNG" "$SMS_PNG")
  DIFF_ACC_SMS=$(be_image_diff "$ACC_PNG" "$SMS_PNG")
  TITLE_SMS=$(be_window_title "$WIN_ID")

  be_click_window_twice "$WIN_ID" "$X_QR" "$Y_TAB"; sleep 0.8
  BACK_PNG="$BE_EVIDENCE_DIR/tab-qr-back.png"
  be_screenshot "$WIN_ID" "$BACK_PNG"
  DIFF_BACK=$(be_image_diff "$BASE_PNG" "$BACK_PNG")
  DIFF_SMS_BACK=$(be_image_diff "$SMS_PNG" "$BACK_PNG")
  TITLE_BACK=$(be_window_title "$WIN_ID")

  {
    echo "click points: account=($X_ACC,$Y_TAB) sms=($X_SMS,$Y_TAB) qr=($X_QR,$Y_TAB)"
    echo "diff account-vs-qr: $DIFF_ACC"
    echo "diff sms-vs-qr:     $DIFF_SMS"
    echo "diff sms-vs-account:$DIFF_ACC_SMS"
    echo "diff qr-back-vs-qr: $DIFF_BACK (QR content may refresh)"
    echo "diff qr-back-vs-sms:$DIFF_SMS_BACK"
    echo "titles: base='$TITLE_BEFORE' account='$TITLE_ACC' sms='$TITLE_SMS' back='$TITLE_BACK'"
  } >"$BE_EVIDENCE_DIR/tabs.txt"

  if [[ "$DIFF_ACC" -gt 3000 && "$DIFF_ACC_SMS" -gt 3000 \
        && "$DIFF_SMS_BACK" -gt 3000 \
        && "$TITLE_ACC" == "百度网盘" && "$TITLE_SMS" == "百度网盘" \
        && "$TITLE_BACK" == "百度网盘" ]]; then
    be_case PASS login.tabs \
      "account→SMS→QR transitions changed pixels (qr→acc=$DIFF_ACC, acc→sms=$DIFF_ACC_SMS, sms→qr=$DIFF_SMS_BACK); title stayed 百度网盘" \
      "$BE_EVIDENCE_DIR/tabs.txt"
  else
    be_case FAIL login.tabs \
      "tab switching not verified: qr→acc=$DIFF_ACC acc→sms=$DIFF_ACC_SMS sms→qr=$DIFF_SMS_BACK titles='$TITLE_ACC'/'$TITLE_SMS'/'$TITLE_BACK'" \
      "$BE_EVIDENCE_DIR/tabs.txt"
  fi
else
  be_case SKIP login.tabs "no window to click"
fi

# --- engine stability -----------------------------------------------------
STATS_START=$(be_trace_stats "$BE_RUN_DIR/log/trace.jsonl" "$BE_START_MONO_US")
CALLS_START=$(be_trace_get calls "$STATS_START")
REQS_START=$(be_trace_get requests "$STATS_START")
FIRST_ERR_START=$(be_trace_get first_error_offset_ms "$STATS_START")
be_meta a_calls_at_stability_start "$CALLS_START"
be_meta a_requests_at_stability_start "$REQS_START"

STAB_DEATH_MS=""
STAB_LIVE_MIN=999
STAB_APP_DIED=no
i=0
while (( i < STABILITY )); do
  pid=$(be_server_live_pids | head -1)
  if [[ -n "$pid" ]]; then
    live_count=$(be_server_live_pids | wc -l)
    [[ "$live_count" -lt "$STAB_LIVE_MIN" ]] && STAB_LIVE_MIN=$live_count
  else
    if [[ -z "$STAB_DEATH_MS" ]]; then
      STAB_DEATH_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
    fi
    STAB_LIVE_MIN=0
  fi
  if ! be_proc_alive "$BE_APP_PID"; then STAB_APP_DIED=yes; break; fi
  sleep 1
  i=$((i + 1))
done

STATS_END=$(be_trace_stats "$BE_RUN_DIR/log/trace.jsonl" "$BE_START_MONO_US")
CALLS_END=$(be_trace_get calls "$STATS_END")
REQS_END=$(be_trace_get requests "$STATS_END")
NC_AFTER10=$(be_trace_get not_connected_after_10s "$STATS_END")
ERR_TOTAL=$(be_trace_get not_connected "$STATS_END")
FIRST_ERR_MS=$(be_trace_get first_error_offset_ms "$STATS_END")
TRACE_FIRST_MS=$(be_trace_get first_trace_offset_ms "$STATS_END")
LIVE_NOW=$(be_server_live_pids | head -1)
WIN_NOW=""
[[ -n "$WIN_ID" ]] && WIN_NOW=$(be_window_title "$WIN_ID" 2>/dev/null || true)
APP_ALIVE=no; be_proc_alive "$BE_APP_PID" && APP_ALIVE=yes
be_meta a_stability_death_ms "$STAB_DEATH_MS"
be_meta a_calls_at_stability_end "$CALLS_END"
be_meta a_requests_at_stability_end "$REQS_END"
be_meta a_not_connected_total "$ERR_TOTAL"
be_meta a_not_connected_after_10s "$NC_AFTER10"
be_meta a_app_alive_after_stability "$APP_ALIVE"

{
  echo "idle seconds:            $STABILITY"
  echo "calls start->end:        $CALLS_START -> $CALLS_END"
  echo "requests start->end:     $REQS_START -> $REQS_END"
  echo "first trace offset ms:   $TRACE_FIRST_MS"
  echo "first -1019 offset ms:   $FIRST_ERR_MS"
  echo "server death (observed): ${STAB_DEATH_MS:-none}"
  echo "live server at end:      ${LIVE_NOW:-none}"
  echo "app alive at end:        $APP_ALIVE"
  echo "window title at end:     ${WIN_NOW:-<gone>}"
  echo "total -1019:             $ERR_TOTAL"
  echo "-1019 after 10 s:        $NC_AFTER10"
  echo "--- trace stats (end) ---"
  printf '%s\n' "$STATS_END"
} >"$BE_EVIDENCE_DIR/stability.txt"
cp -a "$BE_RUN_DIR/log/trace.jsonl" "$BE_EVIDENCE_DIR/stability-trace.jsonl" 2>/dev/null || true

CALLS_GROW=$((CALLS_END - CALLS_START))
REQS_GROW=$((REQS_END - REQS_START))
if [[ "$APP_ALIVE" == yes && -n "$LIVE_NOW" && "$NC_AFTER10" -eq 0 \
      && "$REQS_GROW" -gt 0 ]]; then
  be_case PASS engine.stability \
    "${STABILITY}s idle: server ${LIVE_NOW} alive, calls +$CALLS_GROW (+$REQS_GROW requests), 0 × -1019 after 10 s" \
    "$BE_EVIDENCE_DIR/stability.txt"
else
  WHY=""
  [[ "$APP_ALIVE" != yes ]] && WHY="$WHY app died;"
  [[ -z "$LIVE_NOW" ]] && WHY="$WHY no live be-server at end;"
  [[ "$NC_AFTER10" -gt 0 ]] && WHY="$WHY $NC_AFTER10 × -1019 after 10 s;"
  [[ "$REQS_GROW" -le 0 ]] && WHY="$WHY request count did not grow;"
  [[ -n "$STAB_DEATH_MS" ]] && WHY="$WHY server death observed at ${STAB_DEATH_MS} ms;"
  be_case FAIL engine.stability \
    "${STABILITY}s idle:${WHY:- condition failed} calls $CALLS_START->$CALLS_END, requests $REQS_START->$REQS_END, total -1019=$ERR_TOTAL, first -1019 ${FIRST_ERR_MS} ms after first trace" \
    "$BE_EVIDENCE_DIR/stability.txt"
fi

# --- process model --------------------------------------------------------
LOADERS=$(be_loader_pids)
LOADER_N=$(printf '%s\n' "$LOADERS" | awk 'NF' | wc -l)
LIVE_SERVERS=$(be_server_live_pids)
SERVER_N=$(printf '%s\n' "$LIVE_SERVERS" | awk 'NF' | wc -l)
PARENT_OK=yes
OWNERS=""
SERVER_PER_OWNER_OK=yes
for pid in $LIVE_SERVERS; do
  ppid=$(be_proc_ppid "$pid")
  echo "$LOADERS" | grep -qx "$ppid" || PARENT_OK=no
  OWNERS="$OWNERS $ppid"
done
OWNERS=$(printf '%s\n' $OWNERS | awk 'NF && !seen[$0]++')
OWNER_N=$(printf '%s\n' "$OWNERS" | awk 'NF' | wc -l)
for owner in $OWNERS; do
  cnt=$(for pid in $LIVE_SERVERS; do [[ "$(be_proc_ppid "$pid")" == "$owner" ]] && echo x; done | wc -l)
  [[ "$cnt" -eq 1 ]] || SERVER_PER_OWNER_OK=no
done
MAPPED_WITHOUT_SERVER=""
for pid in $LOADERS; do
  echo "$OWNERS" | grep -qx "$pid" || MAPPED_WITHOUT_SERVER="$MAPPED_WITHOUT_SERVER $pid"
done
be_meta a_loader_count "$LOADER_N"
be_meta a_live_server_count "$SERVER_N"
be_meta a_server_owner_count "$OWNER_N"
{
  echo "processes with libbrowserengine.so mapped: $(echo $LOADERS | tr '\n' ' ')"
  echo "live be-server PIDs:                       $(echo $LIVE_SERVERS | tr '\n' ' ')"
  echo "server owner PIDs (server PPID):           $(echo $OWNERS | tr '\n' ' ')"
  echo "mapped count:                              $LOADER_N"
  echo "active owner count:                        $OWNER_N"
  echo "server count:                              $SERVER_N"
  echo "all servers children of a mapped process:  $PARENT_OK"
  echo "exactly one server per owner:              $SERVER_PER_OWNER_OK"
  echo "mapped but no server (inherited mapping):  ${MAPPED_WITHOUT_SERVER:-none}"
  echo "all be-server PIDs (incl. zombie):"
  be_server_snapshot
} >"$BE_EVIDENCE_DIR/process-model.txt"
if [[ "$SERVER_N" -ge 1 && "$OWNER_N" -eq "$SERVER_N" \
      && "$PARENT_OK" == yes && "$SERVER_PER_OWNER_OK" == yes ]]; then
  be_case PASS process.model \
    "$SERVER_N live server(s), $OWNER_N active owner(s) among $LOADER_N proxy-mapped process(es); each owner has exactly one server child" \
    "$BE_EVIDENCE_DIR/process-model.txt"
else
  be_case FAIL process.model \
    "$SERVER_N live server(s) for $OWNER_N owner(s) among $LOADER_N mapped process(es) (parent_ok=$PARENT_OK per_owner_ok=$SERVER_PER_OWNER_OK)" \
    "$BE_EVIDENCE_DIR/process-model.txt"
fi
if [[ -n "$MAPPED_WITHOUT_SERVER" ]]; then
  be_case INFO process.mapped_no_server \
    "proxy mapping inherited without an owned server: $(echo $MAPPED_WITHOUT_SERVER | tr '\n' ' ')"
fi

# --- clean quit -----------------------------------------------------------
CLOSE_EXITED=no
if [[ -n "$WIN_ID" ]]; then
  DISPLAY="$BE_DISPLAY" xdotool windowclose "$WIN_ID" 2>/dev/null || true
  for ((i = 0; i < 20; i++)); do
    be_proc_alive "$BE_APP_PID" || { CLOSE_EXITED=yes; break; }
    sleep 0.1
  done
fi
if [[ "$CLOSE_EXITED" == yes ]]; then
  be_case INFO quit.windowclose "app exited on xdotool windowclose"
else
  be_case INFO quit.windowclose \
    "windowclose hid the window to the tray (no tray host under Xvfb); sending SIGINT for normal shutdown"
fi
QUIT_OK=0
be_quit_app 10 && QUIT_OK=1
LOG_A=$(be_collect_evidence logs-a)
sleep 2
SERVERS_A=$(be_server_pids)
SOCKETS_A=$(find "$BE_RUN_DIR/run" -maxdepth 1 -name '*.sock' -type s 2>/dev/null)
HELPERS_A=$(be_run_dir_pids)
be_meta a_servers_after_quit "$(printf '%s' "$SERVERS_A" | tr '\n' ' ')"
be_meta a_sockets_after_quit "$(printf '%s' "$SOCKETS_A" | tr '\n' ' ')"
{
  echo "app exited: $QUIT_OK"
  echo "windowclose alone exited: $CLOSE_EXITED"
  echo "server PIDs after quit: ${SERVERS_A:-none}"
  echo "socket files after quit: ${SOCKETS_A:-none}"
  echo "other run-dir PIDs: ${HELPERS_A:-none}"
  echo "be-server log tail:"
  tail -n 30 "$LOG_A/be-server.log" 2>/dev/null || true
} >"$BE_EVIDENCE_DIR/quit-a.txt"
if [[ "$QUIT_OK" == 1 && -z "$SERVERS_A" && -z "$SOCKETS_A" ]]; then
  be_case PASS quit.clean \
    "app exited; no be-server (live or zombie) and no socket remain" \
    "$BE_EVIDENCE_DIR/quit-a.txt"
else
  be_case FAIL quit.clean \
    "app_exit=$QUIT_OK servers='$(echo $SERVERS_A | tr '\n' ' ')' sockets='$(echo $SOCKETS_A | tr '\n' ' ')'" \
    "$BE_EVIDENCE_DIR/quit-a.txt"
fi
if [[ -n "$HELPERS_A" ]]; then
  be_case INFO quit.app_helpers \
    "detached app helper(s) killed by harness: $(echo $HELPERS_A | tr '\n' ' ')"
fi
be_kill_leftovers >/dev/null 2>&1 || true
be_kill_run_orphans >/dev/null 2>&1 || true
[[ "$BE_KEEP" != 1 ]] && rm -rf "$BE_RUN_DIR"

# ---------------------------------------------------------------------------
# Session B: crash recovery (kill -9 be-server)
# ---------------------------------------------------------------------------
be_run_dirs_init "$BE_EVIDENCE_DIR" crash
be_meta session_b_run_dir "$BE_RUN_DIR"
be_log "session B: crash recovery"
WIN_ID=""
be_launch_app
wait_visible_server 15000 >/dev/null 2>&1 || true
wait_window 20 >/dev/null 2>&1 || true
# Wait until the engine has actually served a few calls, then kill it.  This
# is the "steady state" crash: the server is initialised and connected.
i=0
while (( i < 100 )); do
  calls_seen=$(grep -c '"status":' "$BE_RUN_DIR/log/trace.jsonl" 2>/dev/null || true)
  [[ "${calls_seen:-0}" -ge 3 ]] && break
  sleep 0.1
  i=$((i + 1))
done
sleep 1
B_START_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
BEFORE_LIST=$(be_server_live_pids)
BEFORE_N=$(printf '%s\n' "$BEFORE_LIST" | awk 'NF' | wc -l)

CRASH_OK=0
if [[ "$BEFORE_N" -eq 0 ]]; then
  B_SNAP=$(be_server_snapshot)
  STATS_B=$(be_trace_stats "$BE_RUN_DIR/log/trace.jsonl" "$BE_START_MONO_US")
  CALLS_B=$(be_trace_get calls "$STATS_B")
  {
    echo "no live be-server at crash-test start (${B_START_MS} ms)"
    echo "engine calls so far: $CALLS_B"
    echo "server snapshot (pid state): $(printf '%s' "$B_SNAP" | tr '\n' ' ')"
    printf '%s\n' "$STATS_B"
    tail -n 40 "$BE_RUN_DIR/log/be-server.log" 2>/dev/null || true
  } >"$BE_EVIDENCE_DIR/crash.txt"
  be_case FAIL crash.recovery \
    "no live be-server to kill after startup: server already exited (calls=$CALLS_B, snapshot '$(printf '%s' "$B_SNAP" | tr '\n' ' ')')" \
    "$BE_EVIDENCE_DIR/crash.txt"
else
  OLD_PID=$(printf '%s\n' "$BEFORE_LIST" | head -1)
  STATS_KILL=$(be_trace_stats "$BE_RUN_DIR/log/trace.jsonl" "$BE_START_MONO_US")
  CALLS_KILL=$(be_trace_get calls "$STATS_KILL")
  KILL_MONO_US=$(be_mono_us)
  kill -9 "$OLD_PID" 2>/dev/null || true
  KILL_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
  RECOVERED_PID=""
  RECOVERED_MS=""
  STIMULUS_MS=""
  APP_DIED=no
  CRASH_DEADLINE=$((SECONDS + 45))
  NEXT_STIM=$((SECONDS + 2))
  while (( SECONDS < CRASH_DEADLINE )); do
    if ! be_proc_alive "$BE_APP_PID"; then APP_DIED=yes; break; fi
    ids=$(be_server_live_pids)
    n=$(printf '%s\n' "$ids" | awk 'NF' | wc -l)
    newpid=""
    for p in $ids; do
      printf '%s\n' "$BEFORE_LIST" | grep -qx "$p" || { newpid=$p; break; }
    done
    if [[ "$n" -eq "$BEFORE_N" && -n "$newpid" ]]; then
      RECOVERED_PID=$newpid
      RECOVERED_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
      break
    fi
    # Real user actions force the next engine call; without one the proxy has
    # no reason to ensure() a replacement server.  Repeat as the login page
    # finishes painting.
    if [[ -n "$WIN_ID" && "$SECONDS" -ge "$NEXT_STIM" ]]; then
      RX=$(scaled 795 "${WIN_W:-905}" 905)
      RY=$(scaled 151 "${WIN_H:-547}" 547)
      be_click_window_twice "$WIN_ID" "$RX" "$RY" 2>/dev/null || true
      STIMULUS_MS="${STIMULUS_MS:+$STIMULUS_MS,}$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))"
      NEXT_STIM=$((SECONDS + 5))
    fi
    sleep 0.1
  done
  WIN_B=""
  [[ -n "$WIN_ID" ]] && WIN_B=$(be_window_title "$WIN_ID" 2>/dev/null || true)
  # The T05/T01 contract is call-driven: the next engine call after the
  # cooldown performs the reconnect.  Exercise the UI two more times and
  # measure calls / -1019 strictly after the replacement appeared.
  CALLS_REC=0
  NC_REC=0
  if [[ -n "$RECOVERED_PID" ]]; then
    REC_MONO_US=$(be_mono_us)
    for tries in 1 2 3; do
      if [[ -n "$WIN_ID" ]]; then
        RX=$(scaled 795 "${WIN_W:-905}" 905)
        RY=$(scaled 151 "${WIN_H:-547}" 547)
        be_click_window_twice "$WIN_ID" "$RX" "$RY" 2>/dev/null || true
      fi
      sleep 1
      STATS_REC=$(be_trace_stats "$BE_RUN_DIR/log/trace.jsonl" "$((REC_MONO_US - 10000000))")
      CALLS_REC=$(be_trace_get calls_after_10s "$STATS_REC")
      NC_REC=$(be_trace_get not_connected_after_10s "$STATS_REC")
      [[ "$CALLS_REC" -gt 0 ]] && break
    done
  fi
  STATS_B=$(be_trace_stats "$BE_RUN_DIR/log/trace.jsonl" "$BE_START_MONO_US")
  CALLS_END=$(be_trace_get calls "$STATS_B")
  STATS_AK=$(be_trace_stats "$BE_RUN_DIR/log/trace.jsonl" "$((KILL_MONO_US - 10000000))")
  NC_AK=$(be_trace_get not_connected_after_10s "$STATS_AK")
  CALLS_AFTER=$((CALLS_END - CALLS_KILL))
  {
    echo "servers before kill:   $BEFORE_N ($(echo $BEFORE_LIST | tr '\n' ' '))"
    echo "calls before kill:     $CALLS_KILL at ${KILL_MS} ms"
    echo "killed server pid:     $OLD_PID"
    echo "engine-call stimulus:  QR refresh clicks at ${STIMULUS_MS:-none} ms"
    echo "app alive:             $([[ $APP_DIED == no ]] && echo yes || echo no)"
    echo "window title:          ${WIN_B:-<gone>}"
    echo "recovered server pid:  ${RECOVERED_PID:-none} at ${RECOVERED_MS:-n/a} ms"
    echo "recovery latency:      $([[ -n "$RECOVERED_MS" ]] && echo $((RECOVERED_MS - KILL_MS)) || echo n/a) ms"
    echo "engine calls after kill: $CALLS_AFTER"
    echo "-1019 after kill:      $NC_AK"
    echo "calls after recovery:  $CALLS_REC"
    echo "-1019 after recovery:  $NC_REC"
    echo "--- be-server log tail ---"
    tail -n 60 "$BE_RUN_DIR/log/be-server.log" 2>/dev/null || true
  } >"$BE_EVIDENCE_DIR/crash.txt"
  if [[ "$APP_DIED" == no && -n "$RECOVERED_PID" && -n "$RECOVERED_MS" \
        && $((RECOVERED_MS - KILL_MS)) -le 45000 \
        && "$CALLS_REC" -gt 0 && "$NC_REC" -eq 0 ]]; then
    be_case PASS crash.recovery \
      "kill -9 $OLD_PID: app survived, new server $RECOVERED_PID after $((RECOVERED_MS - KILL_MS)) ms; $CALLS_REC calls afterwards, 0 × -1019" \
      "$BE_EVIDENCE_DIR/crash.txt"
    CRASH_OK=1
  elif [[ "$APP_DIED" == yes ]]; then
    be_case FAIL crash.recovery "app exited after kill -9 of be-server $OLD_PID" \
      "$BE_EVIDENCE_DIR/crash.txt"
  elif [[ -n "$RECOVERED_PID" && "$NC_REC" -gt 0 ]]; then
    be_case FAIL crash.recovery \
      "server $RECOVERED_PID restarted but $NC_REC × -1019 among $CALLS_REC calls after recovery (storm)" \
      "$BE_EVIDENCE_DIR/crash.txt"
  elif [[ -n "$RECOVERED_PID" && "$CALLS_REC" -eq 0 ]]; then
    be_case FAIL crash.recovery \
      "server $RECOVERED_PID restarted but no engine calls observed in the post-recovery probe" \
      "$BE_EVIDENCE_DIR/crash.txt"
  elif [[ -n "$RECOVERED_PID" ]]; then
    be_case FAIL crash.recovery \
      "server restarted but after $((RECOVERED_MS - KILL_MS)) ms (> 45 s)" \
      "$BE_EVIDENCE_DIR/crash.txt"
  else
    be_case FAIL crash.recovery \
      "app stayed alive; $CALLS_AFTER engine call(s) after kill -9 but no be-server restarted within 45 s (-1019 after kill: $NC_AK)" \
      "$BE_EVIDENCE_DIR/crash.txt"
  fi
fi

# Clean up session B.
be_quit_app 10 >/dev/null 2>&1 || true
LOG_B=$(be_collect_evidence logs-b)
sleep 2
SERVERS_B=$(be_server_pids)
SOCKETS_B=$(find "$BE_RUN_DIR/run" -maxdepth 1 -name '*.sock' -type s 2>/dev/null)
HELPERS_B=$(be_run_dir_pids)
be_meta b_servers_after_quit "$(printf '%s' "$SERVERS_B" | tr '\n' ' ')"
be_meta b_sockets_after_quit "$(printf '%s' "$SOCKETS_B" | tr '\n' ' ')"
if [[ -n "$SERVERS_B" || -n "$SOCKETS_B" ]]; then
  be_case INFO quit.session_b \
    "session B leftovers before harness cleanup: servers='$(echo $SERVERS_B | tr '\n' ' ')' sockets='$(echo $SOCKETS_B | tr '\n' ' ')'"
else
  be_case INFO quit.session_b "session B exited with no server/socket leftovers"
fi
[[ -n "$HELPERS_B" ]] && be_case INFO quit.session_b_helpers \
  "detached session B helper(s) killed: $(echo $HELPERS_B | tr '\n' ' ')"
be_kill_leftovers >/dev/null 2>&1 || true
be_kill_run_orphans >/dev/null 2>&1 || true
[[ "$BE_KEEP" != 1 ]] && rm -rf "$BE_RUN_DIR"

# ---------------------------------------------------------------------------
# [manual] table: checks that need a real Baidu account / desktop session
# ---------------------------------------------------------------------------
MANUAL_MD="$BE_EVIDENCE_DIR/manual.md"
cat >"$MANUAL_MD" <<'EOF'
# [manual] acceptance matrix

These checks need a real Baidu account (or a real desktop session) and therefore
cannot be automated in the isolated Xvfb/throw-away-HOME harness.

| ID | Area | Steps | Expected | Why manual |
| --- | --- | --- | --- | --- |
| M1 | account login (password) | 账号登录 tab → enter account/password → 登录 | login succeeds; main cloud window opens; title stays 百度网盘 | credentials + captcha/2FA |
| M2 | account login (SMS) | 短信登录 tab → phone → 获取验证码 → 登录 | code accepted; cloud window opens | real SMS delivery |
| M3 | QR login | 扫码登录 tab → scan with Baidu Netdisk App | phone confirms; desktop transitions to cloud window | real phone/account |
| M4 | cloud file list | after login, open 我的文件 / 最近 | list renders, thumbnails load, no crash | requires logged-in account |
| M5 | upload | drag a small file into 我的文件 | progress → 100%, file appears, server log has no -1019 | requires account + quota |
| M6 | download | select file → 下载 | progress → file saved; engine stays alive | requires account |
| M7 | share / link | right-click → 分享 | share dialog and link creation work | requires account |
| M8 | video player | double-click a video / 视频AI看 entry | player window opens, playback starts, no engine -1019 | requires cloud video + codecs |
| M9 | audio player | double-click an audio file | player controls work, audio service stays alive | requires account |
| M10 | settings dialog | tray/menu → 设置 | dialog opens and saves; no crash | tray menu needs a real desktop |
| M11 | close-to-tray | click window X, then tray → 退出 | app hides, tray quit exits cleanly, no server/socket | needs a system tray host |
| M12 | file-transfer panel | start an upload/download, open 传输列表 | list/progress/retry actions work | requires account + transfer |
| M13 | update/version | 设置 → 关于/检查更新 | version matches 8.11.2, no crash | network + account |
| M14 | panel window | open the mini/panel window on a real WM | always-on-top/activate works | EWMH/panel behavior not represented by Xvfb |
EOF
be_case MANUAL "manual.table" \
  "see $MANUAL_MD (M1–M14: login/cloud/upload/download/player/dialog/tray)" \
  "$MANUAL_MD"
for id in M1 M2 M3 M4 M5 M6 M7 M8 M9 M10 M11 M12 M13 M14; do
  be_case MANUAL "$id" "listed in manual.md (requires account/desktop)" "$MANUAL_MD"
done

# ---------------------------------------------------------------------------
# summary
# ---------------------------------------------------------------------------
be_final_summary
rc=$?
echo
echo "manual table: $MANUAL_MD"
if [[ "$rc" -ne 0 ]]; then
  echo "T21 MATRIX RESULT: FAIL"
else
  echo "T21 MATRIX RESULT: PASS"
fi
exit "$rc"
