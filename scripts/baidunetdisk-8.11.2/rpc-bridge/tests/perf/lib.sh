#!/usr/bin/env bash
#
# T23 -- shared helpers for the performance harness.
#
# Rules:
#   * only kill PIDs this harness started (trees are walked explicitly);
#   * never write to /opt or the real HOME;
#   * a private Xvfb per measurement (no window manager needed);
#   * serialise GUI work with the same flock file as tests/run_all.sh;
#   * unique temp directories under ${TMPDIR:-/tmp/opencode}.
#
# Source from tests/perf/*.sh:
#   . "$(dirname "$0")/lib.sh"
#
set -euo pipefail
export LC_ALL=C

PERF_LIB_DIR=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
PERF_RB=$(cd "$PERF_LIB_DIR/../.." && pwd)
PERF_ROOT=$PERF_RB

PERF_TMP=${PERF_TMP:-}
PERF_DISPLAY=${PERF_DISPLAY:-}
PERF_XVFB_PID=""
PERF_APP_PID=""
PERF_APP=""
PERF_HOME=""
PERF_KEEP_TMP=${PERF_KEEP_TMP:-0}
PERF_LOCK_HELD=0

PERF_TRACKED_PIDS=()
declare -A PERF_SERVER_SEEN=()

perf_log() { printf '[T23] %s\n' "$*"; }
perf_die() { perf_log "FATAL: $*"; exit 1; }
perf_have() { command -v "$1" >/dev/null 2>&1; }

perf_init() {
  if [[ -z $PERF_TMP ]]; then
    local base=${TMPDIR:-/tmp/opencode}
    mkdir -p "$base"
    PERF_TMP=$(mktemp -d "$base/t23-perf-XXXXXX")
  fi
  mkdir -p "$PERF_TMP"
  trap perf_cleanup EXIT
  trap 'exit 130' INT TERM
}

# ---------------------------------------------------------------------------
# locking
#
# tests/run_all.sh and the documented acceptance command already hold
# /tmp/opencode/be-gui.lock in a parent shell.  That fd is inherited (bash does
# not make `exec 9>` CLOEXEC), so blindly taking the lock again would deadlock.
# Scan /proc/self/fd first and only acquire when the lock is not inherited.
# ---------------------------------------------------------------------------
perf_lock() {
  local lock=${BE_GUI_LOCK:-${TMPDIR:-/tmp/opencode}/be-gui.lock}
  mkdir -p "$(dirname "$lock")"
  local fd target
  for fd in /proc/$$/fd/*; do
    target=$(readlink "$fd" 2>/dev/null || true)
    [[ $target == "$lock" ]] || continue
    PERF_LOCK_HELD=1
    return 0
  done
  if ! perf_have flock; then
    perf_log "WARN: flock not found; relying on the caller for serialisation"
    return 0
  fi
  exec 8>"$lock"
  flock 8
  PERF_LOCK_HELD=1
}

# ---------------------------------------------------------------------------
# private Xvfb
# ---------------------------------------------------------------------------
perf_start_xvfb() {
  if [[ ${PERF_USE_EXISTING_DISPLAY:-0} == 1 ]] && perf_display_available; then
    PERF_DISPLAY=$DISPLAY
    return 0
  fi
  perf_have Xvfb || return 1
  perf_stop_xvfb
  local d pid ok
  for d in 96 95 94 93 92 91 90 89 88; do
    [[ -e /tmp/.X11-unix/X$d || -e /tmp/.X$d-lock ]] && continue
    Xvfb ":$d" -screen 0 1280x1024x24 -extension GLX -nolisten tcp \
      >"$PERF_TMP/xvfb-$d.log" 2>&1 &
    pid=$!
    ok=0
    for _ in $(seq 1 100); do
      if ! kill -0 "$pid" 2>/dev/null; then break; fi
      if [[ -S /tmp/.X11-unix/X$d ]]; then
        if ! perf_have xdpyinfo || xdpyinfo -display ":$d" >/dev/null 2>&1; then
          ok=1
          break
        fi
      fi
      sleep 0.05
    done
    if [[ $ok -eq 1 ]]; then
      PERF_XVFB_PID=$pid
      PERF_DISPLAY=":$d"
      return 0
    fi
    kill "$pid" >/dev/null 2>&1 || true
    wait "$pid" >/dev/null 2>&1 || true
  done
  return 1
}

perf_stop_xvfb() {
  [[ -n ${PERF_XVFB_PID:-} ]] || return 0
  kill "$PERF_XVFB_PID" >/dev/null 2>&1 || true
  wait "$PERF_XVFB_PID" >/dev/null 2>&1 || true
  PERF_XVFB_PID=""
}

perf_display_available() {
  [[ -n ${DISPLAY:-} ]] && perf_have xdpyinfo && xdpyinfo >/dev/null 2>&1
}

perf_new_home() {
  local tag=$1
  PERF_HOME="$PERF_TMP/home-$tag"
  mkdir -p "$PERF_HOME/.config" "$PERF_HOME/.cache" \
           "$PERF_HOME/.local/share" "$PERF_HOME/run"
  chmod 700 "$PERF_HOME/run"
}

# ---------------------------------------------------------------------------
# process helpers
# ---------------------------------------------------------------------------
perf_rss_kb() {
  local pid=$1
  [[ -r /proc/$pid/status ]] || { echo 0; return 0; }
  awk '/^VmRSS:/{print $2; exit}' "/proc/$pid/status" 2>/dev/null || echo 0
}

perf_fd_count() {
  local pid=$1
  [[ -d /proc/$pid/fd ]] || { echo 0; return 0; }
  find "/proc/$pid/fd" -mindepth 1 -maxdepth 1 2>/dev/null | wc -l
}

perf_thread_count() {
  local pid=$1
  [[ -r /proc/$pid/status ]] || { echo 0; return 0; }
  awk '/^Threads:/{print $2; exit}' "/proc/$pid/status" 2>/dev/null || echo 0
}

# Print descendants of pid, parents before children.
perf_descendants() {
  local pid=$1 c
  for c in $(cat "/proc/$pid/task/$pid/children" 2>/dev/null || true); do
    printf '%s\n' "$c"
    perf_descendants "$c"
  done
}

perf_is_our_server() {
  local pid=$1 app=$2 cmd
  [[ -r /proc/$pid/cmdline ]] || return 1
  cmd=$(tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null || true)
  [[ $cmd == *"$app/be-server"* ]]
}

perf_servers() {
  local root=$1 app=$2 p
  for p in $(perf_descendants "$root"); do
    if perf_is_our_server "$p" "$app"; then
      printf '%s\n' "$p"
    fi
  done
}

perf_kill_pid() {
  local pid=$1 i
  [[ -n $pid ]] || return 0
  kill "$pid" >/dev/null 2>&1 || return 0
  for i in $(seq 1 50); do
    kill -0 "$pid" >/dev/null 2>&1 || return 0
    sleep 0.1
  done
  kill -9 "$pid" >/dev/null 2>&1 || true
}

perf_kill_tree() {
  local root=$1 p
  local -a kids=()
  mapfile -t kids < <(perf_descendants "$root")
  for ((p=${#kids[@]}-1; p>=0; p--)); do
    perf_kill_pid "${kids[p]}"
  done
  perf_kill_pid "$root"
}

# ---------------------------------------------------------------------------
# app launch / sampling
# ---------------------------------------------------------------------------
perf_launch_app() {
  local app=$1 log=$2 trace=${3:-}
  local -a envs=(
    "HOME=$PERF_HOME"
    "DISPLAY=$PERF_DISPLAY"
    "XDG_CONFIG_HOME=$PERF_HOME/.config"
    "XDG_CACHE_HOME=$PERF_HOME/.cache"
    "XDG_DATA_HOME=$PERF_HOME/.local/share"
    "XDG_RUNTIME_DIR=$PERF_HOME/run"
    "TMPDIR=$PERF_TMP"
    "BE_APP_DIR=$app"
    "BE_TASK=${BE_TASK:-T23}"
    "BE_DEBUG=0"
  )
  [[ -n $trace ]] && envs+=("BE_TRACE_FILE=$trace")
  # setsid gives the app its own process group, so a quit can signal the whole
  # group without touching any other test's processes.
  if perf_have setsid; then
    env -u BE_TRACE -u BE_TRACE_FILE -u BE_PROXY_SOCK -u BE_SOCKET_DIR \
        -u BE_SERVER_PATH -u BE_LIB_PATH -u BE_X86_LIB_DIR \
        "${envs[@]}" setsid \
        "$app/baidunetdisk" --no-sandbox --disable-gpu --disable-dev-shm-usage \
        >"$log" 2>&1 &
  else
    env -u BE_TRACE -u BE_TRACE_FILE -u BE_PROXY_SOCK -u BE_SOCKET_DIR \
        -u BE_SERVER_PATH -u BE_LIB_PATH -u BE_X86_LIB_DIR \
        "${envs[@]}" \
        "$app/baidunetdisk" --no-sandbox --disable-gpu --disable-dev-shm-usage \
        >"$log" 2>&1 &
  fi
  PERF_APP_PID=$!
  disown "$PERF_APP_PID" 2>/dev/null || true
}

# PIDs whose command line mentions this run's unique temp directory.  This
# catches daemonised helpers (e.g. the x86 netdisk_service, be-server) that
# were reparented before we could walk the tree.  The path is unique per run,
# so this never matches another test's processes.
perf_temp_pids() {
  local pid cmd
  for pid in /proc/[0-9]*; do
    pid=${pid#/proc/}
    [[ $pid == "$$" || $pid == "${PPID:-}" ]] && continue
    [[ -r /proc/$pid/cmdline ]] || continue
    cmd=$(tr '\0' ' ' < "/proc/$pid/cmdline" 2>/dev/null || true)
    [[ $cmd == *"$PERF_TMP"* ]] && printf '%s\n' "$pid"
  done
}

perf_wait_window() {
  local timeout_ms=$1 app_pid=$2
  local deadline=$(( $(date +%s%N) + timeout_ms * 1000000 ))
  local id
  while (( $(date +%s%N) < deadline )); do
    kill -0 "$app_pid" >/dev/null 2>&1 || return 3
    id=$(xwininfo -display "$PERF_DISPLAY" -root -tree 2>/dev/null | awk '
      /baidunetdisk|百度网盘/ {
        for (i = 1; i <= NF; i++) {
          if ($i ~ /^[0-9]+x[0-9]+\+/) {
            split($i, wh, "x"); split(wh[2], hh, "+");
            if (wh[1] + 0 >= 300 && hh[1] + 0 >= 200) { print $1; exit }
          }
        }
      }')
    if [[ -n $id ]]; then
      printf '%s\n' "$id"
      return 0
    fi
    sleep 0.05
  done
  return 1
}

# Sets PERF_MAIN_KB, PERF_SERVER_KB, PERF_SERVER_PIDS.
perf_sample_processes() {
  local app=$1 p
  PERF_MAIN_KB=$(perf_rss_kb "$PERF_APP_PID")
  PERF_SERVER_PIDS=()
  PERF_SERVER_KB=0
  while IFS= read -r p; do
    [[ -n $p ]] || continue
    PERF_SERVER_PIDS+=("$p")
    PERF_SERVER_SEEN[$p]=1
    PERF_SERVER_KB=$((PERF_SERVER_KB + $(perf_rss_kb "$p")))
  done < <(perf_servers "$PERF_APP_PID" "$app")
}

# Graceful quit + wait for the known server PIDs to disappear.  Sets
# PERF_LEFTOVER_SERVERS to the number still alive after the wait (then kills
# them, because they belong to this run).
perf_quit_app() {
  local app=$1 i p alive pgid
  local -a tree=()
  if [[ -n ${PERF_APP_PID:-} ]] && kill -0 "$PERF_APP_PID" 2>/dev/null; then
    mapfile -t tree < <(perf_descendants "$PERF_APP_PID")
    pgid=$(ps -o pgid= -p "$PERF_APP_PID" 2>/dev/null | tr -d ' ' || true)
    if [[ -n $pgid && $pgid == "$PERF_APP_PID" ]]; then
      kill -TERM -- "-$PERF_APP_PID" >/dev/null 2>&1 || true
    fi
  fi
  for p in "${!PERF_SERVER_SEEN[@]}"; do
    tree+=("$p")
  done
  perf_kill_pid "$PERF_APP_PID"
  PERF_APP_PID=""

  for i in $(seq 1 100); do
    alive=0
    for p in "${!PERF_SERVER_SEEN[@]}"; do
      kill -0 "$p" >/dev/null 2>&1 && { alive=1; break; }
    done
    [[ $alive -eq 0 ]] && break
    sleep 0.1
  done

  PERF_LEFTOVER_SERVERS=0
  for p in "${!PERF_SERVER_SEEN[@]}"; do
    if kill -0 "$p" >/dev/null 2>&1; then
      PERF_LEFTOVER_SERVERS=$((PERF_LEFTOVER_SERVERS + 1))
      perf_kill_pid "$p"
    fi
  done
  for p in "${tree[@]:-}"; do
    [[ -n $p ]] || continue
    perf_kill_pid "$p"
  done
  # Reparented daemons (baseline netdisk_service) carry the temp path in argv.
  for p in $(perf_temp_pids); do
    perf_kill_pid "$p"
  done
  PERF_SERVER_SEEN=()
}

perf_cleanup() {
  local p
  if [[ -n ${PERF_APP_PID:-} ]]; then
    perf_kill_tree "$PERF_APP_PID" || true
    PERF_APP_PID=""
  fi
  for p in "${!PERF_SERVER_SEEN[@]}"; do
    perf_kill_pid "$p" || true
  done
  for p in "${PERF_TRACKED_PIDS[@]:-}"; do
    [[ -n $p ]] && perf_kill_pid "$p" || true
  done
  for p in $(perf_temp_pids); do
    perf_kill_pid "$p" || true
  done
  perf_stop_xvfb || true
  if [[ ${PERF_KEEP_TMP:-0} != 1 && -n ${PERF_TMP:-} && -d $PERF_TMP ]]; then
    for _ in 1 2 3 4 5 6 7 8 9 10; do
      rm -rf "$PERF_TMP" 2>/dev/null && break
      sleep 0.2
    done
    rm -rf "$PERF_TMP" 2>/dev/null || true
  fi
}

# Measure cold-start-to-main-window and peak RSS while settling.
# Sets PERF_STARTUP_MS, PERF_WINDOW_ID, PERF_MAIN_RSS_KB, PERF_SERVER_RSS_KB,
# PERF_STARTUP_LEFTOVER.  Returns non-zero when no window appears.
perf_measure_startup() {
  local app=$1 tag=$2 settle_ms=${3:-5000}
  local log="$PERF_TMP/$tag.log"
  perf_start_xvfb || return 1
  PERF_APP=$app
  perf_new_home "$tag"
  local t0 t1 win end now main_peak=0 server_peak=0
  t0=$(date +%s%N)
  perf_launch_app "$app" "$log" ""
  PERF_APP_PID=$!
  if ! win=$(perf_wait_window 60000 "$PERF_APP_PID"); then
    perf_log "no main window from $app (log: $log)"
    perf_quit_app "$app"
    perf_stop_xvfb
    return 2
  fi
  t1=$(date +%s%N)
  PERF_STARTUP_MS=$(( (t1 - t0) / 1000000 ))
  PERF_WINDOW_ID=$win
  end=$(( t1 + settle_ms * 1000000 ))
  while :; do
    perf_sample_processes "$app"
    (( PERF_MAIN_KB > main_peak )) && main_peak=$PERF_MAIN_KB
    (( PERF_SERVER_KB > server_peak )) && server_peak=$PERF_SERVER_KB
    now=$(date +%s%N)
    (( now >= end )) && break
    sleep 0.2
  done
  PERF_MAIN_RSS_KB=$main_peak
  PERF_SERVER_RSS_KB=$server_peak
  perf_quit_app "$app"
  PERF_STARTUP_LEFTOVER=$PERF_LEFTOVER_SERVERS
  perf_stop_xvfb
  return 0
}
