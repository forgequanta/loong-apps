# 百度网盘 8.11.2 RPC 桥接：最终验收记录（T24）

> 状态：**最终验收（待用户确认）**。
> 环境：Loongnix/Debian trixie，loongarch64，zig 0.17.1，Node 22.16，
> LATX（binfmt_misc x86_64），X11（Xvfb 用于自动化）。
> 应用：百度网盘 8.11.2（build 516），Electron 22.3.27（loong64 原生）。

## 1. 交付物

| 交付物 | 位置 |
| --- | --- |
| 桥接源码与测试 | `scripts/baidunetdisk-8.11.2/rpc-bridge/` |
| 设计/研究/任务书 | `docs/baidunetdisk-8.11.2-libbrowserengine-rpc-bridge.md`、`...-native-electron-research.md`、`...-rpc-bridge-tasks.md` |
| 共享等价性工具 | `tools/rpcprobe/`（`check`/`suite`/`trace`/`selftest`） |
| 覆盖矩阵 | `docs/rpc-bridge/COVERAGE.md` |
| 降级与差异 | `docs/rpc-bridge/DEGRADATIONS.md` |
| deb 包 | `scripts/baidunetdisk-8.11.2/rpc-bridge/packaging/build/baidunetdisk_8.11.2+rpc1_loong64.deb` |

架构：

```text
loong64 Electron 22.3.27（原生）
  └── koffi.load("<APP_DIR>/libbrowserengine.so")   ← loong64 代理
        └── Unix socket（$XDG_RUNTIME_DIR/be-<pid>-<rand>.sock, 0600）
              └── be-server（x86_64，LATX 透明运行）
                    └── dlopen libbrowserengine-x86_64.so（真实闭源库）
```

## 2. 构建与单元/集成测试（lead 亲自复跑）

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge
./build.sh --full --out build/full10
./tests/run_all.sh --suite <name>
```

| suite | 结果 | 说明 |
| --- | --- | --- |
| `interface` | 3/3 | 冻结头文件、api.json、replay server |
| `proxy_runtime` | 11/11 | 分帧、pending、超时、重连、fork、trace |
| `server_runtime` | 12/12 | 真实库、惰性策略、信号、退出拦截、进程卫生 |
| `codegen` | 4/4 | 385 导出、dispatch、确定性 |
| `callbacks` | 5/5 | 143 proto libffi、uv_async 主线程泵、koffi 实测 |
| `lifecycle` | 6/6 | spawn/attach/重启/fork 隔离 |
| `adapters` | 1/1（内部多断言） | FreeStr、数组、void*、inout、bool/float ABI |
| `coverage` | 1/1 | 385/385 分配、P0 无缺口 |
| `rpc_equivalence` | 3 pass + 1 skip | 全量 mock 矩阵；真实库子集见 §3 |
| `native_addons` | 33 检查 | koffi/uiohook/panel-window/native-util + 零 JS 改动 |

产物架构：代理为 LoongArch 共享库；`be-server` 为**动态链接** x86_64 ELF
（RUNPATH `$ORIGIN:$ORIGIN/x86_64`）。

## 3. 等价性证据（T18，核心正确性）

```bash
tools/rpcprobe/rpcprobe selftest
tools/rpcprobe/rpcprobe suite --cases tests/cases/T18 --lib mock --out build/T18/rpcprobe
```

- **385/385 函数、143/143 proto**（141 个端到端触发，2 个仅定义未引用）。
- 1471 个函数 case，1200 次回调事件，**0 差异**。
- 比较三层：直连 x86 C 调用、server 实际 C 参数、loong64 代理线上值。
- 归一化：字符串按字节+长度、f32/f64 按 IEEE 位模式、句柄按空/非空、
  回调按有序事件列表、FreeStr 校验内容与可释放。
- **负向自检**：故意扰动一个字符串参数后，工具报出 6 个差异并给出最小复现
  （`fn`/`field`/`expected`/`actual`），恢复后 0 差异。证明工具不是“永远通过”。

真实库子集（无需登录）：

| 函数 | 结果 |
| --- | --- |
| `get_version` | 等价（`1.3.7.42`） |
| `get_param_by_id(0)` | 等价（临时 HOME 路径） |
| `encrypt` / `decrypt` | 内容等价（加解密往返正确） |
| `get_cmdline` | 行为差异：库返回 NULL，桥接返回 `""`（D04） |

## 4. 真实应用证据（T20/T21 + lead 复测）

| 项目 | 结果 |
| --- | --- |
| 启动到登录窗口 | **通过**（原生 905×547 窗口，截图见 `build/T20/.../shots`） |
| 主进程架构 | LoongArch；无 x86 主进程 |
| `be-server` | x86_64 动态链接，常驻；10 s / 60 s / 180 s soak 均存活 |
| 引擎请求 | 146–396 次成功调用，无 -1019（稳定期） |
| 登录页交互 | 扫码/账号/短信 Tab 切换通过（像素变化 + 标题保持） |
| 进程模型 | 每个加载引擎的进程一个 server；无孤儿 |
| 崩溃恢复 | `kill -9` server 后应用不退出；**924 ms** 内出现替代 server，恢复后 181 次调用 0 个 `-1019` |
| 正常退出 | 应用退出后 server 在 1–2 s 内退出，socket 清理，0 残留 |
| 库主动 `exit(0)` | 被拦截并 park 线程（D03），server 不再消失 |

长跑证据：lead 在私有 Xvfb 上跑 **180 s**，`servers=1` 全程恒定，
请求 140→145 持续成功，退出后 0 残留。

自动化结果：T20 `run_native.sh` **9/9**；T21 `run_matrix.sh` **6/6**
（含 `crash.recovery`）。证据在 `build/T20/{integration,e2e}/run-*`。

## 5. 性能（T23，lead 实测）

| 指标 | LATX 全量翻译版 | 原生 Electron + RPC 桥 |
| --- | --- | --- |
| 启动到窗口 | 9.32–9.95 s | **2.70–4.74 s**（取决于 LATX 翻译缓存冷热） |
| 主进程 RSS | 625–638 MB | 215–227 MB |
| 引擎进程 RSS | — | 154–158 MB |
| 合计 RSS | 625–638 MB | **约 370–385 MB** |
| `get_version` 延迟（预热后） | — | **78 µs/次**（p50 70，p95 112） |
| `get_param_by_id` 延迟（预热后） | — | **109 µs/次**（p50 105，p95 142） |

测试条件与口径：

- 同一台机器、私有 Xvfb、每次全新 HOME、冷启动；
- 启动时间取“进程启动到窗口出现”；
- 延迟为 **50 次预热后**的 1000 次调用均值（`tests/perf/latency.py`）；
  把首次调用（含 spawn + LATX 翻译，约 0.8 s）算进去会得到 0.3–0.9 ms
  的“冷均值”，不代表稳态。
- T23 harness：`tests/perf/run.sh`，阈值 7/7 通过。

## 6. 打包（T22）

- `baidunetdisk_8.11.2+rpc1_loong64.deb`，`Architecture: loong64`，
  `Installed-Size` 约 780 MiB，体积 226,112,192 B（216 MiB），
  SHA256 `b53d0f5fc2eaaa1f80d94db0e88d301102fee8c8a7f51dd05804555ea1d91b05`。
  包内 `be-server` SHA256 `fbdaaf3e…`、代理 `2fe99719…`，与 `build/T22` 逐字节一致。
- 内包含：loong64 Electron 运行时、T07 重打包 `app.asar`（零 JS 改动）、
  `core.asar`/`video_player.asar`、loong64 代理、x86 真实库（改名）、
  `be-server`、百度 x86 原生库/helper、x86 媒体库（`x86_64/`）、desktop/图标。
- 校验：59 项检查通过（架构、ABI `0x43`、RUNPATH、退出守卫、md5sums、
  `chrome-sandbox` 4755、desktop `Exec` 带 `--no-sandbox`、依赖均存在、
  可重复构建）。
- `apt-get --simulate install` 通过；真实安装/卸载为 `[manual]`。
- **解包后的 deb 目录直接运行验证**：登录窗口出现（905×547），
  `be-server` 正常启动，`global_init` 为 `client=2 trampoline=0`，
  退出后 0 残留——说明包内文件自洽，不依赖 stage 脚本。
- 回滚：`apt install baidunetdisk=8.11.2+latx1`（现有 LATX 包未改动）。

## 7. 降级与未验证

详见 `docs/rpc-bridge/DEGRADATIONS.md`：

- **D01**（P2）：仅 `BE_SERVER_AUTO_INIT=1` 时可能出现回调替换问题；默认关闭。
- **D03**（P2）：库自身 `ExitManager` 的 `exit(0)` 被抑制（park 线程）；
  库发起的重启/退出不再发生，需用户确认。
- **D04**（P3）：NULL `FreeStr` 与空串的差异。
- **未验证**（无测试账号）：登录、云端文件列表、上传/下载/分享/同步、
  播放器画面、文件对话框、托盘。均为 `[manual]`，不能写成通过。

## 8. 结论

**有条件交付**：

1. 启动到登录窗口、385 函数桥接等价性、进程模型、稳定性、
   崩溃恢复、干净退出、deb 打包均已验证。
2. 登录与云端功能需要真实账号做人工验收。
3. D03（抑制库主动退出）需要用户确认接受；可用
   `BE_SERVER_EXIT_THREAD_POLICY=process` 回退。
4. 用户确认后，可按 `[manual]` 清单完成最终验收。
