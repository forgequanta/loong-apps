#!/usr/bin/env bash
#
# T00: test runner.  Discovers tests/**/test_*.py and tests/**/test_*.sh.
#
#   ./tests/run_all.sh --suite interface
#   ./tests/run_all.sh --suite g1_auth
#   ./tests/run_all.sh --list
#   ./tests/run_all.sh --all          # T24 only (BE_TASK=T24 or BE_ALLOW_ALL=1)
#
# Every test gets:
#   BE_ROOT, BE_TASK, BE_SUITE, BE_TEST_TMP, HOME, XDG_* and BE_TEST_SOCK
# pointing at a unique temp directory.  A test may exit 77 to mean SKIP.
#
# GUI suites (integration/e2e/perf) are never part of --all: they need an
# explicit --suite and a DISPLAY.  GUI tests are serialised with flock.
#
set -euo pipefail

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
cd "$ROOT"

SUITE=""
RUN_ALL=0
LIST=0
VERBOSE=0
TIMEOUT=${BE_TEST_TIMEOUT:-120}
FAIL_FAST=${BE_FAIL_FAST:-0}

usage() {
  cat <<'EOF'
usage: tests/run_all.sh --suite NAME [--timeout SECONDS] [-v]
       tests/run_all.sh --list
       tests/run_all.sh --all

--suite NAME   run tests under any directory named NAME (tests/**/NAME)
--all          run every non-GUI suite (only BE_TASK=T24 or BE_ALLOW_ALL=1)
--list         list discovered tests and exit
--timeout SEC  per-test timeout (default 120, env BE_TEST_TIMEOUT)
-v             echo test output even on success
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --suite) SUITE=${2:?--suite needs a name}; shift 2 ;;
    --all) RUN_ALL=1; shift ;;
    --list) LIST=1; shift ;;
    --timeout) TIMEOUT=${2:?--timeout needs seconds}; shift 2 ;;
    -v|--verbose) VERBOSE=1; shift ;;
    -h|--help) usage; exit 0 ;;
    *) echo "run_all.sh: unknown argument: $1" >&2; usage >&2; exit 2 ;;
  esac
done

if [[ $RUN_ALL -eq 1 && -z "$SUITE" ]]; then
  if [[ "${BE_TASK:-}" != "T24" && "${BE_ALLOW_ALL:-0}" != "1" ]]; then
    echo "run_all.sh: --all is restricted to T24 (set BE_TASK=T24 or BE_ALLOW_ALL=1)" >&2
    exit 2
  fi
fi

if [[ -z "$SUITE" && $RUN_ALL -eq 0 && $LIST -eq 0 ]]; then
  usage >&2
  exit 2
fi

# Discover test files.
declare -a TEST_FILES=()
declare -a TEST_SUITES=()

is_gui_suite() {
  case "$1" in
    integration|e2e|perf) return 0 ;;
    *) return 1 ;;
  esac
}

if [[ -n "$SUITE" ]]; then
  mapfile -t suite_dirs < <(find "$HERE" -type d -name "$SUITE" 2>/dev/null | sort)
  if [[ ${#suite_dirs[@]} -eq 0 ]]; then
    # Allow an explicit path relative to tests/.
    if [[ -d "$HERE/$SUITE" ]]; then
      suite_dirs=("$HERE/$SUITE")
    else
      echo "run_all.sh: no suite directory named '$SUITE' under $HERE" >&2
      exit 2
    fi
  fi
  for d in "${suite_dirs[@]}"; do
    while IFS= read -r f; do
      TEST_FILES+=("$f")
      TEST_SUITES+=("$SUITE")
    done < <(find "$d" -type f \( -name 'test_*.py' -o -name 'test_*.sh' \) ! -name 'test_headers.c' | sort)
  done
else
  # --all or --list: everything except GUI suites (unless explicitly listed).
  while IFS= read -r f; do
    rel=${f#"$HERE"/}
    suite=$(basename "$(dirname "$f")")
    # tests/groups/<suite>/test_*.sh -> suite dir name is the parent
    if [[ "$rel" == tests/groups/*/* ]]; then
      suite=$(basename "$(dirname "$f")")
    fi
    if is_gui_suite "$suite"; then continue; fi
    TEST_FILES+=("$f")
    TEST_SUITES+=("$suite")
  done < <(find "$HERE" -type f \( -name 'test_*.py' -o -name 'test_*.sh' \) ! -name 'test_headers.c' | sort)
fi

if [[ ${#TEST_FILES[@]} -eq 0 ]]; then
  echo "run_all.sh: no tests found${SUITE:+ for suite '$SUITE'}" >&2
  exit 2
fi

if [[ $LIST -eq 1 ]]; then
  i=0
  while [[ $i -lt ${#TEST_FILES[@]} ]]; do
    printf '%s\t%s\n' "${TEST_SUITES[$i]}" "${TEST_FILES[$i]#"$HERE"/}"
    i=$((i + 1))
  done
  exit 0
fi

# GUI suites need a display and are serialised.  This is checked once.
GUI=0
for s in "${TEST_SUITES[@]}"; do
  if is_gui_suite "$s"; then GUI=1; fi
done
if [[ $GUI -eq 1 && -z "${DISPLAY:-}" && "${BE_ALLOW_NO_DISPLAY:-0}" != "1" ]]; then
  echo "run_all.sh: GUI suite requires DISPLAY (or BE_ALLOW_NO_DISPLAY=1)" >&2
  exit 2
fi

PASS=0
FAIL=0
SKIP=0
FAILED_NAMES=()
LOGDIR=${BE_TEST_LOGDIR:-}
if [[ -z "$LOGDIR" ]]; then
  LOGDIR=$(mktemp -d "${TMPDIR:-/tmp/opencode}/be-logs-XXXXXX")
fi
mkdir -p "$LOGDIR"

cleanup_logs() {
  if [[ -z "${BE_TEST_LOGDIR:-}" && "${BE_KEEP_LOGS:-0}" != "1" ]]; then
    rm -rf "$LOGDIR"
  else
    echo "logs: $LOGDIR"
  fi
}
trap cleanup_logs EXIT

lock_gui() {
  local lockdir=${XDG_RUNTIME_DIR:-${TMPDIR:-/tmp/opencode}}
  mkdir -p "$lockdir"
  local lock="$lockdir/be-gui.lock"
  if command -v flock >/dev/null 2>&1; then
    exec 9>"$lock"
    flock 9
  else
    # mkdir-based fallback; best effort, serialises cooperating tests.
    local d="$lock.d"
    local i
    for i in $(seq 1 300); do
      if mkdir "$d" 2>/dev/null; then
        BE_LOCK_DIR="$d"
        return 0
      fi
      sleep 0.1
    done
  fi
}
unlock_gui() {
  if [[ -n "${BE_LOCK_DIR:-}" ]]; then rmdir "$BE_LOCK_DIR" 2>/dev/null || true; fi
  if command -v flock >/dev/null 2>&1; then exec 9>&- 2>/dev/null || true; fi
}

run_one() {
  local file=$1 suite=$2
  local rel=${file#"$HERE"/}
  local name
  name=$(printf '%s' "$rel" | tr '/ ' '__')
  local log="$LOGDIR/$name.log"
  local tmp
  tmp=$(mktemp -d "${TMPDIR:-/tmp/opencode}/be-run-XXXXXX")
  local rc=0

  echo "=== RUN  $rel (suite: $suite)"

  if is_gui_suite "$suite"; then lock_gui; fi

  local cmd=(python3 "$file")
  case "$file" in
    *.sh) cmd=(bash "$file") ;;
  esac

  (
    export BE_ROOT="$ROOT"
    export BE_TASK="${BE_TASK:-}"
    export BE_SUITE="$suite"
    export BE_TEST_TMP="$tmp"
    export TMPDIR="$tmp"
    export HOME="$tmp/home"
    export XDG_CONFIG_HOME="$tmp/home/.config"
    export XDG_CACHE_HOME="$tmp/home/.cache"
    export XDG_DATA_HOME="$tmp/home/.local/share"
    export XDG_RUNTIME_DIR="$tmp/run"
    export BE_TEST_SOCK="$tmp/run/be.sock"
    mkdir -p "$HOME" "$XDG_CONFIG_HOME" "$XDG_CACHE_HOME" "$XDG_DATA_HOME" "$XDG_RUNTIME_DIR"
    cd "$ROOT"
    if command -v timeout >/dev/null 2>&1; then
      timeout -k 5 "$TIMEOUT" "${cmd[@]}" >"$log" 2>&1
    else
      "${cmd[@]}" >"$log" 2>&1
    fi
  ) || rc=$?

  if is_gui_suite "$suite"; then unlock_gui; fi

  rm -rf "$tmp"

  if [[ $rc -eq 0 ]]; then
    PASS=$((PASS + 1))
    echo "=== PASS $rel"
    [[ $VERBOSE -eq 1 ]] && sed 's/^/    /' "$log"
  elif [[ $rc -eq 77 ]]; then
    SKIP=$((SKIP + 1))
    echo "=== SKIP $rel"
    [[ $VERBOSE -eq 1 ]] && sed 's/^/    /' "$log"
  else
    FAIL=$((FAIL + 1))
    FAILED_NAMES+=("$rel")
    echo "=== FAIL $rel (exit $rc)"
    echo "    log: $log"
    tail -n 80 "$log" | sed 's/^/    /'
    if [[ $FAIL_FAST -eq 1 ]]; then
      return 1
    fi
  fi
  return 0
}

echo "run_all.sh: ${#TEST_FILES[@]} test(s), timeout ${TIMEOUT}s, tmp under ${TMPDIR:-/tmp/opencode}"
i=0
while [[ $i -lt ${#TEST_FILES[@]} ]]; do
  if ! run_one "${TEST_FILES[$i]}" "${TEST_SUITES[$i]}"; then
    break
  fi
  i=$((i + 1))
done

echo
echo "summary: $PASS passed, $FAIL failed, $SKIP skipped"
if [[ $FAIL -gt 0 ]]; then
  printf 'failed: %s\n' "${FAILED_NAMES[@]}"
  exit 1
fi
exit 0
