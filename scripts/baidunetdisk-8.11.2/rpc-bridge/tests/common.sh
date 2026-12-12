#!/usr/bin/env bash
#
# T00: shared helpers for every test suite.
#
# Source this file from a test:
#   . "$(dirname "$0")/../../common.sh"
#
# It never assumes a fixed temporary path.  Every test gets its own
# directory/socket through be_init_test, and cleans up with a trap.
#
# Rules enforced by convention (see docs/rpc-bridge/INTERFACES.md):
#   - no /tmp/be-*.sock fixed paths;
#   - no pkill/killall; only kill PIDs this test started;
#   - no writes to the real HOME or to the installed app.

# Resolve the rpc-bridge root from this file's location.
if [[ -z "${BE_ROOT:-}" ]]; then
  BE_ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)
fi
export BE_ROOT

BE_TEST_TMP=""
BE_TEST_SOCK=""
BE_TEST_PIDS=()
BE_TEST_CLEANUP_HOOKS=()

be_log() { printf '[%s] %s\n' "${BE_SUITE:-test}" "$*" >&2; }
be_die() { be_log "FATAL: $*"; exit 1; }

be_have() { command -v "$1" >/dev/null 2>&1; }

be_require() {
  local c
  for c in "$@"; do
    be_have "$c" || be_die "required command not found: $c"
  done
}

# Unique directory for this process.  Never shared between suites.
be_tmpdir() {
  local base=${TMPDIR:-/tmp/opencode}
  mkdir -p "$base"
  mktemp -d "$base/be-${BE_TASK:-x}-${BE_SUITE:-test}-XXXXXX"
}

# Set up an isolated HOME/XDG/socket for the current test script.
# Usage: be_init_test [name]
be_init_test() {
  local name=${1:-test}
  BE_TEST_TMP=$(be_tmpdir)
  export BE_TEST_TMP
  export BE_TEST_NAME=$name
  export HOME="$BE_TEST_TMP/home"
  export XDG_CONFIG_HOME="$BE_TEST_TMP/home/.config"
  export XDG_CACHE_HOME="$BE_TEST_TMP/home/.cache"
  export XDG_DATA_HOME="$BE_TEST_TMP/home/.local/share"
  export XDG_RUNTIME_DIR="$BE_TEST_TMP/run"
  mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$XDG_DATA_HOME" \
           "$XDG_RUNTIME_DIR"
  chmod 700 "$XDG_RUNTIME_DIR"
  BE_TEST_SOCK="$XDG_RUNTIME_DIR/be.sock"
  export BE_TEST_SOCK
  export BE_TEST_URL="unix://$BE_TEST_SOCK"
  trap 'be_cleanup' EXIT INT TERM
}

be_cleanup() {
  local hook pid
  for hook in "${BE_TEST_CLEANUP_HOOKS[@]:-}"; do
    [[ -n "$hook" ]] && eval "$hook" >/dev/null 2>&1 || true
  done
  for pid in "${BE_TEST_PIDS[@]:-}"; do
    [[ -n "$pid" ]] || continue
    kill "$pid" >/dev/null 2>&1 || true
    wait "$pid" >/dev/null 2>&1 || true
  done
  if [[ -n "${BE_TEST_TMP:-}" && -d "$BE_TEST_TMP" ]]; then
    rm -rf "$BE_TEST_TMP"
  fi
}

be_on_cleanup() { BE_TEST_CLEANUP_HOOKS+=("$1"); }

# Register a PID started by this test.  Only these PIDs are ever killed.
be_track_pid() { BE_TEST_PIDS+=("$1"); }

be_kill_pid() {
  local pid=$1
  [[ -n "$pid" ]] || return 0
  kill "$pid" >/dev/null 2>&1 || true
  local i
  for i in $(seq 1 50); do
    kill -0 "$pid" >/dev/null 2>&1 || return 0
    sleep 0.1
  done
  kill -9 "$pid" >/dev/null 2>&1 || true
}

be_assert_eq() {
  local expected=$1 actual=$2 what=${3:-value}
  if [[ "$expected" != "$actual" ]]; then
    be_log "ASSERT FAILED: $what: expected '$expected', got '$actual'"
    return 1
  fi
}

be_assert_ne() {
  local a=$1 b=$2 what=${3:-value}
  if [[ "$a" == "$b" ]]; then
    be_log "ASSERT FAILED: $what: expected different from '$a'"
    return 1
  fi
}

be_assert_contains() {
  local haystack=$1 needle=$2 what=${3:-output}
  if [[ "$haystack" != *"$needle"* ]]; then
    be_log "ASSERT FAILED: $what does not contain '$needle'"
    be_log "actual: $haystack"
    return 1
  fi
}

be_assert_file() {
  local path=$1 what=${2:-file}
  [[ -e "$path" ]] || { be_log "ASSERT FAILED: $what missing: $path"; return 1; }
}

be_assert_cmd() {
  local what=$1
  shift
  if ! "$@"; then
    be_log "ASSERT FAILED: command failed: $what ($*)"
    return 1
  fi
}

# Wait until a Unix socket accepts a connection (or the file appears).
be_wait_socket() {
  local path=$1 timeout=${2:-10}
  local i
  for i in $(seq 1 $((timeout * 10))); do
    [[ -S "$path" ]] && return 0
    sleep 0.1
  done
  return 1
}

be_wait_file() {
  local path=$1 timeout=${2:-10}
  local i
  for i in $(seq 1 $((timeout * 10))); do
    [[ -e "$path" ]] && return 0
    sleep 0.1
  done
  return 1
}

# Run a command with a timeout (GNU timeout; the host has it).
be_timeout() {
  local secs=$1
  shift
  if be_have timeout; then
    timeout -k 2 "$secs" "$@"
  else
    "$@"
  fi
}

# Locate a built artefact produced by build.sh --out <dir>.
be_artifact() {
  local out=${1:-build/${BE_TASK:-x}}
  printf '%s\n' "$out"
}

# Skip a test with exit code 77 (run_all.sh reports SKIP).
be_skip() {
  be_log "SKIP: $*"
  exit 77
}

be_require_zig() {
  be_require zig
}

export -f be_log be_die be_have be_require be_tmpdir be_init_test be_cleanup \
          be_on_cleanup be_track_pid be_kill_pid be_assert_eq be_assert_ne \
          be_assert_contains be_assert_file be_assert_cmd be_wait_socket \
          be_wait_file be_timeout be_artifact be_skip be_require_zig 2>/dev/null || true
