#!/usr/bin/env bash
#
# T20 — native-Electron integration smoke test.
#
# Assembles (or reuses) a stage containing the loong64 Electron runtime and the
# loong64 RPC proxy, launches it on Xvfb with a throw-away HOME/XDG tree, waits
# for the 百度网盘 login window, then asserts the process model and collects
# evidence:
#
#   * the main process is LoongArch, with no x86 main process;
#   * be-server is an x86_64 dynamically linked executable;
#   * be-server is still alive at the end (this is the current failing class:
#     the closed library calls exit(0) ~3-5 s after startup);
#   * the window exists, its title is 百度网盘, and a screenshot was captured;
#   * trace JSONL contains real requests;
#   * window close + normal app quit leaves no be-server and no socket.
#
# Usage:
#   ./tests/integration/run_native.sh                 # --smoke, default stage
#   ./tests/integration/run_native.sh --stage build/T20/stage
#   ./tests/integration/run_native.sh --stage DIR --keep --settle 20
#
# Call it under the shared GUI lock (the script also detects an external lock):
#   flock /tmp/opencode/be-gui.lock tests/integration/run_native.sh
#
# Exit codes: 0 all assertions pass; 1 at least one FAIL; 2 setup error.
#
set -uo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
# shellcheck source=lib_native.sh
. "$HERE/lib_native.sh"

BE_TAG=T20
MODE=smoke
STAGE_ARG=""
REBUILD_STAGE=0
SETTLE=$BE_STAGE_SETTLE
RESULTS_ROOT=""

usage() {
  cat <<'EOF'
usage: run_native.sh [--smoke] [--stage DIR] [--keep] [--settle SECONDS]
                     [--rebuild-stage] [--build DIR] [--results DIR]

  --smoke          run the launch/assert/screenshot smoke test (default)
  --stage DIR      stage root to assemble or reuse (default build/<task>/stage)
  --keep           keep the isolated HOME/XDG/log tree as evidence
  --settle N       wait N seconds after the window before the final snapshot
                   (default 10; catches the early be-server exit)
  --rebuild-stage  ignore a valid stage marker and reassemble
  --build DIR      bridge build directory (default build/<task>)
  --results DIR    evidence root (default build/<task>/integration)

Environment overrides: BE_TASK, BE_BUILD, BE_ELECTRON_DIR, BE_APP_SRC,
BE_ASAR_RESOURCES, DISPLAY, BE_WINDOW_TIMEOUT.
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --smoke) MODE=smoke; shift ;;
    --stage) STAGE_ARG=${2:?--stage needs DIR}; shift 2 ;;
    --keep) BE_KEEP=1; shift ;;
    --settle) SETTLE=${2:?--settle needs seconds}; shift 2 ;;
    --rebuild-stage) REBUILD_STAGE=1; shift ;;
    --build) BE_BUILD=${2:?--build needs DIR}; shift 2 ;;
    --results) RESULTS_ROOT=${2:?--results needs DIR}; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) be_die "unknown argument: $1 (see --help)" ;;
  esac
done

[[ "$SETTLE" =~ ^[0-9]+$ ]] || be_die "--settle must be an integer"
BE_KEEP=${BE_KEEP:-0}

be_require_cmds python3 flock xdpyinfo xwininfo xdotool pgrep readelf sha256sum
be_have "$BE_SCREENSHOT_CMD" || be_die "screenshot tool missing: $BE_SCREENSHOT_CMD"
be_have compare || be_die "ImageMagick 'compare' missing"
be_require_inputs
be_check_display

STAGE_ROOT=${STAGE_ARG:-$BE_BUILD/stage}
be_assemble_stage "$STAGE_ROOT" "$([[ $REBUILD_STAGE == 1 ]] && echo 0 || echo 1)"
be_meta mode "$MODE"
be_meta task "$BE_TASK"
be_meta settle_s "$SETTLE"
be_meta build "$BE_BUILD"
be_meta stage "$BE_STAGE"

if [[ -z "$RESULTS_ROOT" ]]; then
  RESULTS_ROOT="$BE_RPC_ROOT/build/$BE_TASK/integration"
fi
be_results_init "$RESULTS_ROOT" run
be_install_traps
be_acquire_gui_lock
be_run_dirs_init "$BE_EVIDENCE_DIR" run
be_meta evidence "$BE_EVIDENCE_DIR"

be_log "launching $BE_APP/baidunetdisk"
be_launch_app

# ---------------------------------------------------------------------------
# wait for be-server (if it appears) and the login window
# ---------------------------------------------------------------------------
SERVER_FIRST_PID=""
SERVER_FIRST_SEEN_MS=""
SERVER_DEATH_MS=""
i=0
while (( i < 100 )); do
  pid=$(be_server_live_pids | head -1)
  if [[ -n "$pid" ]]; then
    SERVER_FIRST_PID=$pid
    SERVER_FIRST_SEEN_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
    break
  fi
  sleep 0.1
  i=$((i + 1))
done
be_meta server_first_pid "$SERVER_FIRST_PID"
be_meta server_first_seen_ms "$SERVER_FIRST_SEEN_MS"

WIN_ID=""
if WIN_ID=$(be_find_main_window "$BE_WINDOW_TIMEOUT"); then
  WIN_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
  be_meta window_id "$WIN_ID"
  be_meta window_startup_ms "$WIN_MS"
  be_case PASS startup.window \
    "login window appeared after ${WIN_MS} ms (id=$WIN_ID)" \
    "$BE_EVIDENCE_DIR/window.txt"
  be_windows_list >"$BE_EVIDENCE_DIR/window.txt" 2>&1
else
  WIN_MS=-1
  be_case FAIL startup.window \
    "百度网盘 window did not appear within ${BE_WINDOW_TIMEOUT}s" \
    "$BE_EVIDENCE_DIR/window.txt"
  be_windows_list >"$BE_EVIDENCE_DIR/window.txt" 2>&1
fi

# ---------------------------------------------------------------------------
# settle: watch be-server.  The known bug kills it a few seconds after the
# first engine calls, so a snapshot immediately after the window would lie.
# ---------------------------------------------------------------------------
loops=$((SETTLE * 5))
for ((i = 0; i < loops; i++)); do
  live=$(be_server_live_pids | head -1)
  if [[ -z "$SERVER_FIRST_PID" && -n "$live" ]]; then
    SERVER_FIRST_PID=$live
    SERVER_FIRST_SEEN_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
  fi
  if [[ -n "$SERVER_FIRST_PID" && -z "$SERVER_DEATH_MS" && -z "$live" ]]; then
    SERVER_DEATH_MS=$(( ($(be_mono_us) - BE_START_MONO_US) / 1000 ))
  fi
  sleep 0.2
done
be_meta server_first_pid "$SERVER_FIRST_PID"
be_meta server_first_seen_ms "$SERVER_FIRST_SEEN_MS"
be_meta server_death_ms "$SERVER_DEATH_MS"
be_meta server_snapshot "$(be_server_snapshot | tr '\n' ';')"

# ---------------------------------------------------------------------------
# evidence snapshot
# ---------------------------------------------------------------------------
APP_ALIVE=no
be_proc_alive "$BE_APP_PID" && APP_ALIVE=yes
be_meta app_alive_at_snapshot "$APP_ALIVE"
be_meta app_pid "$BE_APP_PID"
be_meta app_exe "$(be_proc_exe "$BE_APP_PID")"

MAIN_MACHINE=$(be_elf_machine "$(be_proc_exe "$BE_APP_PID")" 2>/dev/null)
be_meta main_machine "$MAIN_MACHINE"
if [[ "$MAIN_MACHINE" == *LoongArch* ]]; then
  be_case PASS process.main_arch "main process is LoongArch ($MAIN_MACHINE)" \
    "$BE_EVIDENCE_DIR/process.txt"
else
  be_case FAIL process.main_arch "main process machine is '$MAIN_MACHINE', expected LoongArch" \
    "$BE_EVIDENCE_DIR/process.txt"
fi

# No process running the staged Electron binary may be x86_64.  (be-server and
# netdisk_service are intentionally x86_64 and are not the Electron "main".)
X86_MAINS=()
{
  printf '%s\n' "$BE_APP_PID"
  be_pid_descendants "$BE_APP_PID"
} | while read -r p; do
  [[ -n "$p" ]] || continue
  exe=$(be_proc_exe "$p")
  [[ -n "$exe" ]] || continue
  base=$(basename "$exe")
  [[ "$base" == baidunetdisk ]] || continue
  m=$(be_elf_machine "$exe")
  printf '%s %s %s\n' "$p" "$m" "$exe"
done >"$BE_EVIDENCE_DIR/process.txt"
PROC_LINES=$(awk 'NF' "$BE_EVIDENCE_DIR/process.txt" | wc -l)
X86_MAINS=$(grep -c 'X86-64' "$BE_EVIDENCE_DIR/process.txt" 2>/dev/null || true)
X86_MAINS=${X86_MAINS:-0}
be_meta x86_main_count "$X86_MAINS"
if [[ "$PROC_LINES" -eq 0 ]]; then
  be_case FAIL process.no_x86_main \
    "no staged Electron process found (app exited?)" \
    "$BE_EVIDENCE_DIR/process.txt"
elif [[ "$X86_MAINS" == 0 ]]; then
  be_case PASS process.no_x86_main \
    "all $PROC_LINES staged Electron process(es) are non-x86 (no x86 main)" \
    "$BE_EVIDENCE_DIR/process.txt"
else
  be_case FAIL process.no_x86_main \
    "$X86_MAINS of $PROC_LINES staged Electron process(es) are x86_64" \
    "$BE_EVIDENCE_DIR/process.txt"
fi

# be-server ELF properties are checked on the staged file: a zombie has no
# /proc/pid/exe, but the on-disk artefact is the thing that was executed.
SERVER_MACHINE=$(be_elf_machine "$BE_APP/be-server")
SERVER_FILE=$(LC_ALL=C file -b "$BE_APP/be-server")
be_meta server_file "$SERVER_FILE"
be_meta server_machine "$SERVER_MACHINE"
if [[ "$SERVER_MACHINE" == *X86-64* ]] && be_elf_is_dynamic_exe "$BE_APP/be-server"; then
  be_case PASS process.server_elf \
    "be-server is x86_64 and dynamically linked (INTERP + NEEDED)" \
    "$BE_EVIDENCE_DIR/server-elf.txt"
else
  be_case FAIL process.server_elf \
    "be-server is not a dynamically linked x86_64 executable ($SERVER_MACHINE)" \
    "$BE_EVIDENCE_DIR/server-elf.txt"
fi
{
  echo "file: $SERVER_FILE"
  echo "machine: $SERVER_MACHINE"
  readelf -l "$BE_APP/be-server" 2>&1 | sed -n '1,40p'
  readelf -d "$BE_APP/be-server" 2>&1 | sed -n '1,40p'
} >"$BE_EVIDENCE_DIR/server-elf.txt"

LIVE_SERVERS=$(be_server_live_pids)
LIVE_COUNT=$(printf '%s\n' "$LIVE_SERVERS" | awk 'NF' | wc -l)
SNAP=$(be_server_snapshot)
be_meta live_server_count "$LIVE_COUNT"
be_meta server_snapshot "$(printf '%s' "$SNAP" | tr '\n' ';')"
if [[ "$LIVE_COUNT" -ge 1 ]]; then
  be_case PASS process.server_alive \
    "be-server alive at end: pid(s) $(echo $LIVE_SERVERS | tr '\n' ' ') after ${SETTLE}s settle" \
    "$BE_EVIDENCE_DIR/server-snapshot.txt"
else
  reason="be-server is not alive at end"
  [[ -n "$SERVER_DEATH_MS" ]] && reason="$reason (died ~${SERVER_DEATH_MS} ms after launch)"
  [[ -n "$SNAP" ]] && reason="$reason; snapshot: $(printf '%s' "$SNAP" | tr '\n' ' ')"
  be_case FAIL process.server_alive "$reason" \
    "$BE_EVIDENCE_DIR/server-snapshot.txt"
fi
{
  echo "server snapshot (pid state):"
  printf '%s\n' "$SNAP"
  echo "server first pid: ${SERVER_FIRST_PID:-none}"
  echo "server first seen ms: ${SERVER_FIRST_SEEN_MS:-none}"
  echo "server death ms: ${SERVER_DEATH_MS:-none}"
  echo "be-server log tail:"
  tail -n 40 "$BE_RUN_DIR/log/be-server.log" 2>/dev/null || true
} >"$BE_EVIDENCE_DIR/server-snapshot.txt"

# Window title / screenshot.
if [[ -n "$WIN_ID" ]]; then
  TITLE=$(be_window_title "$WIN_ID")
  GEOM=$(be_window_geom "$WIN_ID")
  be_meta window_title "$TITLE"
  be_meta window_geometry "$GEOM"
  if ! be_wait_window_painted "$WIN_ID" "$BE_EVIDENCE_DIR/screenshot.png" 20; then
    be_screenshot "$WIN_ID" "$BE_EVIDENCE_DIR/screenshot.png"
  fi
  be_screenshot root "$BE_EVIDENCE_DIR/root.png" 2>/dev/null || true
  be_windows_list >"$BE_EVIDENCE_DIR/window.txt" 2>&1
  if [[ "$TITLE" == "百度网盘" ]]; then
    be_case PASS window.title "window title is 百度网盘 (${GEOM})" \
      "$BE_EVIDENCE_DIR/screenshot.png"
  else
    be_case FAIL window.title "window title is '$TITLE', expected 百度网盘" \
      "$BE_EVIDENCE_DIR/window.txt"
  fi
else
  be_case FAIL window.title "no main window to title/screenshot" \
    "$BE_EVIDENCE_DIR/window.txt"
fi

# Trace evidence.
TRACE="$BE_RUN_DIR/log/trace.jsonl"
STATS=$(be_trace_stats "$TRACE" "$BE_START_MONO_US")
REQUESTS=$(be_trace_get requests "$STATS")
CALLS=$(be_trace_get calls "$STATS")
NOT_CONNECTED=$(be_trace_get not_connected "$STATS")
FIRST_ERR_MS=$(be_trace_get first_error_offset_ms "$STATS")
be_meta trace_requests "$REQUESTS"
be_meta trace_calls "$CALLS"
be_meta trace_not_connected "$NOT_CONNECTED"
be_meta trace_first_error_offset_ms "$FIRST_ERR_MS"
printf '%s\n' "$STATS" >"$BE_EVIDENCE_DIR/trace-stats.txt"
if [[ "${REQUESTS:-0}" -gt 0 && "${CALLS:-0}" -gt 0 ]]; then
  be_case PASS trace.requests \
    "trace has ${REQUESTS} REQUEST frames and ${CALLS} calls (${NOT_CONNECTED} × -1019, first error ${FIRST_ERR_MS} ms after first trace)" \
    "$BE_EVIDENCE_DIR/trace-stats.txt"
else
  be_case FAIL trace.requests \
    "trace has no requests (requests=${REQUESTS:-0}, calls=${CALLS:-0})" \
    "$BE_EVIDENCE_DIR/trace-stats.txt"
fi

# ---------------------------------------------------------------------------
# clean quit
# ---------------------------------------------------------------------------
CLOSE_EXITED=no
if [[ -n "$WIN_ID" ]]; then
  be_log "closing window $WIN_ID via xdotool windowclose"
  DISPLAY="$BE_DISPLAY" xdotool windowclose "$WIN_ID" 2>/dev/null || true
  for ((i = 0; i < 20; i++)); do
    be_proc_alive "$BE_APP_PID" || { CLOSE_EXITED=yes; break; }
    sleep 0.1
  done
fi
be_meta windowclose_exited "$CLOSE_EXITED"
if [[ "$CLOSE_EXITED" == yes ]]; then
  be_case INFO quit.windowclose "app exited on xdotool windowclose"
else
  be_case INFO quit.windowclose \
    "app stayed alive after windowclose (Baidu Netdisk hides to tray; no tray host under Xvfb). Sending SIGINT for a normal shutdown."
fi

QUIT_OK=0
be_quit_app 10 && QUIT_OK=1
LOG_EV=$(be_collect_evidence)
if [[ "$QUIT_OK" == 1 ]]; then
  be_case PASS quit.app_exit "app process exited" "$LOG_EV/app.stderr"
else
  be_case FAIL quit.app_exit "app process did not exit after SIGINT/TERM/KILL" \
    "$LOG_EV/app.stderr"
fi

# Give Chromium/proxy atexit handlers and zombie reaping a moment.
sleep 2
SERVERS_AFTER=$(be_server_pids)
SOCKETS_AFTER=$(find "$BE_RUN_DIR/run" -maxdepth 1 -name '*.sock' -type s 2>/dev/null)
HELPERS_AFTER=$(be_run_dir_pids)
LOG_EV=$(be_collect_evidence)
be_meta servers_after_quit "$(printf '%s' "$SERVERS_AFTER" | tr '\n' ' ')"
be_meta sockets_after_quit "$(printf '%s' "$SOCKETS_AFTER" | tr '\n' ' ')"
be_meta helpers_after_quit "$(printf '%s' "$HELPERS_AFTER" | tr '\n' ' ')"
{
  echo "servers after quit: ${SERVERS_AFTER:-none}"
  echo "sockets after quit: ${SOCKETS_AFTER:-none}"
  echo "other run-dir processes after quit: ${HELPERS_AFTER:-none}"
  echo "be-server log tail:"
  tail -n 30 "$LOG_EV/be-server.log" 2>/dev/null || true
} >"$BE_EVIDENCE_DIR/quit.txt"
if [[ -n "$HELPERS_AFTER" ]]; then
  be_case INFO quit.app_helpers \
    "detached app helper(s) still alive after quit, killed by harness: $(echo $HELPERS_AFTER | tr '\n' ' ')"
fi
if [[ -z "$SERVERS_AFTER" && -z "$SOCKETS_AFTER" ]]; then
  be_case PASS quit.clean "no be-server process and no socket left after quit" \
    "$BE_EVIDENCE_DIR/quit.txt"
else
  be_case FAIL quit.clean \
    "leftovers: servers='$(echo $SERVERS_AFTER | tr '\n' ' ')' sockets='$(echo $SOCKETS_AFTER | tr '\n' ' ')'" \
    "$BE_EVIDENCE_DIR/quit.txt"
fi

# ---------------------------------------------------------------------------
# teardown + report
# ---------------------------------------------------------------------------
be_kill_leftovers >/dev/null 2>&1 || true
be_kill_run_orphans >/dev/null 2>&1 || true
be_final_summary
rc=$?
if [[ "$rc" -ne 0 ]]; then
  echo
  echo "T20 RESULT: FAIL"
  echo "See $BE_EVIDENCE_DIR/report.json"
else
  echo
  echo "T20 RESULT: PASS"
  echo "See $BE_EVIDENCE_DIR/report.json"
fi
exit "$rc"
