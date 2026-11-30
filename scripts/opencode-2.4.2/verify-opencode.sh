#!/usr/bin/env bash
# opencode 2.4.2（loong64）端到端验证脚本
#
# 用法：
#   ./verify-opencode.sh [opencode 启动器路径]
#   ./verify-opencode.sh ./opencode-portable-2.4.2/opencode
#
# 默认参数为当前目录下的 ./opencode。
# 会做：
#   1) --version 是否为 2.4.2
#   2) 起一个临时 serve（独立 HOME/XDG，不污染你的配置）
#   3) 建会话 -> 建终端（执行命令并写入标记文件）-> 调 snapshot 读取屏幕
#   4) 校验标记文件内容、stty 尺寸、snapshot 文本
#   5) 退出前清理临时目录与该实例的 daemon
#
# 环境变量：
#   PORT=4287            临时端口
#   EXPECT_VERSION=2.4.2 期望版本
set -euo pipefail

OC=${1:-./opencode}
PORT=${PORT:-4287}
EXPECT_VERSION=${EXPECT_VERSION:-2.4.2}

say() { printf '\033[1;32m[verify]\033[0m %s\n' "$*"; }
fail() { printf '\033[1;31m[FAIL]\033[0m %s\n' "$*" >&2; exit 1; }

[ -x "$OC" ] || fail "找不到可执行文件：$OC"

# 先建独立 HOME/XDG，再做版本检查：避免污染用户日志，也避免只读 HOME 下写日志失败
TMP=$(mktemp -d "$PWD/.verify.XXXXXX")
export HOME="$TMP/home"
export XDG_DATA_HOME="$TMP/data" XDG_CONFIG_HOME="$TMP/config"
export XDG_CACHE_HOME="$TMP/cache" XDG_STATE_HOME="$TMP/state"
export OPENCODE_SERVER_PASSWORD="verify-$RANDOM"
mkdir -p "$HOME"

say "1/5 版本检查"
VERSION=$("$OC" --version 2>/dev/null | tail -1)
[ "$VERSION" = "opencode v$EXPECT_VERSION" ] || fail "版本不符：$VERSION（期望 opencode v$EXPECT_VERSION）"
say "    $VERSION"

SERVE_PID=""
cleanup() {
  [ -n "$SERVE_PID" ] && kill "$SERVE_PID" 2>/dev/null || true
  pkill -f "opencode-pty.*$(basename "$TMP")" 2>/dev/null || true
  rm -rf "$TMP"
}
trap cleanup EXIT

say "2/5 启动临时 serve（127.0.0.1:$PORT）"
"$OC" serve --hostname 127.0.0.1 --port "$PORT" >"$TMP/serve.log" 2>&1 &
SERVE_PID=$!
AUTH="opencode:$OPENCODE_SERVER_PASSWORD"
for _ in $(seq 1 40); do
  if curl -sf -o /dev/null -u "$AUTH" "http://127.0.0.1:$PORT/api/info"; then break; fi
  kill -0 "$SERVE_PID" 2>/dev/null || { tail -5 "$TMP/serve.log" >&2; fail "serve 启动失败"; }
  sleep 0.5
done
curl -sf -o /dev/null -u "$AUTH" "http://127.0.0.1:$PORT/api/info" || fail "serve 无响应"
say "    serve ok"

say "3/5 创建会话与终端"
SID=$(curl -sf -u "$AUTH" -H 'content-type: application/json' \
  -d '{"title":"verify"}' "http://127.0.0.1:$PORT/api/session" |
  python3 -c 'import sys,json;print(json.load(sys.stdin)["data"]["id"])') || fail "建会话失败"
MARKER="$TMP/marker.txt"
BODY=$(MARKER="$MARKER" python3 - <<'PY'
import json, os
print(json.dumps({
    "args": ["-lc", f"echo VERIFY-OK; echo VERIFY-OK > '{os.environ['MARKER']}'; stty size >> '{os.environ['MARKER']}'; sleep 30"],
    "title": "verify",
    "env": {},
    "size": {"cols": 100, "rows": 30},
}))
PY
)
RESP=$(curl -sf -u "$AUTH" -H 'content-type: application/json' -d "$BODY" \
  "http://127.0.0.1:$PORT/api/experimental/session/$SID/terminal") || fail "建终端失败（503 通常表示 daemon 不可用）"
PTY_ID=$(printf '%s' "$RESP" | python3 -c 'import sys,json;print(json.load(sys.stdin)["data"]["id"])') || fail "返回里没有 pty id"
say "    session=$SID pty=$PTY_ID"

say "4/5 校验命令执行与尺寸"
for _ in $(seq 1 20); do [ -s "$MARKER" ] && break; sleep 0.2; done
[ -s "$MARKER" ] || fail "终端内命令没有执行（marker 未生成）"
MARKER_TEXT=$(tr '\n' '|' <"$MARKER")
[ "$MARKER_TEXT" = "VERIFY-OK|30 100|" ] || fail "marker 内容不符：$MARKER_TEXT"
say "    $MARKER_TEXT"

say "5/5 校验 snapshot（终端渲染数据）"
SNAP=$(curl -sf -u "$AUTH" "http://127.0.0.1:$PORT/api/experimental/persistent-pty/$PTY_ID/snapshot") ||
  fail "snapshot 失败（返回 503 时通常是 daemon 的 ghostty ABI 没修）"
SNAP="$SNAP" python3 - <<'PY' || exit 1
import os, sys, json
d = json.loads(os.environ["SNAP"]).get("data") or {}
text = d.get("text") or ""
size = (d.get("info") or {}).get("size") or {}
if "VERIFY-OK" not in text:
    sys.exit(f"snapshot 文本里没有 VERIFY-OK：{text!r}")
if size.get("cols") != 100 or size.get("rows") != 30:
    sys.exit(f"snapshot 尺寸不对：{size}")
print(f"    snapshot text={text.strip()!r} size={size}")
PY

say "全部通过 ✅"
