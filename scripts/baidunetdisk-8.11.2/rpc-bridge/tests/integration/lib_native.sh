#!/usr/bin/env bash
#
# T20/T21 shared helpers: assemble a native-Electron Baidu Netdisk stage,
# launch it on Xvfb with an isolated HOME/XDG tree, inspect the RPC bridge
# process model, and record machine-readable PASS/FAIL/SKIP evidence.
#
# Source from tests/integration/run_native.sh or tests/e2e/run_matrix.sh:
#   . "$(dirname "$0")/lib_native.sh"          # integration
#   . "$(dirname "$0")/../integration/lib_native.sh"   # e2e
#
# Hard rules encoded here:
#   * never write to /opt or the real HOME;
#   * every temporary path lives under TMPDIR (/tmp/opencode by default) or
#     the caller's build/<task>/ evidence root;
#   * only PIDs started by this script are signalled; no pkill/pgrep -f;
#   * GUI runs are serialised by an flock held by the caller (or by us when
#     the caller did not already hold it).
#
# The scripts deliberately do not source tests/common.sh: that helper owns a
# much larger test-rabbit-hole and resets HOME before the caller can capture
# the pristine cache paths.  The few primitives needed here are local.

set -u

# ---------------------------------------------------------------------------
# paths and pristine inputs
# ---------------------------------------------------------------------------

if [[ -z "${BE_RPC_ROOT:-}" ]]; then
  BE_RPC_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
fi
export BE_RPC_ROOT

# Capture the real home before any test touches HOME.  Pristine inputs live
# in the user's cache, not in the repo.
BE_REAL_HOME=${BE_REAL_HOME:-${HOME}}
BE_TASK=${BE_TASK:-T20}

BE_ELECTRON_DIR=${BE_ELECTRON_DIR:-$BE_REAL_HOME/.cache/baidunetdisk-rpc/electron}
BE_APP_SRC=${BE_APP_SRC:-/opt/baidunetdisk}
BE_ASAR_RESOURCES=${BE_ASAR_RESOURCES:-$BE_RPC_ROOT/native-addons/build/resources}
BE_BUILD=${BE_BUILD:-$BE_RPC_ROOT/build/$BE_TASK}

BE_DISPLAY=${BE_DISPLAY:-:99}
BE_DISPLAY_SIZE=${BE_DISPLAY_SIZE:-1280x1024x24}
BE_GUI_LOCK=${BE_GUI_LOCK:-/tmp/opencode/be-gui.lock}
BE_SCREENSHOT_CMD=${BE_SCREENSHOT_CMD:-import}
BE_STAGE_SETTLE=${BE_STAGE_SETTLE:-10}
BE_WINDOW_TIMEOUT=${BE_WINDOW_TIMEOUT:-35}
BE_KEEP=${BE_KEEP:-0}

BE_APP=""             # stage app root (…/opt/baidunetdisk)
BE_STAGE=""           # stage root
BE_RUN_DIR=""
BE_EVIDENCE_DIR=""
BE_RESULTS_TSV=""
BE_META_FILE=""
BE_APP_PID=""
BE_APP_PIDS=()
BE_CHILD_PIDS=()
BE_CLEANUP_DONE=0
BE_GUI_LOCK_OWNED=0
BE_CASE_PASS=0
BE_CASE_FAIL=0
BE_CASE_SKIP=0
BE_CASE_MANUAL=0
BE_START_MONO_US=0

# ---------------------------------------------------------------------------
# logging / assertions
# ---------------------------------------------------------------------------

be_log()  { printf '[%s] %s\n' "${BE_TAG:-native}" "$*"; }
be_warn() { printf '[%s] WARN: %s\n' "${BE_TAG:-native}" "$*" >&2; }
be_die()  { printf '[%s] FATAL: %s\n' "${BE_TAG:-native}" "$*" >&2; exit 2; }

be_have() { command -v "$1" >/dev/null 2>&1; }

be_require_cmds() {
  local c
  for c in "$@"; do
    be_have "$c" || be_die "required command not found: $c"
  done
}

be_require_inputs() {
  [[ -x "$BE_ELECTRON_DIR/electron" ]] || \
    be_die "loong64 Electron missing: $BE_ELECTRON_DIR/electron (set BE_ELECTRON_DIR)"
  [[ -d "$BE_APP_SRC" ]] || \
    be_die "x86 app source missing: $BE_APP_SRC (set BE_APP_SRC)"
  [[ -f "$BE_ASAR_RESOURCES/app.asar" ]] || \
    be_die "T07 app.asar missing: $BE_ASAR_RESOURCES/app.asar (set BE_ASAR_RESOURCES)"
  [[ -x "$BE_BUILD/be-server" ]] || \
    be_die "be-server missing: $BE_BUILD/be-server (run ./build.sh --full --out $BE_BUILD)"
  [[ -f "$BE_BUILD/libbrowserengine-proxy.so" ]] || \
    be_die "proxy missing: $BE_BUILD/libbrowserengine-proxy.so"
}

# ---------------------------------------------------------------------------
# GUI lock
# ---------------------------------------------------------------------------
# The acceptance command wraps each script in
#   flock /tmp/opencode/be-gui.lock <script>
# A nested blocking flock on the same path would deadlock, so try a
# non-blocking lock: if it fails, an external holder is assumed and the run
# proceeds under that lock.
be_acquire_gui_lock() {
  local dir
  dir=$(dirname "$BE_GUI_LOCK")
  mkdir -p "$dir"
  exec 9>"$BE_GUI_LOCK" || be_die "cannot open GUI lock $BE_GUI_LOCK"
  if flock -n 9; then
    BE_GUI_LOCK_OWNED=1
    be_log "GUI lock acquired internally: $BE_GUI_LOCK"
  else
    be_log "GUI lock already held externally: $BE_GUI_LOCK"
  fi
}

# ---------------------------------------------------------------------------
# result recording (TSV -> JSON)
# ---------------------------------------------------------------------------

be_results_init() {
  local root=${1:?results root}
  local name=${2:-run}
  local stamp
  stamp=$(date +%Y%m%d-%H%M%S)
  mkdir -p "$root"
  root=$(cd "$root" && pwd)
  BE_EVIDENCE_DIR="$root/$name-$stamp"
  mkdir -p "$BE_EVIDENCE_DIR"
  BE_EVIDENCE_DIR=$(cd "$BE_EVIDENCE_DIR" && pwd)
  BE_RESULTS_TSV="$BE_EVIDENCE_DIR/results.tsv"
  BE_META_FILE="$BE_EVIDENCE_DIR/meta.env"
  : >"$BE_RESULTS_TSV"
  : >"$BE_META_FILE"
  ln -sfn "$BE_EVIDENCE_DIR" "$root/latest" 2>/dev/null || true
  export BE_EVIDENCE_DIR BE_RESULTS_TSV
}

be_meta() {
  [[ -n "${BE_META_FILE:-}" ]] || return 0
  local k=$1 v=$2
  printf '%s=%s\n' "$k" "$v" >>"$BE_META_FILE"
}

# be_case STATUS NAME DETAIL [EVIDENCE]
# STATUS is PASS, FAIL, SKIP or INFO.  DETAIL must be one line.
be_case() {
  local status=$1 name=$2 detail=$3 evidence=${4:-}
  # TSV: tabs/newlines would corrupt the file.
  detail=${detail//$'\t'/ }
  detail=${detail//$'\n'/ }
  evidence=${evidence//$'\t'/ }
  evidence=${evidence//$'\n'/ }
  printf '%s\t%s\t%s\t%s\n' "$status" "$name" "$detail" "$evidence" \
    >>"$BE_RESULTS_TSV"
  case "$status" in
    PASS) BE_CASE_PASS=$((BE_CASE_PASS + 1)); printf '[PASS] %s — %s\n' "$name" "$detail" ;;
    FAIL) BE_CASE_FAIL=$((BE_CASE_FAIL + 1)); printf '[FAIL] %s — %s\n' "$name" "$detail" ;;
    SKIP) BE_CASE_SKIP=$((BE_CASE_SKIP + 1)); printf '[SKIP] %s — %s\n' "$name" "$detail" ;;
    INFO) printf '[INFO] %s — %s\n' "$name" "$detail" ;;
    MANUAL) BE_CASE_MANUAL=$((BE_CASE_MANUAL + 1)); printf '[manual] %s — %s\n' "$name" "$detail" ;;
    *)    printf '[?]    %s — %s\n' "$name" "$detail" ;;
  esac
  if [[ -n "$evidence" ]]; then
    printf '       evidence: %s\n' "$evidence"
  fi
}

be_results_json() {
  local out=${1:-$BE_EVIDENCE_DIR/report.json}
  python3 - "$BE_RESULTS_TSV" "$BE_META_FILE" "$out" <<'PY'
import json, os, sys
tsv, meta, out = sys.argv[1:4]
cases = []
with open(tsv, encoding='utf-8', errors='replace') as f:
    for line in f:
        line = line.rstrip('\n')
        if not line:
            continue
        parts = line.split('\t')
        while len(parts) < 4:
            parts.append('')
        status, name, detail, evidence = parts[:4]
        cases.append({'case': name, 'status': status,
                      'detail': detail, 'evidence': evidence})
metadata = {}
with open(meta, encoding='utf-8', errors='replace') as f:
    for line in f:
        line = line.rstrip('\n')
        if '=' in line:
            k, v = line.split('=', 1)
            metadata[k] = v
summary = {'pass': 0, 'fail': 0, 'skip': 0, 'info': 0, 'manual': 0}
for c in cases:
    s = c['status'].lower()
    if s in summary:
        summary[s] += 1
doc = {'metadata': metadata, 'summary': summary, 'cases': cases}
tmp = out + '.tmp'
with open(tmp, 'w', encoding='utf-8') as f:
    json.dump(doc, f, ensure_ascii=False, indent=2)
    f.write('\n')
os.replace(tmp, out)
print(out)
PY
}

be_final_summary() {
  local out
  out=$(be_results_json "$BE_EVIDENCE_DIR/report.json")
  be_log "summary: $BE_CASE_PASS passed, $BE_CASE_FAIL failed, $BE_CASE_SKIP skipped, $BE_CASE_MANUAL manual"
  be_log "evidence: $BE_EVIDENCE_DIR"
  be_log "report:   $out"
  [[ $BE_CASE_FAIL -eq 0 ]]
}

# ---------------------------------------------------------------------------
# stage assembly
# ---------------------------------------------------------------------------

be_stage_key() {
  # Identify the exact bridge build + repacked asar used.  If either changes,
  # the stage is rebuilt rather than silently reusing stale binaries.
  {
    sha256sum "$BE_BUILD/be-server" "$BE_BUILD/libbrowserengine-proxy.so" \
              "$BE_ASAR_RESOURCES/app.asar" 2>/dev/null
    stat -c '%s %Y' "$BE_ELECTRON_DIR/electron" 2>/dev/null
  } | sha256sum | cut -d' ' -f1
}

be_stage_valid() {
  local stage=$1 key=$2
  [[ -x "$stage/opt/baidunetdisk/baidunetdisk" ]] || return 1
  [[ -x "$stage/opt/baidunetdisk/be-server" ]] || return 1
  [[ -f "$stage/opt/baidunetdisk/libbrowserengine-x86_64.so" ]] || return 1
  [[ -f "$stage/.stage-info" ]] || return 1
  grep -qx "key=$key" "$stage/.stage-info"
}

# be_assemble_stage STAGE_ROOT [reuse]
be_assemble_stage() {
  local stage=$1 reuse=${2:-1}
  local key app
  key=$(be_stage_key)
  app="$stage/opt/baidunetdisk"

  case "$stage" in
    /|/opt|/opt/*|"$BE_REAL_HOME"|"$BE_REAL_HOME"/*)
      be_die "refusing to assemble a stage at unsafe path: $stage" ;;
  esac
  if [[ ${#stage} -lt 8 ]]; then
    be_die "stage path too short: $stage"
  fi

  if [[ "$reuse" == 1 ]] && be_stage_valid "$stage" "$key"; then
    BE_STAGE=$stage
    BE_APP=$app
    be_log "reusing stage: $stage (key $key)"
    return 0
  fi

  if [[ -e "$stage" && ! -f "$stage/.stage-info" && -n "$(ls -A "$stage" 2>/dev/null)" ]]; then
    if [[ -x "$app/baidunetdisk" && -x "$app/be-server" ]]; then
      be_warn "reusing foreign stage without marker: $stage"
      BE_STAGE=$stage
      BE_APP=$app
      echo "key=$key" >"$stage/.stage-info" 2>/dev/null || true
      return 0
    fi
    be_die "stage directory is non-empty and not a stage: $stage"
  fi

  be_log "assembling stage: $stage"
  rm -rf "$stage"
  mkdir -p "$app/x86_64"
  chmod 755 "$stage" "$stage/opt" "$app"

  # 1. x86 package tree as the base (resources/core.asar, service binaries,
  #    GTK helper libs, etc.).  Never modify /opt.
  cp -a "$BE_APP_SRC/." "$app/"

  # 2. Replace the Electron runtime with the loong64 build.
  cp -a "$BE_ELECTRON_DIR/electron" "$app/baidunetdisk"
  local f
  for f in chrome_100_percent.pak chrome_200_percent.pak chrome_crashpad_handler \
           chrome-sandbox icudtl.dat resources.pak snapshot_blob.bin \
           v8_context_snapshot.bin vk_swiftshader_icd.json version \
           libffmpeg.so libEGL.so libGLESv2.so libvulkan.so.1 libvk_swiftshader.so; do
    [[ -e "$BE_ELECTRON_DIR/$f" ]] && cp -a "$BE_ELECTRON_DIR/$f" "$app/$f"
  done
  rm -rf "$app/locales"
  cp -a "$BE_ELECTRON_DIR/locales" "$app/locales"

  # 3. x86_64 media libs consumed by the x86 engine server.
  for f in libEGL.so libGLESv2.so libvulkan.so.1 libvk_swiftshader.so libffmpeg.so; do
    [[ -e "$BE_APP_SRC/$f" ]] && cp -a "$BE_APP_SRC/$f" "$app/x86_64/$f"
  done

  # 4. T07-repacked app.asar + unpacked native addons.
  rm -f "$app/resources/app.asar"
  rm -rf "$app/resources/app.asar.unpacked"
  cp -a "$BE_ASAR_RESOURCES/app.asar" "$app/resources/app.asar"
  cp -a "$BE_ASAR_RESOURCES/app.asar.unpacked" "$app/resources/app.asar.unpacked"

  # 5. Real x86 engine library aside; loong64 proxy + x86 server on top.
  if [[ -f "$app/libbrowserengine.so" && ! -e "$app/libbrowserengine-x86_64.so" ]]; then
    mv "$app/libbrowserengine.so" "$app/libbrowserengine-x86_64.so"
  fi
  cp -a "$BE_BUILD/libbrowserengine-proxy.so" "$app/libbrowserengine.so"
  cp -a "$BE_BUILD/be-server" "$app/be-server"
  chmod 755 "$app/baidunetdisk" "$app/be-server"

  # 6. Desktop entries should point at the stage, not /opt.
  sed -i "s#/opt/baidunetdisk#$app#g" "$app/baidunetdisk.desktop" 2>/dev/null || true
  sed -i "s#/opt/baidunetdisk#$app#g" "$app/baidunetdiskv.desktop" 2>/dev/null || true

  {
    echo "key=$key"
    echo "assembled=$(date -Is)"
    echo "build=$BE_BUILD"
    echo "electron=$BE_ELECTRON_DIR/electron"
    echo "app_src=$BE_APP_SRC"
    echo "asar=$BE_ASAR_RESOURCES/app.asar"
  } >"$stage/.stage-info"

  BE_STAGE=$stage
  BE_APP=$app
  be_meta "stage" "$BE_STAGE"
  be_meta "stage_key" "$key"
  be_log "stage ready: $app"
}

# ---------------------------------------------------------------------------
# isolated run directory + launch
# ---------------------------------------------------------------------------

be_run_dirs_init() {
  local parent=$1 name=${2:-run}
  # The runtime tree MUST have a short path: Chromium's process-singleton
  # socket is a sockaddr_un (108 bytes) and its XDG_RUNTIME_DIR/TMPDIR live
  # under it.  Evidence may live deep under build/<task>/..., so keep runtime
  # dirs in /tmp/opencode and copy logs into evidence later.
  local base=${BE_RUNTIME_ROOT:-/tmp/opencode}
  mkdir -p "$base"
  BE_RUN_DIR=$(mktemp -d "$base/${name}-XXXXXX") || be_die "cannot create runtime dir under $base"
  mkdir -p "$BE_RUN_DIR"/{home,run,log,tmp}
  chmod 700 "$BE_RUN_DIR/run"
  mkdir -p "$BE_RUN_DIR/home/.config" "$BE_RUN_DIR/home/.cache" \
           "$BE_RUN_DIR/home/.local/share"
  be_meta "run_dir" "$BE_RUN_DIR"
  be_meta "home" "$BE_RUN_DIR/home"
  be_meta "display" "$BE_DISPLAY"
}

# Copy runtime logs into the evidence directory before the short runtime tree
# is removed.  Returns the evidence log directory.
be_collect_evidence() {
  local dst="$BE_EVIDENCE_DIR/${1:-logs}"
  mkdir -p "$dst"
  cp -a "$BE_RUN_DIR/log/." "$dst/" 2>/dev/null || true
  # Trace files can be large; keep a bounded copy for the report.
  if [[ -f "$dst/trace.jsonl" ]] && [[ $(stat -c %s "$dst/trace.jsonl" 2>/dev/null || echo 0) -gt 20000000 ]]; then
    tail -c 20000000 "$dst/trace.jsonl" >"$dst/trace.tail.jsonl" 2>/dev/null || true
    rm -f "$dst/trace.jsonl"
  fi
  printf '%s\n' "$dst"
}

be_mono_us() {
  python3 - <<'PY'
import time
print(int(time.clock_gettime(time.CLOCK_MONOTONIC) * 1_000_000))
PY
}

# be_launch_app [extra args...]
be_launch_app() {
  local app=$BE_APP
  local home="$BE_RUN_DIR/home"
  local run="$BE_RUN_DIR/run"
  local log="$BE_RUN_DIR/log"
  local tmp="$BE_RUN_DIR/tmp"

  [[ -x "$app/baidunetdisk" ]] || be_die "missing staged executable: $app/baidunetdisk"

  BE_START_MONO_US=$(be_mono_us)
  # setsid: the app becomes its own session/process-group leader, which lets
  # teardown signal the whole tree without touching anything else.
  (
    cd "$app" || exit 1
    export DISPLAY="$BE_DISPLAY"
    export HOME="$home"
    export XDG_CONFIG_HOME="$home/.config"
    export XDG_CACHE_HOME="$home/.cache"
    export XDG_DATA_HOME="$home/.local/share"
    export XDG_RUNTIME_DIR="$run"
    export TMPDIR="$tmp"
    export BE_SOCKET_DIR="$run"
    export BE_TRACE_FILE="$log/trace.jsonl"
    export BE_LOG_FILE="$log/be-server.log"
    export BE_DEBUG=1
    export BE_SPAWN_TIMEOUT_MS=20000
    # Keep locale consistent so the window title is exactly 百度网盘.
    export LANG=zh_CN.UTF-8 LANGUAGE=zh_CN:zh LC_ALL=zh_CN.UTF-8
    exec setsid ./baidunetdisk --no-sandbox --disable-gpu \
         --disable-dev-shm-usage "$@"
  ) >>"$log/app.stdout" 2>>"$log/app.stderr" &
  BE_APP_PID=$!
  BE_APP_PIDS+=("$BE_APP_PID")
  be_meta "app_pid" "$BE_APP_PID"
  be_meta "start_mono_us" "$BE_START_MONO_US"
  be_log "launched app pid=$BE_APP_PID (mono $BE_START_MONO_US us)"
}

# ---------------------------------------------------------------------------
# X11 / window helpers
# ---------------------------------------------------------------------------

be_windows_list() {
  DISPLAY="$BE_DISPLAY" xwininfo -root -tree 2>/dev/null
}

# be_find_main_window [timeout_s] -> prints id
# Match the window owned by OUR app PID (via _NET_WM_PID), never just the first
# window called 百度网盘: /tmp/opencode/... stages from other runs may still be
# on the shared :99 display.  Geometry filters out tray/helper windows.
be_find_main_window() {
  local timeout=${1:-$BE_WINDOW_TIMEOUT}
  local deadline=$((SECONDS + timeout)) id w h owner
  while (( SECONDS < deadline )); do
    for id in $(DISPLAY="$BE_DISPLAY" xdotool search --pid "$BE_APP_PID" 2>/dev/null); do
      owner=$(DISPLAY="$BE_DISPLAY" xprop -id "$id" _NET_WM_PID 2>/dev/null \
        | sed -n 's/.*= *//p')
      [[ "$owner" == "$BE_APP_PID" ]] || continue
      read -r w h < <(be_window_geom "$id")
      if [[ "${w:-0}" -ge 600 && "${h:-0}" -ge 400 ]]; then
        printf '%s\n' "$id"
        return 0
      fi
    done
    sleep 0.1
  done
  return 1
}

be_window_title() {
  DISPLAY="$BE_DISPLAY" xdotool getwindowname "$1" 2>/dev/null
}

be_window_geom() {
  local id=$1
  DISPLAY="$BE_DISPLAY" xwininfo -id "$id" 2>/dev/null \
    | awk '/Width:/ {w=$2} /Height:/ {h=$2} END {print w" "h}'
}

# Wait until a window has actually painted.  Electron maps the X window before
# the web contents finish their first frame; an immediate import would store a
# blank 215-byte image and make later pixel diffs meaningless.
be_wait_window_painted() { # ID OUT [timeout_s]
  local id=$1 out=$2 timeout=${3:-20} tmp="$2.tmp.png" i
  for ((i = 0; i < timeout * 4; i++)); do
    if DISPLAY="$BE_DISPLAY" "$BE_SCREENSHOT_CMD" -window "$id" "$tmp" 2>/dev/null; then
      sz=$(stat -c %s "$tmp" 2>/dev/null || echo 0)
      if [[ "$sz" -gt 10000 ]]; then
        mv "$tmp" "$out"
        return 0
      fi
    fi
    sleep 0.25
  done
  rm -f "$tmp"
  return 1
}
be_screenshot() { # ID OUT
  local id=$1 out=$2
  if ! DISPLAY="$BE_DISPLAY" "$BE_SCREENSHOT_CMD" -window "$id" "$out" 2>/dev/null; then
    DISPLAY="$BE_DISPLAY" "$BE_SCREENSHOT_CMD" -window root "$out" 2>/dev/null || true
  fi
}

be_click_window() { # ID X Y
  DISPLAY="$BE_DISPLAY" xdotool mousemove --window "$1" "$2" "$3" click 1 2>/dev/null
}

# There is no window manager under Xvfb, so the first click can be consumed
# while focus moves to the app.  Clicking the same tab twice is idempotent.
be_click_window_twice() { # ID X Y
  be_click_window "$1" "$2" "$3" || true
  sleep 0.2
  be_click_window "$1" "$2" "$3" || true
}

be_image_diff() { # A B -> absolute changed pixel count
  local a=$1 b=$2 out
  out=$(DISPLAY="$BE_DISPLAY" compare -metric AE "$a" "$b" null: 2>&1 || true)
  out=${out%% *}
  [[ "$out" =~ ^[0-9]+$ ]] || out=999999999
  printf '%s\n' "$out"
}

# ---------------------------------------------------------------------------
# process / ELF helpers
# ---------------------------------------------------------------------------

be_proc_state() { # PID -> single state char (empty if gone)
  local pid=$1 stat
  [[ -n "$pid" ]] || return 1
  stat=$(cat "/proc/$pid/stat" 2>/dev/null) || return 1
  [[ -n "$stat" ]] || return 1
  sed -E 's/^[0-9]+ \(.*\) ([A-Za-z]).*/\1/' <<<"$stat"
}

be_proc_comm() {
  [[ -n "${1:-}" ]] || return 1
  cat "/proc/$1/comm" 2>/dev/null | tr -d '\n'
}

be_proc_ppid() {
  local pid=${1:-} stat
  [[ -n "$pid" ]] || return 1
  stat=$(cat "/proc/$pid/stat" 2>/dev/null) || return 1
  [[ -n "$stat" ]] || return 1
  sed -E 's/^[0-9]+ \(.*\) [A-Za-z] ([0-9]+).*/\1/' <<<"$stat"
}

be_proc_alive() { # non-zombie and still present
  local st
  st=$(be_proc_state "$1") || return 1
  [[ "$st" != Z && "$st" != X ]]
}

be_proc_exe() { [[ -n "${1:-}" ]] && readlink -f "/proc/$1/exe" 2>/dev/null; }

be_pid_has_ancestor() { # PID ROOT
  local pid=$1 root=$2 guard=0 ppid
  while [[ -n "$pid" && "$pid" != 0 && "$guard" -lt 64 ]]; do
    [[ "$pid" == "$root" ]] && return 0
    ppid=$(be_proc_ppid "$pid") || return 1
    [[ "$ppid" == "$pid" ]] && return 1
    pid=$ppid
    guard=$((guard + 1))
  done
  return 1
}

be_pid_descendants() { # ROOT -> pid per line (excludes ROOT)
  local root=$1 pid ppid frontier all p c next
  frontier=$(for pid in /proc/[0-9]*; do
    pid=${pid##*/}
    [[ "$pid" == "$root" ]] && continue
    ppid=$(be_proc_ppid "$pid") || continue
    [[ "$ppid" == "$root" ]] && echo "$pid"
  done)
  all="$frontier"
  while [[ -n "$frontier" ]]; do
    next=""
    for p in $frontier; do
      c=$(for pid in /proc/[0-9]*; do
        pid=${pid##*/}
        ppid=$(be_proc_ppid "$pid") || continue
        [[ "$ppid" == "$p" ]] && echo "$pid"
      done)
      [[ -n "$c" ]] && next="$next $c"
    done
    all="$all $next"
    frontier=$next
  done
  tr ' ' '\n' <<<"$all" | awk 'NF && !seen[$0]++'
}

# Server processes belonging to this app instance.  A zombie keeps comm
# "be-server" and remains a child until reaped, so it is listed too; callers
# must use be_server_live to decide health.
be_server_pids() { # ROOT(optional; default app)
  local root=${1:-$BE_APP_PID} pid
  for pid in $(pgrep -x be-server 2>/dev/null); do
    if be_pid_has_ancestor "$pid" "$root"; then
      printf '%s\n' "$pid"
    fi
  done
}

be_server_live_pids() {
  local pid
  for pid in $(be_server_pids "$@"); do
    be_proc_alive "$pid" && printf '%s\n' "$pid"
  done
}

be_server_snapshot() { # ROOT -> "pid state" lines
  local root=${1:-$BE_APP_PID} pid st
  for pid in $(be_server_pids "$root"); do
    st=$(be_proc_state "$pid" 2>/dev/null || echo '?')
    printf '%s %s\n' "$pid" "$st"
  done
}

# Processes that have the loong64 proxy mapped = engine-loading processes.
be_loader_pids() { # ROOT
  local root=${1:-$BE_APP_PID} pid
  {
    printf '%s\n' "$root"
    be_pid_descendants "$root"
  } | while read -r pid; do
    [[ -n "$pid" && -r "/proc/$pid/maps" ]] || continue
    if grep -q 'libbrowserengine\.so' "/proc/$pid/maps" 2>/dev/null; then
      printf '%s\n' "$pid"
    fi
  done
}

be_elf_machine() { # FILE -> machine string
  [[ -n "${1:-}" && -e "$1" ]] || return 1
  LC_ALL=C readelf -h "$1" 2>/dev/null | sed -n 's/^[[:space:]]*Machine:[[:space:]]*//p'
}

be_elf_is_dynamic_exe() { # FILE
  [[ -n "${1:-}" && -e "$1" ]] || return 1
  LC_ALL=C readelf -l "$1" 2>/dev/null | grep -q 'Requesting program interpreter' || return 1
  LC_ALL=C readelf -d "$1" 2>/dev/null | grep -q 'NEEDED' || return 1
  return 0
}

# ---------------------------------------------------------------------------
# trace statistics
# ---------------------------------------------------------------------------

# be_trace_stats TRACE_FILE [start_mono_us]
# Emits key=value lines.  Invalid interleaved lines are skipped, never fatal:
# the proxy and the x86 server append to the same file from different threads.
be_trace_stats() {
  local trace=$1 start=${2:-0}
  python3 - "$trace" "$start" <<'PY'
import json, sys
path, start = sys.argv[1], int(sys.argv[2])
stats = dict(lines=0, bad_lines=0, requests=0, calls=0, errors=0,
             not_connected=0, first_error_us=0, last_us=0,
             calls_after_10s=0, not_connected_after_10s=0)
first_ts = None
if path:
    try:
        f = open(path, encoding='utf-8', errors='replace')
    except OSError:
        f = None
    if f:
        with f:
            for line in f:
                line = line.strip()
                if not line.startswith('{'):
                    stats['bad_lines'] += 1
                    continue
                try:
                    j = json.loads(line)
                except Exception:
                    stats['bad_lines'] += 1
                    continue
                ts = j.get('ts_us', 0) or 0
                if not isinstance(ts, int) or ts < 1_000_000 or ts > 10**15:
                    stats['bad_lines'] += 1
                    continue
                stats['lines'] += 1
                if first_ts is None or ts < first_ts:
                    first_ts = ts
                if ts > stats['last_us']:
                    stats['last_us'] = ts
                if j.get('msg') == 'REQUEST':
                    stats['requests'] += 1
                if 'status' in j and 'fn' in j:
                    stats['calls'] += 1
                    st = j.get('status')
                    if st != 0:
                        stats['errors'] += 1
                        if stats['first_error_us'] == 0:
                            stats['first_error_us'] = ts
                    if st == -1019:
                        stats['not_connected'] += 1
                if start and ts >= start + 10_000_000:
                    if 'status' in j and 'fn' in j:
                        stats['calls_after_10s'] += 1
                        if j.get('status') == -1019:
                            stats['not_connected_after_10s'] += 1
if first_ts is None:
    first_ts = 0
stats['first_us'] = first_ts
if first_ts and stats['first_error_us']:
    stats['first_error_offset_ms'] = (stats['first_error_us'] - first_ts) // 1000
else:
    stats['first_error_offset_ms'] = -1
if start:
    stats['first_trace_offset_ms'] = (first_ts - start) // 1000 if first_ts else -1
for k, v in stats.items():
    print(f'{k}={v}')
PY
}

be_trace_get() { # key stats_blob
  local want=$1 blob=$2
  sed -n "s/^${want}=//p" <<<"$blob" | head -1
}

# ---------------------------------------------------------------------------
# teardown
# ---------------------------------------------------------------------------

be_capture_children() {
  local pid
  [[ -n "$BE_APP_PID" ]] || return 0
  for pid in $(be_pid_descendants "$BE_APP_PID"); do
    BE_CHILD_PIDS+=("$pid")
  done
}

# Processes whose command line still carries this run's unique runtime path.
# Baidu Netdisk's netdisk_service double-forks and reparents itself, so it is
# no longer a child when the app exits; the unique cache_dir/socket args are
# proof that we started it.  This is not a name-based pkill.
be_run_dir_pids() {
  local pid cmd
  [[ -n "${BE_RUN_DIR:-}" ]] || return 0
  for pid in /proc/[0-9]*; do
    pid=${pid##*/}
    [[ "$pid" == "$$" || "$pid" == "${BASHPID:-$$}" ]] && continue
    cmd=$(cat "/proc/$pid/cmdline" 2>/dev/null | tr '\0' ' ') || continue
    [[ "$cmd" == *"$BE_RUN_DIR/"* ]] && printf '%s\n' "$pid"
  done
}

be_kill_run_orphans() {
  local pid
  for pid in $(be_run_dir_pids); do
    be_proc_alive "$pid" || continue
    kill -TERM "$pid" 2>/dev/null || true
  done
  sleep 0.4
  for pid in $(be_run_dir_pids); do
    be_proc_alive "$pid" || continue
    kill -KILL "$pid" 2>/dev/null || true
  done
}

be_quit_app() { # [grace_s]
  local grace=${1:-10} i
  [[ -n "$BE_APP_PID" ]] || return 0
  be_capture_children
  if ! be_proc_alive "$BE_APP_PID"; then
    wait "$BE_APP_PID" 2>/dev/null || true
    be_log "app already exited"
    return 0
  fi
  # SIGINT makes Electron run its normal shutdown (SIGTERM is ignored by this
  # app while it hides in the tray).
  kill -INT "$BE_APP_PID" 2>/dev/null || true
  for ((i = 0; i < grace * 10; i++)); do
    if ! be_proc_alive "$BE_APP_PID"; then
      wait "$BE_APP_PID" 2>/dev/null || true
      be_log "app exited after ~$((i * 100)) ms"
      return 0
    fi
    sleep 0.1
  done
  be_warn "app did not exit after SIGINT; escalating"
  kill -TERM "$BE_APP_PID" 2>/dev/null || true
  sleep 1
  if be_proc_alive "$BE_APP_PID"; then
    kill -KILL "$BE_APP_PID" 2>/dev/null || true
  fi
  wait "$BE_APP_PID" 2>/dev/null || true
  return 1
}

be_kill_leftovers() {
  # Signal only PIDs captured while the app tree still existed.  netdisk_service
  # double-forks, so it may no longer be a child by the time we get here.
  local pid
  for pid in "${BE_CHILD_PIDS[@]:-}"; do
    [[ -n "$pid" ]] || continue
    be_proc_alive "$pid" || continue
    kill -TERM "$pid" 2>/dev/null || true
  done
  sleep 0.5
  for pid in "${BE_CHILD_PIDS[@]:-}"; do
    [[ -n "$pid" ]] || continue
    be_proc_alive "$pid" || continue
    kill -KILL "$pid" 2>/dev/null || true
  done
}

be_cleanup() {
  [[ "$BE_CLEANUP_DONE" == 1 ]] && return 0
  BE_CLEANUP_DONE=1
  if [[ -n "$BE_APP_PID" ]] && be_proc_alive "$BE_APP_PID"; then
    be_quit_app 3 >/dev/null 2>&1 || true
  fi
  be_kill_leftovers >/dev/null 2>&1 || true
  be_kill_run_orphans >/dev/null 2>&1 || true
  if [[ "$BE_KEEP" != 1 && -n "$BE_RUN_DIR" && -d "$BE_RUN_DIR" ]]; then
    rm -rf "$BE_RUN_DIR"
  fi
}

be_install_traps() {
  trap 'be_cleanup' EXIT INT TERM
}

# ---------------------------------------------------------------------------
# environment preflight
# ---------------------------------------------------------------------------

be_check_display() {
  if ! DISPLAY="$BE_DISPLAY" xdpyinfo >/dev/null 2>&1; then
    if [[ "${BE_ALLOW_NO_DISPLAY:-0}" == 1 ]]; then
      be_skip_display=1
      return 0
    fi
    be_die "X display $BE_DISPLAY is not available (start Xvfb :99 with -extension GLX or set BE_ALLOW_NO_DISPLAY=1)"
  fi
  local ext
  ext=$(DISPLAY="$BE_DISPLAY" xdpyinfo 2>/dev/null | awk '/number of extensions/ {print}')
  be_log "display: $BE_DISPLAY (${ext:-ok})"
}
