# tests/perf/ — T23

性能与回归测试（GUI 套件，不进入 `--all`）。详细方法、实测数字和阈值见
`docs/rpc-bridge/notes/T23.md`。

## 完整测试

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge
export BE_TASK=T23
flock /tmp/opencode/be-gui.lock tests/perf/run.sh --stage build/T22/stage --soak 60
```

输出在 `build/T23/`：`perf-<UTC>.json`、`perf-latest.json`、`report.txt`。

可选项：

```text
--baseline          额外测 /opt/baidunetdisk（LATX，冷翻译，只报告不设阈值）
--soak SECONDS      soak 时长，0 关闭（默认 60）
--calls N           每个 bridge 函数测多少次（默认 1000）
--settle-ms MS      窗口出现后的 RSS 采样窗口（默认 5000）
--param-id ID       get_param_by_id 使用的 id（默认 9）
```

`run.sh` 自己会取得 `/tmp/opencode/be-gui.lock`；若调用方已用 `flock`
持有该锁（验收命令和 `tests/run_all.sh` 都会），会检测到继承的 fd 并跳过
重复加锁，不会死锁。

## 快速 smoke

```bash
./tests/run_all.sh --suite perf
```

只测启动 + 100 次 bridge 调用，约 5 秒。没有 Xvfb 且没有可用 `DISPLAY`
时退出 77（`[SKIP]`）。

## 规则

- 每个测量使用独立 Xvfb（`-extension GLX`）、独立 HOME/XDG；
- 只 kill 本进程启动的 PID 树 / 带本次唯一临时路径的进程；
- 不写 `/opt`，不写真实 HOME；
- LATX baseline 只读 `/opt`，冷翻译时间计入启动，不能和 native 的 5 s
  阈值混用。

## 依赖

`Xvfb`、`xwininfo`、`xdpyinfo`、`python3`、`jq`、`flock`；`setsid`
（util-linux）用于给 app 建独立进程组，缺失时退回普通 `spawn`。
