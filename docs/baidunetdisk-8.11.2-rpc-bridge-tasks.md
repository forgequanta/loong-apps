# 百度网盘 8.11.2：RPC 桥接实施任务书

> 状态：**草案，等待审核**。审核通过前不要开始任何实现任务（T00 起）。
>
> 使用方式：每完成一个任务，把该任务前的 `[ ]` 改成 `[x]`。
> 任务编号用于 subagent 分工、提交说明和验收记录。

---

## 执行状态（2026-12-12）

> 本文件是计划；实际执行的取舍与结果见本节、`docs/rpc-bridge/ACCEPTANCE.md`
> 与 `docs/rpc-bridge/DEGRADATIONS.md`。

- 已完成并验收：**T00–T07、T17、T18、T22**。
- 集成/E2E：**T20 通过**；**T21** 除“server 被 kill 后自动重启”外全部通过
  （T01 修复中，恢复后复测）。
- 性能：**T23** 已测（原生启动 4.74 s vs LATX 9.95 s；RSS 370 MB vs 638 MB；
  桥接调用 0.3–0.9 ms）。
- 待完成：**T24 最终验收**（用户确认与人工登录项）。
- 取舍：**G1–G7 未单独开任务**。codegen 已统一覆盖 385 个函数，T18 用
  mock 逐函数证明“直连 x86 库 vs RPC 桥”在参数、返回值、inout、回调上
  等价（385/385 函数、143/143 proto、0 差异），T17 覆盖矩阵按
  “T18 等价性 + E2E 人工”记录，不虚报分组测试结果。
- 新增实测结论：闭源库的 `ExitManager` 线程会在 `global_init` 后主动
  `exit(0)`；be-server 已拦截并将非主线程改为 park（D03，需用户确认）。

## 0. 执行规则

1. **先审核后执行**：本文档确认范围、拆分、验收标准后，再从 T00 开始。
2. **一个任务一个负责人**：每个任务只由一个 subagent 负责；负责人只修改
   “文件所有权”里属于自己的文件。
3. **共享接口先冻结**：`common/`、`*/runtime.h`、`*/callbacks.h`、
   `*/special.h`、`*/adapters.h`、`generated/` 的接口由 T00/T03
   负责，其他任务只读。
4. **构建和测试用通配发现**：`build.sh` 自动收集 `proxy/*.c`、
   `server/*.c`、`generated/*.c`、`groups/*.c`；`tests/run_all.sh` 自动
   发现 `tests/**/test_*.py|sh`。新增文件不需要改中央 Makefile。
5. **生成代码不手改**：`generated/*` 只由 T03 的生成器写入。其他任务
   发现签名/映射问题时，提交“codegen bug”给 T03，不直接改生成文件。
6. **独立验证**：每个任务必须能在不依赖其他未完成任务的情况下，用
   mock/fixture/单测完成自测；依赖真实登录的功能标为 `[manual]`。
7. **不提交密钥**：测试账号只通过环境变量
   `BE_TEST_USER` / `BE_TEST_PASS` 提供，不写进仓库。
8. **不跨文件修修补补**：需要改共享接口时，先找 T00/T03 负责人，
   由他们改并通知所有并行任务。

### 0.1 完成定义（DoD）

一个任务算完成，必须同时满足：

- 代码/文档已写入自己的文件范围；
- 构建通过：使用自己的 `BE_TASK` 和输出目录
  （`./build.sh --task Txx --out build/Txx`，或该任务约定的
  `--runtime-only` / `--codegen-only` / `--group gX`）；
  **不能使用共享 `build/`**；全量构建由 T20 复核；
- 自己的测试通过（`./tests/run_all.sh --suite <name>`）；
  临时目录/socket 唯一；不跑 `--all`；
- 没有修改别人的文件；VCS 操作符合 2.6.5：
  单 worktree 模式不 commit/checkout/reset；多 worktree 模式只在
  自己的 `task/Txx` 分支 commit，不 merge/checkout 别人/删 worktree；
- 写了 `docs/rpc-bridge/notes/<task-id>.md`，记录：
  - 做了什么；
  - 运行了哪些命令；
  - 结果/已知问题；
  - **降级记录**（没有就写“无”）；
  - 是否需要人工验收。
- 如果有降级，另写
  `docs/rpc-bridge/degradations/<task-id>.md`，字段见 0.4。

### 0.2 背景资料

执行前先读：

- 方案与风险：`docs/baidunetdisk-8.11.2-libbrowserengine-rpc-bridge.md`
- 直接替换 Electron 的失败点：
  `docs/baidunetdisk-8.11.2-native-electron-research.md`
- 已跑通的 PoC：`scripts/baidunetdisk-8.11.2/rpc-poc/`
- API 表：`scripts/baidunetdisk-8.11.2/rpc-poc/api-spec.jsonl`

### 0.3 本次审查记录（2026-12-12）

已按“能否真正集成”逐项检查，补齐了以下容易漏掉的部分：

- **T07 原生插件/app.asar**：koffi loong64、`uiohook-napi`、
  `@baidu/electron-panel-window`、`pc-electron-native-util` 必须处理，
  否则原生 Electron 在加载 `core.asar` 前就会失败。
- **API 表补全**：PoC 的 `api-spec.jsonl` 只覆盖 core（351 函数/
  132 proto）；`video_player/main.js` 还有 34 函数/11 proto，
  完整是 **385 函数/143 proto**。T00 必须合并，T14/T17 必须覆盖。
- **T02/T20 动态链接与 gtkmm**：server 必须动态链接；真实库没有
  RPATH，需要 `LD_LIBRARY_PATH=$APP_DIR/x86_64:$APP_DIR` 或
  `RPATH=$ORIGIN`。
- **T20 文件替换**：原生 Electron 运行时文件要替换，但百度 x86
  原生库/helper（`netdisk_service`、`baidunetdiskhost`、`libplayer`、
  `libkernel`、`libminosagent` 等）要保留。
- **T20/T21 utility process**：`pathLoaderProcess` 会在未 `global_init`
  时取下载目录，必须验证不崩。
- **T04 线程/重入**：回调线程亲和性、回调内同步调用库函数、
  主线程队列策略都写入任务。
- **T05 安全/恢复**：socket 0600、`SO_PEERCRED`、stale socket、
  server 崩溃重连。
- **T06 类型边界**：普通 string 不能 free、FreeStr 28 个、
  字符串数组、`void*`、bool/float/double ABI。
- **T22 打包**：补全 x86 原生库/helper、T07 的 app.asar、
  第三方 license。
- **T23 稳定性**：补 30 分钟 soak、fd/RSS、多 renderer 资源。
- **T18 RPC 一致性**：补“直连 x86 库 vs RPC 桥”的三层 trace
  对比（385 函数/143 proto），不是只看“没崩溃”。

仍未消除、需要在集成阶段验证的风险：

1. `libplayer` 是否只依赖 X11，能否跨进程嵌入视频窗口；
2. 回调从库工作线程进入 Electron JS 的线程亲和性；
3. 回调内同步再调用库函数的嵌套请求；
4. 库是否依赖 PID/`/proc/self/exe` 做路径或锁；
5. 没有测试账号时，登录/云端功能只能标记“未验证”。

### 0.4 降级策略与记录

**原则：先尽最大努力做原生/完整实现；只有确实做不到时才降级，
并且必须记录，不能静默降级。**

允许降级的典型情况：

- 闭源插件无法重编，且没有等价 N-API 兼容层；
- `libplayer` 跨进程窗口嵌入在 X11 下不可行；
- 文件对话框无法用外部 XID 做父窗口；
- 某个库函数/回调在当前 Electron 版本下无法安全桥接；
- 时间/风险原因，经负责人确认先交付部分功能。

每条降级必须记录以下字段：

| 字段 | 内容 |
| --- | --- |
| ID | `D01`、`D02`… |
| 任务 | 例如 T07 / T14 / T15 |
| 功能点 | 例如 `pc-native-util.BetterCompare` |
| 等级 | P0 / P1 / P2 |
| 状态 | 降级 / stub / 不支持 |
| 原因 | 为什么做不到 |
| 已尝试方案 | 重编、源码、兼容 addon、替代协议等 |
| 降级实现 | JS 替换、no-op、返回错误、helper 等 |
| 用户影响 | 哪个功能受影响 |
| 验证证据 | 测试命令/日志/截图 |
| 审批 | 负责人 + 用户是否接受 |

记录方式（避免并行冲突）：

- 每个任务的 `docs/rpc-bridge/notes/<task-id>.md` 必须有
  “降级记录”一节；没有降级就写“无”。
- 有降级时，另外写
  `docs/rpc-bridge/degradations/<task-id>.md`，使用上面的字段。
- T24 把所有降级汇总到 `docs/rpc-bridge/DEGRADATIONS.md`，
  并在验收结论里列出。
- 不允许把 P0 降级写成“通过”；P0 降级只能算“有条件交付”，
  必须用户确认。

---

## 1. 目标与范围

### 1.1 目标

在 loong64 上运行**原生 Electron 22.3.27**，把闭源 x86_64
`libbrowserengine.so` 放到 LATX 子进程，通过 Unix socket 暴露给
loong64 代理 `.so`，最终达到：

- 主界面/渲染/V8 原生，启动和交互明显快于 LATX 全量翻译；
- 文件列表、上传下载、同步、播放器等核心功能可用；
- 保留现有 LATX 重打包方案，不破坏它。

### 1.2 非目标

- 不重写百度网盘的业务逻辑；
- 不修改闭源库；
- 不处理 Windows/macOS 分支；
- 不在本任务中实现百度账号登录协议；
- 不承诺所有长尾功能一次完成，按 P0/P1 分级。

### 1.3 分级

| 级别 | 范围 |
| --- | --- |
| P0 | 启动到登录窗口、登录、文件列表、下载、上传、退出 |
| P1 | 同步、分享、播放器、文件对话框、托盘、设置 |
| P2 | OCR、打印、ASR、企业空间、备份、回收站等长尾 |

---

## 2. 并行策略与文件所有权

### 2.1 目录布局

实施代码放在新目录，和现有 PoC 分开：

```text
scripts/baidunetdisk-8.11.2/rpc-bridge/
  common/
    protocol.h          # T00 冻结
    values.h            # T00 冻结
    api.json            # T00 从 rpc-poc/api-spec.jsonl 规范化
  proxy/
    runtime.h           # T00 冻结
    callbacks.h         # T00 冻结
    special.h           # T00 冻结
    adapters.h          # T00 冻结
    runtime.c           # T01
    rpc_client.c        # T01
    reader.c            # T01
    values.c            # T01
    spawn.c             # T05
    lifecycle.c         # T05
    callbacks.c         # T04
    adapters.c          # T06
    export.c            # T03 生成，只读
  server/
    runtime.h           # T00 冻结
    callbacks.h         # T00 冻结
    special.h           # T00 冻结
    adapters.h          # T00 冻结
    main.c              # T02
    rpc_server.c        # T02
    library.c           # T02
    values.c            # T02
    callbacks.c         # T04
    ffi_closure.c       # T04
    adapters.c          # T06
    dispatch.c          # T03 生成，只读
  generated/
    fn_ids.h            # T03
    callbacks.h         # T03
  native-addons/
    README.md           # T07
    rebuild-uiohook.sh  # T07
    electron-panel-window/  # T07（源码/补丁）
    pc-native-util/native-util.c # T07 兼容 addon
    pc-native-util/index.js      # T07 仅降级 fallback
    repack-app-asar.sh  # T07
    test-app/           # T07 原生 Electron 加载测试
  groups/
    g1_auth.c           # G1
    g2_filelist.c       # G2
    g3_transfer.c       # G3
    g4_sync.c           # G4
    g5_media.c          # G5
    g6_desktop.c        # G6
    g7_misc.c           # G7
  tests/
    unit/               # 各任务自己的单测
    groups/             # 各功能组的 fixture/测试
    integration/        # T20
    e2e/                # T21
    perf/               # T23
    cases/              # T18 + 各任务的 rpcprobe case
    rpc_equivalence/    # T18
    mock/               # 各任务自己的 mock 库，文件名唯一
    run_all.sh          # T00
    common.sh           # T00
  tools/
    gen_api.py          # T03
    check_spec.py       # T00
    check_symbols.py    # T03
    gen_cases.py        # T18
    compare_trace.py    # T18
    rpcprobe/           # T18 共享验证工具
      rpcprobe          # CLI
      README.md
  packaging/            # T22
  build.sh              # T00
  docs/rpc-bridge/      # 接口说明、任务笔记、验收
```

### 2.2 文件所有权矩阵

| 路径/范围 | 负责人 | 说明 |
| --- | --- | --- |
| `common/*` | T00 | 冻结后只读 |
| `proxy/*.h`、`server/*.h` | T00 | 冻结后只读 |
| `proxy/runtime.c`、`rpc_client.c`、`reader.c`、`values.c` | T01 | |
| `server/main.c`、`rpc_server.c`、`library.c`、`values.c` | T02 | |
| `tools/gen_api.py`、`check_symbols.py`、`generated/*` | T03 | 生成器唯一写入者 |
| `proxy/callbacks.c`、`server/callbacks.c`、`server/ffi_closure.c` | T04 | |
| `proxy/spawn.c`、`proxy/lifecycle.c` | T05 | |
| `proxy/adapters.c`、`server/adapters.c` | T06 | FreeStr/数组/void*/inout |
| `native-addons/*`、`tests/unit/native_addons/*` | T07 | koffi/原生插件/app.asar |
| `groups/g1_auth.c` | G1 | |
| `groups/g2_filelist.c` | G2 | |
| `groups/g3_transfer.c` | G3 | |
| `groups/g4_sync.c` | G4 | |
| `groups/g5_media.c` | G5 | |
| `groups/g6_desktop.c` | G6 | |
| `groups/g7_misc.c` | G7 | |
| `tests/unit/proxy_runtime/*` | T01 | |
| `tests/unit/server_runtime/*` | T02 | |
| `tests/unit/codegen/*` | T03 | |
| `tests/unit/callbacks/*` | T04 | |
| `tests/unit/lifecycle/*` | T05 | |
| `tests/unit/adapters/*` | T06 | |
| `tests/mock/mock_server.py` | T05 | 生命周期测试用 |
| `tests/groups/gX/*` | 对应 GX | |
| `tests/coverage/*` | T17 | |
| `tests/rpc_equivalence/*` | T18 | |
| `tests/cases/T18/*` | T18 | 通用/默认 case |
| `tests/cases/<task-id>/*` | 各任务 | 自己的 case，目录唯一 |
| `tools/rpcprobe/*` | T18 | 工具主体，其他任务只读 |
| `tools/gen_cases.py`、`tools/compare_trace.py` | T18 | |
| `tests/mock/*` | 文件名前缀归属 | 每个任务用自己的 mock 文件 |
| `tests/integration/*`、`tests/e2e/*` | T20/T21 | |
| `tests/perf/*` | T23 | |
| `build.sh`、`tests/run_all.sh`、`tests/common.sh`、`tests/replay_server.py` | T00 | 冻结后只读 |
| `packaging/*` | T22 | |
| `docs/rpc-bridge/notes/<task-id>.md` | 各任务 | 每个任务一个文件 |
| `docs/rpc-bridge/degradations/TEMPLATE.md` | T00 | 降级模板 |
| `docs/rpc-bridge/degradations/<task-id>.md` | 各任务 | 有降级才创建，文件名唯一 |
| `docs/rpc-bridge/DEGRADATIONS.md` | T24 | 汇总，只有 T24 写 |

### 2.3 共享接口

T00 必须先把以下接口写成可编译的头文件：

- `common/protocol.h`：消息头、消息类型、最大消息、错误码；
- `common/values.h`：值类型、编码/解码 API；
- `proxy/runtime.h`：`be_client_call`、连接/关闭；
- `proxy/callbacks.h`：回调 token 注册/分发；
- `proxy/special.h`：特殊函数注册；
- `proxy/adapters.h`：FreeStr/字符串数组/void*/inout 适配接口；
- `server/runtime.h`：`be_server_run`、`be_lib_call`；
- `server/callbacks.h`：server 侧回调闭包；
- `server/special.h`：server 侧特殊函数注册；
- `server/adapters.h`：server 侧特殊类型适配接口。

接口冻结后，任何改动都需要：

1. 修改 `common/protocol.h` 的版本号；
2. T00 通知所有并行任务；
3. 相关任务重新编译并跑自己的测试。

### 2.4 构建与测试发现

`build.sh` 约定：

```bash
# 伪代码
proxy_srcs = proxy/*.c generated/proxy_exports.c groups/*.c
server_srcs = server/*.c generated/server_dispatch.c groups/*.c
zig cc -target loongarch64-linux-gnu -shared -fPIC $proxy_srcs ...
zig cc -target x86_64-linux-gnu.2.28 $server_srcs ...
```

- 不维护源文件列表；新增 `.c` 自动进入构建。
- `groups/*.c` 同时编进 proxy 和 server 两侧；用 `#ifdef` 或独立
  `proxy/` / `server/` 目录区分。建议 group 文件只放
  **注册特殊处理**，不直接依赖两侧私有结构。
- `tests/run_all.sh` 递归查找 `tests/**/test_*.py` 和
  `tests/**/test_*.sh`，逐个执行并汇总。
- 每个测试自己准备 mock/stage，不依赖其他任务的临时文件。

### 2.5 Subagent 规则

每个 subagent 收到任务时，必须：

1. 只读任务书 + `docs/rpc-bridge/INTERFACES.md`；
2. 只改自己任务的文件；
3. 先写/跑自己的 mock 或 fixture；
4. 完成后运行：
   ```bash
   ./build.sh
   ./tests/run_all.sh --suite <自己的 suite>
   ```
5. 写 `docs/rpc-bridge/notes/<task-id>.md`；
6. 在报告里列出：
   - 修改的文件；
   - 运行的命令和结果；
   - 未完成/阻塞项；
   - 是否需要集成方注意。

如果被依赖任务阻塞：

- 用 mock/stub 继续自己的部分；
- 不要改依赖任务的文件；
- 在笔记里记录接口假设。

### 2.6 并行冲突治理与独立验证

目标是：**每个 subagent 只改自己的文件，只构建自己的产物，
只跑自己的测试；不依赖别人的半成品也能自测。**

#### 2.6.1 构建隔离

- 每个 subagent 设置自己的任务号：
  ```bash
  export BE_TASK=T01
  ```
- `build.sh` 必须支持独立输出目录：
  ```bash
  ./build.sh --task T01 --out build/T01
  ./build.sh --group g1 --out build/G1
  ./build.sh --runtime-only --out build/T02
  ./build.sh --codegen-only --out build/T03
  ```
- **禁止所有 subagent 共用 `build/`**；集成用
  `build/integration/`，T20 用自己的 staging 目录。
- `--task Txx` 只编译该任务需要的源文件；`--group gX` 只编译
  运行时 + generated + `groups/gX_*.c`，不编译其他组。
- T03 生成文件必须**原子写**（写临时文件 + rename）并加锁；
  其他任务不运行生成器。
- 如果构建失败是因为别人未完成的文件，说明用了错误的构建模式；
  改用 `--runtime-only` / `--codegen-only` / `--group`，不要改别人的文件。

#### 2.6.2 测试隔离

- 每个 subagent 只跑自己的 suite：
  ```bash
  ./tests/run_all.sh --suite proxy_runtime
  ./tests/run_all.sh --suite g1_auth
  ```
- `--all` **只允许 T24** 使用；普通 subagent 不用 `--all`。
- 测试必须使用唯一临时目录和 socket：
  ```bash
  TMP=$(mktemp -d "${TMPDIR:-/tmp}/be-${BE_TASK:-x}-XXXXXX")
  export HOME="$TMP/home"
  export XDG_RUNTIME_DIR="$TMP/run"
  export BE_TEST_SOCK="$TMP/be.sock"
  trap 'rm -rf "$TMP"' EXIT
  ```
- **禁止固定路径**如 `/tmp/be-proxy.sock`、`/tmp/be-poc.sock`；
  多个 subagent 同时跑会互相抢 socket。
- 测试只能 kill 自己启动的 PID；**禁止 `pkill -f`、`killall`**
  之类的宽匹配，避免误杀别人的 server/Electron。
- mock/replay 文件按任务命名：
  `tests/mock/mock_<taskid>_*.c`、
  `tests/groups/gX/...`；不共享可写 fixture。
- `tests/run_all.sh --suite` 只发现该 suite 目录下的
  `test_*.py|sh`，不跑其他组。

#### 2.6.3 运行时隔离

- 不修改 `/opt/baidunetdisk`、不覆盖已安装应用；所有集成测试
  使用 `build/T20/stage` 或临时目录。
- 不写真实 `$HOME`/`~/.config`；统一用临时 `HOME`。
- 真实 `libbrowserengine-x86_64.so` 只读；测试用副本或只读挂载。
- 每个测试启动的 `be-server` 使用自己的 socket、自己的 `HOME`；
  退出时清理，不留孤儿进程。
- 不共享长期运行的 server；T20/T21 之外不要启动 GUI 应用。

#### 2.6.4 GUI/显示隔离

- unit/groups 测试默认不启动 Electron/X11。
- 需要窗口的测试统一走 T20/T21，并加显示锁：
  ```bash
  flock "${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock" \
    tests/integration/run_native.sh --stage build/T20/stage
  ```
  没有 `flock` 时用 `mkdir` 锁目录。
- 没有桌面环境时用 `xvfb-run -a`；不要假设 `DISPLAY=:0` 一定可用。
- GUI 测试串行执行，避免窗口焦点、XID、输入 hook 互相干扰。

#### 2.6.5 VCS 和共享文件

两种模式，二选一：

1. **单 worktree 模式**（默认）：
   - subagent **不要执行** `git commit`、`git checkout`、`git reset`、
     `git clean`、切分支；统一由主代理处理。
2. **多 worktree 模式**（并行任务推荐）：
   - 主代理创建 worktree 和 `task/Txx` 分支；
   - subagent 只允许在自己的 `task/Txx` 分支上
     `git add`/`git commit`；
   - **禁止** merge 到 main、checkout/reset 其他分支、删除 worktree；
   - 主代理负责合并、验收、删除 worktree。

公共规则：

- 只改自己任务的文件；共享 headers/build/test runner 只读。
- 接口需要变更时，找 T00/T03 改并通知；不要自己改共享 header。
- 生成文件只由 T03 写；其他任务只读。
- 每个任务的 notes/degradations 文件唯一，T24 只汇总。

#### 2.6.6 独立验证矩阵

| 任务 | 独立构建 | 独立测试 | 不依赖 |
| --- | --- | --- | --- |
| T00 | `./build.sh --check` | `--suite interface` | 无 |
| T01 | `--runtime-only --out build/T01` | `--suite proxy_runtime` | fake server |
| T02 | `--runtime-only --out build/T02` | `--suite server_runtime` | mock lib |
| T03 | `--codegen-only --out build/T03` | `--suite codegen` | api.json |
| T04 | `--task T04 --out build/T04` | `--suite callbacks` | mock cb lib |
| T05 | `--task T05 --out build/T05` | `--suite lifecycle` | mock server |
| T06 | `--task T06 --out build/T06` | `--suite adapters` | mock adapters |
| T07 | `native-addons/build.sh --out native-addons/build` | `--suite native_addons` | 不依赖 bridge |
| T10 | `--group g1 --out build/G1` | `--suite g1_auth` | replay server |
| T11 | `--group g2 --out build/G2` | `--suite g2_filelist` | replay server |
| T12 | `--group g3 --out build/G3` | `--suite g3_transfer` | replay server |
| T13 | `--group g4 --out build/G4` | `--suite g4_sync` | replay server |
| T14 | `--group g5 --out build/G5` | `--suite g5_media` | replay server |
| T15 | `--group g6 --out build/G6` | `--suite g6_desktop` | replay server |
| T16 | `--group g7 --out build/G7` | `--suite g7_misc` | replay server |
| T17 | 无 | `--suite coverage` | `common/api.json` |
| T18 | `--task T18 --out build/T18` | `--suite rpc_equivalence` | 生成器 + mock ABI 库 |
| T20 | `--full --out build/T20` | `integration`（GUI 锁） | T01～T07/T10 |
| T21 | 复用 T20 stage | `e2e`（GUI 锁） | T20 + P0 组 |
| T22 | 复用 T20 stage | `packaging` | T20/T21 |
| T23 | 复用 T20 stage | `perf` | T20 |
| T24 | 复用全部 | `--all` + integration | 全部 |

#### 2.6.7 Subagent 启动检查

每个 subagent 开始前确认：

- [ ] 已读任务书和 `INTERFACES.md`；
- [ ] 设置 `BE_TASK=Txx`；
- [ ] 构建输出到 `build/<task>`，不共用 `build/`；
- [ ] 测试只用 `--suite <自己的 suite>`；
- [ ] 临时目录/socket 唯一，退出清理；
- [ ] 单 worktree 模式：没有 `git commit/checkout/reset`；
- [ ] 多 worktree 模式：只在 `task/Txx` 分支 commit，不 merge/
      checkout 别人、不删除 worktree；
- [ ] 没有改别人的文件；
- [ ] 有降级就写 `degradations/<task-id>.md`。

### 2.7 共享 RPC 验证工具 rpcprobe

**结论：要做一个，并且只做一个，由 T18 维护，其他 subagent 复用。**

不要让每个 subagent 自己写一套“直连 vs RPC”脚本，否则：

- 比较标准不统一；
- 临时目录/socket 互相冲突；
- 每个组重复实现类型归一化；
- 失败信息无法比较。

#### 2.7.1 所有权

| 路径 | 负责人 | 规则 |
| --- | --- | --- |
| `tools/rpcprobe/*` | T18 | 其他任务只读，不改工具 |
| `tests/cases/T18/*` | T18 | 默认/通用 case |
| `tests/cases/<task-id>/*` | 各任务 | 自己加 case，不共享写 |
| `tests/rpc_equivalence/*` | T18 | 工具集成测试 |
| `tests/mock/mock_abi.c` | T18 | 共享 mock 库 |

其他 subagent 只做两件事：

1. 在 `tests/cases/<自己的任务号>/` 加 case；
2. 调 `rpcprobe` 并检查退出码/JSON。

#### 2.7.2 CLI 约定

```bash
# 单函数单 case
tools/rpcprobe/rpcprobe check \
  --fn browser_engine_get_param_by_id \
  --case tests/cases/T11/get_param_0.json \
  --lib mock \
  --out build/T11/rpcprobe

# 跑自己目录下所有 case
tools/rpcprobe/rpcprobe suite \
  --cases tests/cases/T11 \
  --lib mock \
  --out build/T11/rpcprobe

# 输出三层 trace
tools/rpcprobe/rpcprobe trace \
  --fn browser_engine_fetch_file_list \
  --case tests/cases/T11/fetch_1.json \
  --out build/T11/trace

# 工具自检
tools/rpcprobe/rpcprobe selftest
```

退出码：

```text
0 = 一致
1 = 发现不一致（输出 diff/最小 repro）
2 = 工具/环境错误
```

#### 2.7.3 工具必须保证

- 自动使用唯一临时目录、唯一 socket、临时 HOME；
- 自动启动/清理自己的 x86 server；
- 不启动 Electron，不需要 DISPLAY；
- 不写 `/opt/baidunetdisk`、不写真实 HOME；
- 支持 `--lib mock` 和 `--lib real`；
- 输出 JSON，便于 CI 和其他脚本读取；
- 失败时给出：函数、case、期望、实际、差异字段。

#### 2.7.4 验证工具本身

T18 必须做负向自检：

- 故意改坏一个 wrapper/编码；
- `rpcprobe` 必须失败；
- 恢复后必须通过。

否则无法证明“工具不是永远返回 ok”。

#### 2.7.5 其他任务怎么用

- T10～T16：对自己组的关键函数加 `tests/cases/<task-id>/`，
  在组测试里调用 `rpcprobe check/suite`；
- T17：覆盖矩阵的“测试用例”列引用 `rpcprobe` case；
- T20/T21：真实库/真实应用阶段复用同一套 case 和 trace 格式；
- T24：跑 `rpcprobe selftest` + 全量 `rpc_equivalence`。

### 2.8 Worktree 策略（推荐用于并行任务）

**结论：可以，而且推荐；但要按“波次”建 worktree，不要让 22 个任务
都从 main 各自拉分支。**

#### 2.8.1 为什么有用

- 每个 subagent 有独立工作目录、独立 `build/`，不会互相覆盖；
- 失败/半成品可以直接丢弃整个 worktree；
- 每个分支可以独立跑自己的 suite；
- 主代理按波次合并，控制集成风险。

#### 2.8.2 按波次建，不要一次全建

推荐 base 和分支：

```text
main
 └─ rpc-base-w0        # T00 完成，接口冻结
     ├─ task/T01       # T01
     ├─ task/T02       # T02
     └─ task/T03       # T03
         ↓ merge
     rpc-base-w1
     ├─ task/T04
     ├─ task/T05
     ├─ task/T06
     ├─ task/T07
     └─ ...
         ↓ merge
     rpc-base-w2
     ├─ task/T18        # 依赖 T04/T06
     └─ ...
         ↓ merge
     rpc-base-w3
     ├─ task/G1 ... G7
     └─ ...
         ↓ merge
     rpc-base-w4
     ├─ task/T17        # 依赖所有 group
     └─ integration/rpc # T20/T21/T22/T23/T24
```

命令示例：

```bash
# 主代理创建
git tag rpc-base-w0
git worktree add ../be-T01 -b task/T01 rpc-base-w0
git worktree add ../be-T02 -b task/T02 rpc-base-w0
git worktree add ../be-T03 -b task/T03 rpc-base-w0

# subagent 在自己的 worktree 里
cd ../be-T01
export BE_TASK=T01
./build.sh --task T01 --out build/T01
./tests/run_all.sh --suite proxy_runtime
git add ... && git commit -m "T01: ..."

# 主代理合并、打新 base
git checkout main
git merge --no-ff task/T01
git merge --no-ff task/T02
git merge --no-ff task/T03
git tag rpc-base-w1
```

#### 2.8.3 合并顺序

1. **T00** 先合，冻结接口。
2. **T01/T02/T03** 合入，跑 G1。
3. **T04/T05/T06/T07** 合入，跑 G2。
4. **T18** 合入，跑 RPC 一致性。
5. **G1～G7** 合入，跑各组 suite。
6. **T17** 合入，跑覆盖矩阵。
7. **T20/T21/T22/T23/T24** 在 `integration/rpc` worktree 做。

每合入一批，必须跑对应 gate；gate 不过不继续。

#### 2.8.4 生成文件和共享 header

- `generated/*` 只在 T03 分支/main 生成；feature 分支不提交生成文件。
- 合并 T03 后，在 main 重新运行生成器，确认无 diff。
- `common/*`、`*/runtime.h` 等共享 header 只在 T00/T03 分支改；
  其他分支只读。
- 如果 feature 分支需要接口变更：停止，找 T00/T03 改，合并新
  base 后再继续。

#### 2.8.5 Worktree 清理

- 只有分支**已合并 + 自己的 suite 通过**后，主代理才删除 worktree：
  ```bash
  git worktree remove ../be-T01
  git branch -d task/T01     # 或保留到 T24 验收后
  ```
- 删除前确认：
  - 没有未提交改动；
  - `build/` 已清理或不需要保留；
  - notes/degradations 已提交；
  - 测试日志已保存到 `build/` 或 notes。
- **subagent 不要自己删除 worktree**；由主代理统一做。
- 分支建议保留到 T24 验收后再删，便于追溯。

#### 2.8.6 注意事项

- Worktree 不隔离运行时资源：socket、HOME、DISPLAY、`/opt` 仍然
  要用 2.6 的临时目录/锁规则。
- Worktree 不减少文件级冲突：同一文件仍然只能一个 owner。
- 不要同时开 22 个 worktree；按波次，最多 7～8 个。
- Electron/AppImage/asar 等大文件放在共享缓存，不要每个 worktree
  复制一份。
- `build/` 必须 gitignore；删除 worktree 前清理，避免磁盘爆。
- 子代理只提交自己的 `task/Txx` 分支，不 merge、不 checkout 别人、
  不删除 worktree。

#### 2.8.7 推荐结论

- **核心任务 T00～T06**：可以用 worktree，但必须按 w0/w1/w2 base
  顺序，不要从同一个 main 乱拉。
- **独立功能组 G1～G7**：最适合 worktree，文件互不重叠。
- **T07/T18**：适合 worktree。
- **T20/T24**：单独 `integration/rpc` worktree，合并所有分支后再跑。
- **不要**让每个 subagent 自己 merge 到 main；主代理统一合并。

### 2.9 安装路径策略：代码不写死 `/opt/baidunetdisk`

**规则：C/Zig/JS 代码里禁止硬编码 `/opt/baidunetdisk`。**
打包脚本可以默认安装到 `/opt/baidunetdisk`，但运行时代码必须从
自己的位置推导，支持任意安装目录。

#### 2.9.1 路径发现

| 组件 | 如何找路径 |
| --- | --- |
| loong64 代理 `.so` | `dladdr` 找到自身路径，`dirname` 得到 `APP_DIR` |
| Electron JS | `app.getPath('exe')` 的目录，或 `process.resourcesPath` 的父目录 |
| x86 server | `APP_DIR/be-server`；可用 `BE_SERVER_PATH` 覆盖 |
| 真实库 | `APP_DIR/libbrowserengine-x86_64.so`；可用 `BE_LIB_PATH` 覆盖 |
| x86 媒体库 | `APP_DIR/x86_64/`；可用 `BE_X86_LIB_DIR` 覆盖 |
| socket | `$XDG_RUNTIME_DIR` 或 `BE_SOCKET_DIR`，不要放安装目录 |

#### 2.9.2 环境变量覆盖（测试/特殊安装）

```text
BE_APP_DIR        应用根目录
BE_SERVER_PATH    be-server 完整路径
BE_LIB_PATH       真实 x86 库完整路径
BE_X86_LIB_DIR    x86 媒体库目录
BE_SOCKET_DIR     socket 目录
BE_CLIENT_CMDLINE 客户端 cmdline（已有）
```

优先级：

```text
显式环境变量 > dladdr/dirname 推导 > 当前工作目录（仅测试）
```

#### 2.9.3 RPATH

- proxy/server 使用 `$ORIGIN`、`$ORIGIN/x86_64`，不要写死
  `/opt/baidunetdisk`。
- 如果打包到其他 prefix，RPATH 仍然有效。
- `LD_LIBRARY_PATH` 由代码/测试动态拼：
  `$BE_APP_DIR/x86_64:$BE_APP_DIR`。

#### 2.9.4 打包

- 打包脚本使用变量：
  ```bash
  APP_DIR=${APP_DIR:-/opt/baidunetdisk}
  ```
- `/opt/baidunetdisk` 只是默认值，代码不依赖。
- 测试必须用临时 staging：
  ```bash
  export BE_APP_DIR="$STAGE/opt/baidunetdisk"
  ```
- 文档命令统一写 `$APP_DIR` 或 `<APP_DIR>`，不要出现硬编码路径。


---

## 3. 里程碑与并行波次

| 波次 | 任务 | 并行 | 出口条件 |
| --- | --- | --- | --- |
| Wave 0 | T00 | 否 | 接口/构建/规范冻结；`check_spec` 通过 |
| Wave 1 | T01、T02、T03 | 是 | proxy/server 运行时单测通过；codegen 能生成全量符号 |
| Wave 2 | T04、T05、T06、T07（T04/T06 等 T01～T03） | 部分 | 回调、生命周期、特殊类型、原生插件测试通过 |
| Wave 3 | T10～T16 并行；T17/T18 在依赖完成后 | 部分 | 功能组测试通过；覆盖矩阵完整；RPC 一致性 385/385 |
| Wave 4 | T20、T21 | 部分 | 原生窗口出现；P0 功能矩阵通过 |
| Wave 5 | T22、T23、T24 | 部分 | 可安装 deb；性能/回归报告；最终验收 |

### 3.1 质量门

| 门 | 位置 | 必须满足 |
| --- | --- | --- |
| G0 | T00 后 | 385 函数、143 proto（core + video）、无重复/冲突 ID；头文件可编译 |
| G1 | T01/T02/T03 后 | 单测通过；符号表覆盖全部函数 |
| G2 | T04/T05/T06/T07 后 | 回调往返、进程生命周期、FreeStr/数组、原生插件加载通过 |
| G3 | T10～T18 后 | 各组 P0 测试通过；385 函数覆盖完整；RPC 一致性 385/385；无未解决 codegen bug |
| G4 | T20 后 | 原生主窗口出现；无 koffi 绑定错误 |
| G5 | T21 后 | P0 功能矩阵通过；P1 有记录 |
| G6 | T22/T23 后 | deb 可安装；性能达标；旧 LATX 方案不受影响 |

### 3.2 Subagent 分配

| Subagent | 任务 | 备注 |
| --- | --- | --- |
| A0 | T00 | 串行，接口冻结 |
| A1 | T01 | proxy 运行时 |
| A2 | T02 | server 运行时 |
| A3 | T03 | 代码生成 |
| A4 | T04 | 回调桥接 |
| A5 | T05 | 进程生命周期 |
| A6 | T06 | 特殊类型适配 |
| A7 | T07 | 原生 Node 插件与 app.asar |
| A8 | T18 | RPC 参数/返回值一致性 |
| G1 | T10 | 认证/初始化/配置 |
| G2 | T11 | 文件列表/搜索/历史 |
| G3 | T12 | 上传/下载/任务 |
| G4 | T13 | 同步/备份/分享 |
| G5 | T14 | 媒体/播放器 |
| G6 | T15 | 桌面集成 |
| G7 | T16 | 其他/长尾 |
| Lead | T17、T24 | 覆盖矩阵/最终验收 |
| I1 | T20、T21 | 集成/E2E |
| I2 | T22、T23 | 打包/性能 |

最大并行度在 Wave 3：G1～G7 七个功能组同时开发。它们只写
`groups/gX.c` 和 `tests/groups/gX/`，共享代码由 T00～T07 冻结。

### 3.3 冲突检查清单

- [ ] 任务之间没有共享可写文件；
- [ ] `generated/*` 只有 T03 写；
- [ ] `common/*`、`*/runtime.h`、`*/callbacks.h`、`*/special.h`、
      `*/adapters.h` 只有 T00 写；
- [ ] `build.sh`/`tests/run_all.sh`/`tests/replay_server.py` 只有 T00 写；
- [ ] `native-addons/*` 只有 T07 写；`tests/coverage/*` 只有 T17 写；
- [ ] `tools/rpcprobe/*` 只有 T18 写；其他任务只写自己的
      `tests/cases/<task-id>/`；`tests/cases/T18/*` 只有 T18 写；
- [ ] `tests/cases/<task-id>/*` 目录按任务唯一，不共享可写 case；
- [ ] 每个任务新增的 `.c` 通过通配自动进入构建；
- [ ] 每个任务新增的测试通过通配自动被发现；
- [ ] 功能组通过构造函数注册特殊处理，不修改中央注册表；
- [ ] 每个任务的笔记文件 `notes/<task-id>.md` 唯一；
- [ ] 每个任务的降级文件 `degradations/<task-id>.md` 唯一；
- [ ] `DEGRADATIONS.md` 只有 T24 写，其他任务只写自己的降级文件。

---

## 4. 任务详情

### Wave 0：基础与接口

- [x] **T00 规范化 API、冻结接口、搭建构建/测试骨架**
  - **负责人**：A0（串行，其他任务等待）
  - **依赖**：无
  - **写入文件**：
    - `common/protocol.h`、`common/values.h`、`common/api.json`
    - `proxy/runtime.h`、`proxy/callbacks.h`、`proxy/special.h`、
      `proxy/adapters.h`
    - `server/runtime.h`、`server/callbacks.h`、`server/special.h`、
      `server/adapters.h`
    - `build.sh`、`tests/run_all.sh`、`tests/common.sh`、
      `tests/replay_server.py`
    - `tools/check_spec.py`
    - `tests/unit/interface/*`
    - `docs/rpc-bridge/INTERFACES.md`
    - `docs/rpc-bridge/degradations/TEMPLATE.md`
    - 目录骨架与占位 README
  - **步骤**：
    1. 创建 `scripts/baidunetdisk-8.11.2/rpc-bridge/` 目录树。
    2. 生成**完整** `common/api.json`，不能只用 core 的 351 条：
       - 合并 `core/main.js`、`core/renderer.js`、
         `video_player/main.js` 三处的 koffi `.func`/`.proto`；
         优先用 mock koffi 启动 video_player 进程抓取（例如用
         `--video-path=<本地文件>` 触发播放器），不能启动时用解析
         bundle 的方式补齐，不能手写；
       - 预计 **385 个函数**（core 351 + video-only 34）、
         **143 个 proto**；
       - 同名函数如果签名不一致，必须失败并人工确认，不能
         随便覆盖；如果确实不一致，代理不能只导出一个 C 符号，
         需要按进程加载不同代理（core/video）或改 JS 层 shim，
         这个决策必须在 T00 记录并暂停后续任务；
       - 为每个函数分配稳定 `fn_id`（如 FNV-1a，冲突时加后缀），
         为每个 proto 分配 `proto_id`；
       - 保留 `name/ret/args/inout/callback/disposable` 元数据；
       - 记录 `browser_engine_get_version()` 和 app 版本 8.11.2；
         版本不匹配时日志警告，不直接崩溃。
    3. 写 `common/protocol.h`：
       - 消息类型 `REQUEST/RESPONSE/CALLBACK/CALLBACK_RESULT/ERROR`；
       - 固定消息头（magic/version/type/flags/request_id/fn_id/payload_len）；
       - **传输统一用 `SOCK_STREAM` + 长度前缀**（跨平台、好调试）；
       - 最大消息 16 MiB；错误码。
    4. 写 `common/values.h`：值类型、字符串/标量/inout 编码解码声明；
       明确覆盖 `bool`、`float`、`double`、`uint64`，以及
       `FreeStr`/字符串数组/`void*` 的边界。
    5. 写所有公共运行时头文件：只声明接口，不写实现。
       明确 server 侧调用链：
       `be_lib_call`（T02）→ 特殊处理 → `be_dispatch_generated`
       （T03 生成）→ 真实函数。
    6. 写 `build.sh`：
       - 用 `zig cc` 分别生成 loong64 proxy 和 x86_64 server；
       - server 必须**动态链接**（禁止 `-static`），因为静态 glibc
         与真实库混用会导致 `global_init` 崩溃；
       - RPATH 只用 `$ORIGIN`/`$ORIGIN/x86_64`，禁止写死
         `/opt/baidunetdisk`；
       - 用通配收集源码；
       - 定义 `-DBE_PROXY` / `-DBE_SERVER`，供 `groups/*.c` 区分两侧；
       - 支持模式：
         - `--check`：只检查源码/头文件；
         - `--runtime-only`：只编译 proxy/server 运行时和
           `common/*`，不链接 `generated/*`/`groups/*`，供 T01/T02 自测；
         - `--codegen-only`：只对生成代码做语法/符号检查，供 T03 自测；
         - `--task Txx`：只编译该任务需要的源文件，供 T04/T05/T06；
         - `--group gX`：运行时 + generated + 只编译
           `groups/gX_*.c`，供 G1～G7 独立自测；
         - `--full`：全量链接，供 T20/T24；
         - `--out <dir>`：输出目录；subagent 必须用
           `build/<task-id>`，集成用 `build/integration`。
       - 失败即退出；打印产物；不允许 subagent 共用默认 `build/`。
    7. 写 `tests/run_all.sh`：递归发现测试、超时、汇总；
       支持 `--suite <name>`。`--all` **只允许 T24** 使用；
       integration/e2e/perf 需要显式 `--suite`、`DISPLAY` 和
       GUI 锁，避免 CI/无桌面环境误跑。
    8. 写 `tests/replay_server.py`：按 `fn_id` 返回 fixture 的
       fake server，并支持按 fixture 发送 CALLBACK，供 T10～T16
       在没有真实登录时自测。
    9. 写 `docs/rpc-bridge/INTERFACES.md`：
       - 所有权矩阵、协议、值编码、回调 token、特殊处理注册方式；
       - subagent 规则。
   10. 写 `docs/rpc-bridge/degradations/TEMPLATE.md`，包含 0.4 的
       字段；每个任务复制它填写自己的降级。
  - **验证**：
    ```bash
    python3 tools/check_spec.py
    # 期望：385 funcs, 143 protos（core 351 + video 34；proto 含 video-only）
    # 0 duplicate fn_id/proto_id，同名函数签名无冲突
    bash -n build.sh
    bash -n tests/run_all.sh
    ./build.sh --check
    ./tests/run_all.sh --suite interface
    file build/be-server 2>/dev/null | grep 'dynamically linked' || true
    ```
    另外用 `zig cc -fsyntax-only` 编译一个包含所有公共头文件的
    `tests/unit/interface/test_headers.c`（T00 自己的测试）。
  - **验收**：其他任务可以只依赖头文件开始编码；`api.json` 和
    `api-spec.jsonl` 的条目数量一致。

### Wave 1：运行时与代码生成

- [x] **T01 实现 proxy 运行时（连接、请求/响应、reader thread）**
  - **负责人**：A1
  - **依赖**：T00
  - **写入文件**：
    - `proxy/runtime.c`、`proxy/rpc_client.c`、`proxy/reader.c`、
      `proxy/values.c`
    - `tests/unit/proxy_runtime/*`
  - **步骤**：
    1. 实现 Unix socket 连接/重连，socket 路径来自环境变量/参数。
    2. 实现带长度前缀的消息读写；写侧加互斥锁。
    3. 实现 request_id 分配、pending 表、条件变量等待、超时。
    4. 实现 reader thread：
       - 分发 RESPONSE 到等待者；
       - 分发 CALLBACK 到回调模块；
       - 处理 ERROR/断线。
    5. 实现 `be_client_call` 通用入口（参数值数组 + 返回值/inout）。
    6. 提供 `BE_TRACE` wire trace 钩子（供 T18 使用），输出
       代理编码/解码后的值；T18 只读 trace。
    7. 用 Python fake server 写单测：正常、延迟、断线、超时、
       并发 8 线程 1000 次。
  - **验证**：
    ```bash
    ./build.sh --runtime-only
    ./tests/run_all.sh --suite proxy_runtime
    ```
    期望：全部通过；无 fd 泄漏；超时/重连生效。
  - **验收**：不依赖真实库；fake server 能模拟 RESPONSE/CALLBACK。

- [x] **T02 实现 server 运行时（加载库、socket、调用、退出）**
  - **负责人**：A2
  - **依赖**：T00
  - **写入文件**：
    - `server/main.c`、`server/rpc_server.c`、`server/library.c`、
      `server/values.c`
    - `tests/unit/server_runtime/*`
    - `tests/mock/mock_lib.c`（T02 专用）
  - **步骤**：
    1. `dlopen` 真实库/ mock 库：
       - 默认加载 `APP_DIR/libbrowserengine-x86_64.so`
         （真实库，已改名），`APP_DIR` 由 server 自身路径推导，
         **不能加载 `libbrowserengine.so`**（那是 loong64 代理，
         会递归）；
       - 路径可由 `BE_LIB_PATH`/参数覆盖，便于 mock 测试；
       - 解析 `global_init`、`get_version`、`get_param_by_id`；
         dlsym 失败要记录并返回错误，不能空指针调用。
    2. 启动时自动 `global_init`：
       - 代理在客户端进程读取 `/proc/self/cmdline`，拼成
         `exe|arg...`，通过 `BE_CLIENT_CMDLINE` 传给 server；
       - server 优先用这个值，没有时才用自己的 cmdline；
       - 回调先接空实现/转发钩子；记录返回值。
    3. 预留 `global_init` 重复调用/幂等处理：客户端之后真正调用
       时，server 要能返回成功或按库行为处理。
    4. socket bind/listen/accept；单客户端顺序处理。
    5. 解码请求；调用 `be_lib_call`（先用 mock 表）；
       编码响应/inout/错误。
    6. 处理 EOF/SIGTERM；资源释放。
    7. GTK/GLib 事件循环：`global_init` 后检查是否需要在独立线程
       运行 `g_main_loop`；至少用 `choose_win_local_files` 和
       媒体回调验证，否则文件对话框/播放器事件可能不处理。
    8. 数据库/加密初始化：在 server 里调用 `set_config` 并触发
       登录态/缓存数据库，观察是否出现 SQLCipher/OpenSSL
       `RAND_bytes` 错误；如果出现，先解决环境/provider 问题，
       再进入 T20。PoC 的独立进程曾出现过该错误，不能忽略。
    9. mock 库提供 `mock_add`、`mock_echo`、
       `mock_trigger_callback`；Python 客户端测试。
    10. 构建检查：
        - server 必须是**动态链接** x86_64；用 `file`/`readelf`
          检查，静态 glibc 会在 `global_init` 崩溃；
        - 真实库测试需要
          `LD_LIBRARY_PATH=$APP_DIR/x86_64:$APP_DIR`
          或正确 `RPATH` 才能找到 gtkmm/媒体库。
    11. 提供 `BE_TRACE` C 层 trace 钩子（供 T18 使用）：记录
        实际传给库的函数名、参数、返回值、inout、回调；
        T18 只读 trace，不修改 server 文件。
  - **验证**：
    ```bash
    ./build.sh --runtime-only
    ./tests/run_all.sh --suite server_runtime
    file build/be-server | grep 'dynamically linked'
    ```
    期望：mock 调用正确；真实库 `get_param` 返回路径；
    server 退出后 socket 清理；动态链接检查通过。
  - **验收**：server 能被 LATX 运行；不依赖 Electron。

- [x] **T03 实现代码生成器（全量 proxy 导出 + server dispatch）**
  - **负责人**：A3
  - **依赖**：T00；T01/T02 的公共头文件
  - **写入文件**：
    - `tools/gen_api.py`、`tools/check_symbols.py`
    - `generated/fn_ids.h`、`generated/callbacks.h`
    - `generated/proxy_exports.c`、`generated/server_dispatch.c`
    - `tests/unit/codegen/*`
  - **步骤**：
    1. 读取 `common/api.json`，校验类型映射：
       - `string`/`int32`/`uint32`/`int64`/`uint64`/`bool`/
         `float`/`double`；
       - `inout` 标量指针；
       - 回调指针；
       - `pointer("str")` 字符串数组；
       - `void*`；
       - `FreeStr` 和普通 string 返回。
    2. **先输出** `fn_ids.h` 和 `callbacks.h`，让 T04/T06 可以并行。
    3. 生成 proxy 导出：
       - 每个函数一个精确 C 签名；
       - 参数编码、`be_client_call`、返回值/inout 解码；
       - `FreeStr`、字符串数组、`void*` 走 T06 的适配接口；
       - 未实现/未知函数返回 `BROWSER_ERROR` 类错误码，不能返回
         野指针或崩溃。
    4. 生成 server dispatch（`be_dispatch_generated`）：
       - `switch(fn_id)` 或 libffi 表；
       - 每个函数用正确函数指针类型调用；
       - 回调参数走 T04 的 closure 接口；
       - 特殊函数走 T06/功能组的 `be_register_special` 钩子；
       - 在 `BE_TRACE` 编译开关下调用 T02 的 trace 钩子，记录实际
         C 参数/返回值（供 T18 使用）；
       - `dlsym` 缺失时该函数返回错误，不要阻止 server 启动
         （核心函数如 `global_init`/`get_param` 除外）。
    5. 生成 `check_symbols.py`：核对 385 个 `.func` 名字
       （core 351 + video 34）和 421 个导出符号；同时检查生成
       代码里的 `fn_id` 唯一。
    6. 保证生成结果可重复（排序、无时间戳）；生成时**原子写**
       （临时文件 + rename）并加 `flock`，避免其他 subagent
       编译到半个文件。
  - **验证**：
    ```bash
    python3 tools/gen_api.py --check
    ./build.sh --codegen-only
    python3 tools/check_symbols.py
    ```
    期望：生成文件可语法编译；符号表覆盖至少 385，建议 421；
    生成结果可重复。全量 `nm` 检查放到 T20。
  - **验收**：koffi 能绑定全部函数；生成器不依赖运行中的 Electron。

### Wave 2：回调、生命周期、特殊类型、原生插件

- [x] **T04 实现回调桥接（token、libffi/trampoline、线程）**
  - **负责人**：A4
  - **依赖**：T01、T02、T03（至少 `callbacks.h`）
  - **写入文件**：
    - `proxy/callbacks.c`、`server/callbacks.c`、
      `server/ffi_closure.c`
    - `tests/unit/callbacks/*`
    - `tests/mock/mock_cb_lib.c`
  - **步骤**：
    1. proxy 侧 token 表：注册/注销、token→函数指针+proto。
    2. server 侧 libffi closure（vendor x86_64 头文件）或生成的
       静态 trampoline；每个 token 一个闭包。用 libffi 时链接
       LATX root 的 x86 库：
       `-L/usr/gnemul/lat-x86_64/usr/lib/x86_64-linux-gnu -lffi`，
       不要把 host 的 loong64 libffi 链进去。
    3. 回调消息编码/解码；reader thread 调用 koffi 函数指针。
       - 先测“直接在 reader thread 调用”是否被 Electron 接受；
       - 如果 JS 回调要求主线程，增加主线程队列（`uv_async`/
         eventfd + 主循环钩子），把回调排队后再调用。
    4. 唯一返回 string 的 `browserEnginePlayerBufCallback`：
       实现 `CALLBACK_RESULT` 同步返回。
    5. 设计重入策略：
       - 扫描 app 代码，找出“回调里同步调用 `browser_engine_*`”
         的路径；
       - server 支持嵌套请求：回调线程在等待回调结果时，能继续
         读取并执行嵌套请求；或者明确返回“忙”并让 JS 异步重试；
       - 如果库不支持重入，必须在代理层检测并给出可预期错误，
         不能死锁。
    6. 测试：
       - 主线程回调；
       - 工作线程回调；
       - 10k 次高频回调；
       - 回调内再调用一次库函数（重入）；
       - 回调 string 返回值；
       - 回调线程与请求线程并发写 socket。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite callbacks
    ```
    期望：无死锁；返回值正确；10k 次无泄漏/崩溃。
  - **验收**：至少覆盖 3 种代表 proto（简单、多参数、string 返回）。

- [x] **T05 实现进程生命周期（启动 server、socket、退出清理）**
  - **负责人**：A5
  - **依赖**：T01
  - **写入文件**：
    - `proxy/spawn.c`、`proxy/lifecycle.c`
    - `tests/unit/lifecycle/*`
    - `tests/mock/mock_server.py`
  - **步骤**：
    1. 代理用 `dladdr` 找到自己的路径，推出同目录的
       `be-server` 和 `libbrowserengine-x86_64.so`；生成每个进程
       唯一的 socket 路径：
       `$XDG_RUNTIME_DIR/baidunetdisk-be-<pid>-<rand>.sock`
       （注意 `sun_path` 108 字节限制）；`XDG_RUNTIME_DIR` 不存在时
       回退到安全临时目录。
    2. `fork/exec` `be-server`；传递 socket、`DISPLAY`、`XAUTHORITY`、
       `HOME`、`XDG_*`、`LANG`、`DBUS_SESSION_BUS_ADDRESS`、
       `LD_LIBRARY_PATH=<dir>/x86_64:<dir>`，以及从客户端
       `/proc/self/cmdline` 拼出的 `BE_CLIENT_CMDLINE`；其余必要
       环境继承，关闭无关 fd。
    3. socket 权限 0600；server 用 `SO_PEERCRED` 校验 uid；
       拒绝其他用户连接。
    4. server 设置 `PR_SET_PDEATHSIG`；客户端 EOF 时退出。
    5. 连接重试、stale socket 清理、崩溃重连；server 崩溃后
       代理不能无限阻塞，必须返回错误并允许重启。
    6. 测试：多客户端各一个 server；kill 客户端；server 退出；
       重启后新 server；错误 uid 连接被拒绝；stale socket 恢复。
       T02 未完成时用 `tests/mock/mock_server.py` 代替真实 server。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite lifecycle
    ```
    期望：`pgrep` 中 server 数量与客户端一致；无孤儿进程。
  - **验收**：在 `--no-sandbox` 的 Electron renderer 环境可用
    （现有 desktop 启动参数已带 `--no-sandbox`）。

- [x] **T06 实现特殊类型适配（FreeStr、字符串数组、void*、inout）**
  - **负责人**：A6
  - **依赖**：T01、T02、T03
  - **写入文件**：
    - `proxy/adapters.c`、`server/adapters.c`
    - `tests/unit/adapters/*`
    - `tests/mock/mock_adapters.c`
  - **步骤**：
    1. `FreeStr`：server 返回字节；proxy 用客户端 `malloc` 分配并
       返回；测试 free 路径；覆盖 28 个 `FreeStr` 返回形态。
    2. 普通 `string` 返回（如 `get_version`）：不能被 free；
       用静态/线程局部缓存，避免泄漏。
    3. 字符串数组：`pointer("str") + count` 编码；server 分配
       `char*[]` 并释放；覆盖 `sharedir_dirsize`。
    4. `void*`：统一传 0；验证 `video_ipc_set_message_callback`
       和 `seston_register_drag_monitor` 不崩。
    5. `inout`：请求带初值、响应更新；覆盖 int32/int64/uint32/
       bool/double。
    6. 标量 ABI：`bool`/`float`/`double` 用正确 C 类型，不能用
       `uint64_t` 一把梭。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite adapters
    ```
    期望：无泄漏/崩溃；字符串二进制安全（长度传输）。
  - **验收**：T03 生成代码可直接调用这些适配函数。

- [x] **T07 原生 Node 插件适配与 app.asar 重打包**
  - **负责人**：A7
  - **依赖**：T00；可与 T01～T06 并行
  - **为什么必须有**：即使 `libbrowserengine` 桥接成功，原生
    Electron 仍会在启动时加载 `koffi`、`uiohook-napi`、
    `@baidu/electron-panel-window`、`@baidu/pc-electron-native-util`
    这些 x86 原生模块；不处理会直接报 invalid ELF/找不到模块。
  - **为什么不像 libbrowserengine 一样 RPC 桥接**：
    - `koffi` 是 FFI 引擎本身；桥接它等于重写 FFI 层，而且它
      已经有 `linux_loong64` 预编译，直接换最省事。
    - `uiohook-napi` / `electron-panel-window` 是小模块、上游开源，
      重编或 stub 的成本远低于再起一个 x86 server + 协议 + 回调。
    - `pc-electron-native-util` 只导出 `BetterCompare`；可以写一个
      很小的兼容 N-API addon，实在不行才用 JS 替换。
    - 更关键的是：这四个模块是 **Node 的 `require()` 直接加载
      `.node`**，不经过 koffi。即使做 RPC 桥接，也要把 x86 `.node`
      换成 loong64 的代理 `.node` 或 stub，仍然要动模块解析路径。
  - **目标：不改打包后的 JS**：
    - 只替换/新增 `.node`，不改 `index.js`/`dist/*.js`；
    - `koffi` 的 `index.js` 已经包含 `linux_loong64` 分支，只需补
      `build/koffi/linux_loong64/koffi.node`；
    - `uiohook-napi`、`electron-panel-window` 重编到原来的
      `.node` 路径即可；
    - `pc-native-util` 写一个兼容的 `native-util.node`，导出
      `BetterCompare`，不改 `index.js`；
    - 只有兼容 addon 确实做不出来时，才用 JS stub 作为降级，
      并在笔记里明确记录“修改了 JS”。
  - **app.asar 重打包是常规操作**：
    - 默认直接重打包 `app.asar` + `app.asar.unpacked`，这是预期
      流程，不算额外风险。
    - 开发期可临时解包到 `resources/app/` 方便调试；最终发布仍
      用重打包后的 asar。
    - 用 `NODE_OPTIONS`/require hook 做运行时重定向也可行，但
      对打包后的 Electron 不稳定，不作为主方案。
  - **写入文件**：
    - `native-addons/README.md`
    - `native-addons/build.sh`（独立构建/测试入口）
    - `native-addons/rebuild-uiohook.sh`
    - `native-addons/electron-panel-window/*`（源码/补丁/构建脚本）
    - `native-addons/pc-native-util/native-util.c`（兼容 addon）
    - `native-addons/pc-native-util/index.js`（仅降级 fallback）
    - `docs/rpc-bridge/degradations/T07.md`（如有降级）
    - `native-addons/repack-app-asar.sh`
    - `native-addons/test-app/*`
    - `tests/unit/native_addons/*`
  - **步骤**：
    1. 解包 `app.asar`，列出所有 `.node`，确认 Linux 实际加载的模块：
       `koffi`、`uiohook-napi`、`@baidu/electron-panel-window`、
       `@baidu/pc-electron-native-util`；Windows/macOS 模块不处理。
    2. 先确认应用内 koffi 2.16.3 的 `index.js` 已有
       `linux_loong64` 分支；如果有，**只新增**
       `build/koffi/linux_loong64/koffi.node`，不改 `index.js`。
       二进制可从：
       `https://registry.loongnix.cn:5873/koffi/-/koffi-2.16.3.tgz`
       取得。如果将来版本没有该分支，才替换 `index.js` 并记录
       “修改了 JS”。
    3. 用 Electron 22.3.27 头文件重编 `uiohook-napi` 1.5.4：
       ```bash
       npm_config_runtime=electron \
       npm_config_target=22.3.27 \
       npm_config_disturl=https://electronjs.org/headers \
       npm_config_arch=loong64 \
       node-gyp rebuild
       ```
       优先重编到原来的 `build/Release/uiohook_napi.node` 路径，
       不改 JS。只有 Linux 上确实不可用时，才提供同 ABI 的
       二进制 no-op stub（仍不改 JS）；JS stub 是最后手段。
    4. 重编 `@baidu/electron-panel-window`（上游
       `goabstract/electron-panel-window` 源码）到原来的
       `build/Release/NativeExtension.node` 路径，不改 `index.js`；
       如果 X11 面板功能不需要，提供同 ABI 的二进制 no-op stub，
       保留 `MakeKeyWindow/MakePanel/MakeWindow` 导出。
    5. 为 `@baidu/pc-electron-native-util` 写一个很小的兼容
       N-API addon，导出 `BetterCompare`（内部用 `localeCompare`
       或等价逻辑），放到 `bindings` 能找到的
       `build/Release/native-util.node`，不改 `index.js`。
       如果排序行为和原生实现不一致，记录为 P2 差异。
       **最大努力**至少包括：
       - 确认 `bindings` 查找路径和导出符号名；
       - 用 node-addon-api/N-API 写兼容 addon 并编译 loong64；
       - 用原生/JS 结果对比排序用例；
       - 记录失败的具体错误（工具链/头文件/ABI/链接）。
       仍做不出来时，允许替换 `index.js` 为纯 JS；此时必须写
       `degradations/T07.md` 和 notes 的“降级记录”，说明原因、
       影响和验证结果。
    6. 检查 `@baidu/round-corners`、`mac-screen-capture-permissions`、
       `windows-*`、`macos-notification-state` 不会在 Linux 被 require。
    7. 重新打包 `app.asar`：
       - 开发期可先解包到 `resources/app/` 验证（删除/改名
         `app.asar`），确认路径/更新逻辑没问题；
       - 发布期用 `@electron/asar` 重打包；
       - `--unpack '*.node'`，保证原生模块在 `app.asar.unpacked`；
       - 保留原 `app.asar.unpacked` 内容；
       - 记录 SHA256；
       - **对比替换前后所有 `.js` 的 SHA256，默认必须完全一致**；
         只有 T07 的降级记录明确批准改 JS 时才允许不同，并在
         `degradations/T07.md` 列出改了哪些文件。
    8. 写一个最小 Electron 测试 app，逐个 `require` 上述模块并调用
       `koffi.load` 加载一个空 .so，确认不报错。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite native_addons
    ```
    以及：
    ```bash
    <loong64-electron> native-addons/test-app
    ```
    期望：koffi/uiohook/panel-window/native-util 全部加载成功；
    `file`/`readelf` 显示 loong64；无 invalid ELF；
    默认所有 `.js` SHA256 未变化；如有变化，必须有 T07 降级记录。
  - **验收**：T20 能直接用 T07 产出的 `app.asar`；不依赖
     `libbrowserengine` 桥接即可验证插件加载。
  - **注意**：`app.asar` 很大（233 MiB），重打包后必须记录
    SHA256 和文件列表，避免集成时拿错版本。

### Wave 3：功能组（并行）

> **执行取舍（2026-12-12）**：T10–T16 没有作为 7 个独立任务执行。
> 385 个函数由 T03 代码生成统一覆盖；T18 的 direct-vs-bridge 等价性
> （385/385、143/143、0 差异）逐函数证明参数/返回值/inout/回调等价；
> 语义层面的验证由真实应用 E2E（T20/T21）与 `COVERAGE.md` 的
> `[manual]` 表承担。因此下面 7 项保留为“未单独执行”，不勾选，
> 也不虚构分组测试结果。

> 每组只改自己的 `groups/gX_*.c` 和 `tests/groups/gX/`。
> 通用编解码由 T03 生成；特殊处理通过 `be_register_special` 注册，
> 不修改中央注册表。

- [ ] **T10 认证、初始化、配置、设置**
  - **负责人**：G1
  - **依赖**：T01～T06
  - **写入文件**：`groups/g1_auth.c`、`tests/groups/g1_auth/*`
  - **覆盖函数**：`global_init`、`global_uninit`、
    `electron_begin_uninit`、`set_config`、`get_version`、
    `get_cmdline`、`get_param_by_id`、登录状态、
    `load_local_login_info`、`get_setting`、`get_proxy`、
    `get_login_auth_param`、`get_xep_value_by_key`。
  - **步骤**：
    1. 从 `api.json` 列出本组 fn_id，写 fixture。
    2. 用 mock 验证 `global_init` 两个回调、`set_config` JSON。
    3. 验证 `get_param_by_id` 的 0/2/14 等 ID 与真实库一致；
       特别测试 utility process 在未显式 init 时取下载目录。
    4. 验证 server 自动 init 后，客户端再次 `global_init` 的
       幂等/错误行为；验证 `global_uninit` 回调。
    5. 用 T20 的 native stage 启动到登录窗口。
    6. 记录需要人工登录的步骤。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite g1_auth
    ```
    期望：自动测试通过；集成阶段窗口出现、无 koffi 错误。
  - **验收**：P0 启动链路；`[manual]` 登录由 T21 覆盖。

- [ ] **T11 文件列表、搜索、历史**
  - **负责人**：G2
  - **依赖**：T01～T06
  - **写入文件**：`groups/g2_filelist.c`、`tests/groups/g2_filelist/*`
  - **覆盖函数**：`fetch_file_list`、`fetch_folder_list`、
    `search_file_list`、`get_history_items`、`recent_*`、
    `ent_category_list`、`knowledge_*`、分页回调。
  - **步骤**：
    1. 录制/构造文件列表 JSON fixture（含分页字段）。
    2. 验证回调参数顺序、多页回调、错误码。
    3. 验证 `inout int64` 请求号。
    4. 集成阶段人工浏览根目录。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite g2_filelist
    ```
  - **验收**：P0 文件列表；`[manual]` 真实目录浏览。

- [ ] **T12 上传、下载、任务管理**
  - **负责人**：G3
  - **依赖**：T01～T06
  - **写入文件**：`groups/g3_transfer.c`、`tests/groups/g3_transfer/*`
  - **覆盖函数**：`get_task_items`、`get_task_type_items`、
    `set_task_callback`、`enqueue/pause/delete_task`、
    `start/end_drag_download`、`http_*_memory`、
    `upload_general_files`、`get_speedup_info`。
  - **步骤**：
    1. 用 mock 任务回调验证进度 JSON。
    2. 验证任务 ID/int64、inout 参数。
    3. 集成阶段下载/上传一个小文件（人工）。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite g3_transfer
    ```
  - **验收**：P0 传输链路；`[manual]` 真实传输。

- [ ] **T13 同步、备份、分享、企业空间**
  - **负责人**：G4
  - **依赖**：T01～T06
  - **写入文件**：`groups/g4_sync.c`、`tests/groups/g4_sync/*`
  - **覆盖函数**：`set_sync_callback`、`get_sync_dir_list`、
    `backup_*`、`sharelink_*`、`ent_*`、
    `switch_enterprise_space`、`set_enterprise_info`、
    `safebox_*`、`trash_*`。
  - **步骤**：
    1. 用 fixture 验证同步/备份回调序列。
    2. 验证字符串数组、长 JSON、错误码。
    3. 集成阶段人工触发同步/分享。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite g4_sync
    ```
  - **验收**：P1；P0 不阻塞。

- [ ] **T14 媒体与播放器**
  - **负责人**：G5
  - **依赖**：T01～T06
  - **写入文件**：`groups/g5_media.c`、`tests/groups/g5_media/*`
  - **覆盖函数**：`media_create_*`、`media_destroy_*`、
    `media_set_param`、`media_set_view_frame`、`media_control`、
    `media_seek*`、`set_update_callback`、`set_buf_callback`、
    `set_msg_callback`、缩略图、字幕、音轨，以及
    `video_ipc_send_message` / `video_ipc_set_message_callback`。
    另外必须覆盖 **video_player 专用的 34 个函数**（以
    `common/api.json` 为准），包括：
    `get_local_video_info`、`is_yun_browser_running`、
    `load_local_login_info`、`local_path_display_names`、
    `media_create_local_video_player`、`media_export_audio`、
    `media_feed_realtime_subtitle`、`media_get_embedded_track_list`、
    `media_get_frame_image`、`media_recreate_play_window`、
    `media_request_audio_segment`、`media_set_av_sync_offset`、
    `media_set_hdr_enable`、`media_set_subtitle_language`、
    `media_set_video_color_adjust`、`media_switch_audio_track`、
    `third_ticket_create`、`videowall_*`（分类/收藏/导入/管理/
    最近/刮削等）。
  - **步骤**：
    1. mock player 验证 playerId/inout 和回调参数。
    2. 验证 `media_set_param` JSON 里的 `hwnd` 透传；确认 server
       的 GTK/GLib 事件循环能处理播放器窗口事件。
    3. 验证主进程/video renderer 各自 server 时，
       `video_ipc_*` 消息能互通（如果库依赖进程关系，记录风险）。
    4. 确认 `libplayer.so` 仍是 x86 并由 server 加载。
    5. 集成阶段人工播放本地/云端视频，检查 X11 窗口。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite g5_media
    ```
  - **验收**：P1；如果跨进程嵌入失败，记录并触发备选方案。

- [ ] **T15 桌面集成（对话框、置顶、任务栏、托盘、通知、剪贴板、拖拽）**
  - **负责人**：G6
  - **依赖**：T01～T06
  - **写入文件**：`groups/g6_desktop.c`、`tests/groups/g6_desktop/*`
  - **覆盖函数**：`choose_win_local_files`、`seston_apply_topmost`、
    `seston_order_front`、`hide_taskbar`、`screen_guard_*`、
    `set_collect_clipboard`、`seston_register_drag_monitor`、
    `jump_to_web_win`。
  - **步骤**：
    1. 用 X11 window id 测试 topmost/order/front。
    2. 测试文件对话框的父窗口（外部 XID）；确认 server 的
       GTK/GLib 主循环在运行，否则对话框事件可能不处理。
    3. 测试剪贴板/屏幕保护/拖拽回调。
    4. 集成阶段人工验证对话框和任务栏。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite g6_desktop
    ```
  - **验收**：P1；对话框不可用时记录并给备选方案。

- [ ] **T16 其他：日志、设置、OCR、打印、ASR、SD 卡、在线编辑**
  - **负责人**：G7
  - **依赖**：T01～T06
  - **写入文件**：`groups/g7_misc.c`、`tests/groups/g7_misc/*`
  - **覆盖函数**：`minos_log*`、`get_setting`、`encrypt/decrypt`、
    `ocr*`、`cloud_print_*`、`asr_*`、`audio_trans_*`、
    `sdcard_*`、`online_edit_*`、`operate_local_file`、
    `preview_image`、`evoked_open_smart_pic`、`open_aipic_*`、
    `get_file_open_*`、`game_*`。
  - **步骤**：
    1. 列出 fn_id，按“可离线测试/需登录”分类。
    2. 离线函数用 fixture 测；在线函数标 `[manual]`。
    3. 记录 P2 功能缺口。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite g7_misc
    ```
  - **验收**：P2 有记录，不阻塞 P0/P1。

- [x] **T17 建立 385 函数覆盖矩阵**
  - **负责人**：Lead
  - **依赖**：T10～T16
  - **写入文件**：`docs/rpc-bridge/COVERAGE.md`、`tests/coverage/*`
  - **步骤**：
    1. 从 `common/api.json` 列出全部函数，按 `fn_id` 排序。
    2. 为每个函数标注：
       - 所属功能组（G1～G7）；
       - 优先级 P0/P1/P2；
       - 测试方式：自动 / 人工 / 仅冒烟 / 明确不测；
       - 测试文件/用例名；优先复用 T18 的
         `tests/rpc_equivalence/cases/*`，不能复用的写单独用例；
       - 如果有降级，填 `Dxx` 并链接
         `docs/rpc-bridge/degradations/<task-id>.md`。
    3. 找出没有归属的函数，补到对应功能组或明确标 P2。
    4. 写脚本检查：每个 `fn_id` 恰好出现一次；P0 函数必须有
       自动或人工用例；不允许“未知/未分配”。
  - **验证**：
    ```bash
    ./tests/run_all.sh --suite coverage
    ```
    期望：385/385 已分配；P0 无缺口；P1/P2 有明确说明；
    所有降级都有 `Dxx` 记录。
  - **验收**：G3 通过；T24 用这份矩阵做最终验收。

- [x] **T18 RPC 参数/返回值一致性验证工具（rpcprobe）**
  - **负责人**：A8
  - **依赖**：T00、T01、T02、T03、T04、T06；T18 可在 T10～T16
    之外独立跑
  - **目标**：做出一个 **subagent 可复用的工具**，证明同一个调用，
    **直连 x86 库**和**经过 RPC 桥**得到的参数、返回值、inout、
    回调序列完全一致；不是只看“没崩溃”。
  - **写入文件**：
    - `tools/rpcprobe/*`（工具主体，**只有 T18 写**）
    - `tools/rpcprobe/README.md`
    - `tests/rpc_equivalence/*`
    - `tests/cases/T18/*`（T18 自己的 case；其他任务用自己的目录）
    - `tests/mock/mock_abi.c`（按 `common/api.json` 生成的
      ABI mock 库）
    - `tools/gen_cases.py`
    - `tools/compare_trace.py`
    - `docs/rpc-bridge/notes/T18.md`
  - **步骤**：
    1. **生成 ABI mock 库**：
       - 从 `common/api.json` 生成 385 个函数，签名与真实库一致；
       - 每个函数记录入参，返回由入参确定的确定性值；
       - 回调：按 proto 确定性触发；string 返回型回调返回固定值；
       - `FreeStr` 用 `malloc` 分配；字符串数组/void*/inout 都要覆盖；
       - 编译为 x86_64，供 server 和直连 harness 共用。
    2. **生成 cases**：
       - 类型矩阵：空/短/长/UTF-8 字符串，int32/uint32/int64
         边界，bool，float/double（NaN/Inf/-0），FreeStr，
         字符串数组，void*，inout，0/多参数回调；
       - 每个函数至少 1 个 case；143 个 proto 至少 1 个回调 case；
       - case 存 `tests/cases/T18/*.json`（其他任务用
         `tests/cases/<task-id>/`）。
    3. **直连 trace**：
       - x86_64 harness `dlopen` mock 库，按 case 直接调用；
       - 记录 `fn_id`、原始参数、返回值、inout、回调序列
         （顺序+proto+参数）到 `trace_direct.jsonl`，例如：
         ```json
         {"fn":"browser_engine_get_param_by_id","args":[0],
          "ret":"/tmp/x/.config/baidunetdisk","inout":[73],
          "callbacks":[]}
         ```
    4. **桥接 trace**：
       - loong64 harness 通过 ctypes/koffi 加载代理 `.so`；
       - 用相同 case 调用，记录 `trace_bridge.jsonl`；
       - server 用 `BE_LIB_PATH` 指向同一个 mock 库。
    5. **三层对比**：
       - direct（C 层）vs server（server 真正调用的 C 层）
         vs bridge（wire 解码后）；
       - 比较参数、返回值、inout、回调顺序和内容；
       - 使用 T01/T02/T03 已提供的 `BE_TRACE` 钩子输出实际
         C 参数；T18 只消费 trace，不修改他们的文件。
    6. **归一化**：
       - 字符串按 UTF-8 字节和长度比较；
       - float/double 按 IEEE bit pattern 比较（NaN 统一）；
       - 指针/句柄比较多空/ID，不比较原始地址；
       - 回调按有序事件列表比较；
       - FreeStr 比较内容并验证可 free。
    7. **真实库子集**：
       - 对不依赖登录的纯函数（`get_version`、`get_param_by_id`、
         `get_cmdline`、`encrypt/decrypt` 等）做 direct vs bridge
         对比；使用临时 HOME，避免污染。
       - 登录相关函数用 mock/replay，或标记 `[manual]` 交给
         T20/T21。
    8. **异常路径**：
       - server 返回错误码、超时、断线、回调 string 返回；
       - 断言代理返回的错误码/结果与直连一致，不吞错。
    9. **提供 CLI（给其他 subagent 复用）**：
       ```bash
       tools/rpcprobe/rpcprobe check \
         --fn browser_engine_get_param_by_id \
         --case tests/cases/T18/get_param_0.json \
         --lib mock \
         --out build/T18/rpcprobe
       ```
       支持：
       - `check`：单函数/单 case；
       - `suite`：跑某个 case 目录；
       - `trace`：输出三层 trace；
       - `gen-cases`：从 api.json 生成 case；
       - `selftest`：工具自检。
       输出 JSON 和退出码：0 = 一致，1 = 不一致，2 = 工具错误。
    10. **负向自检（必须做）**：
        - 故意改坏一个代理 wrapper/编码（例如少传一个参数或
          改一个字符串），确认 rpcprobe **必须报错**；
        - 恢复后必须通过；
        - 没有负向自检，不能证明验证工具本身有效。
    11. **写 `tools/rpcprobe/README.md`**：
        - 如何加自己的 case；
        - case 目录所有权；
        - 输出格式；
        - 失败时如何看 diff/最小 repro。
  - **验证**：
    ```bash
    export BE_TASK=T18
    ./build.sh --task T18 --out build/T18
    ./tests/run_all.sh --suite rpc_equivalence
    ```
    期望：
    - 385/385 函数至少一个 case；
    - 143/143 proto 至少一个回调 case；
    - direct/server/bridge 三层 trace 零 diff；
    - 失败时输出最小 repro（函数、case、期望/实际）。
  - **验收**：任何类型/回调/返回值的桥接差异都能被自动抓到；
    T24 用这份结果作为 RPC 正确性的证据。
  - **注意**：T18 不需要 Electron，不需要登录；它是纯
    x86 直连 vs loong64 代理的等价性测试。

### Wave 4：集成与端到端

- [x] **T20 全量集成：原生 Electron 启动到主窗口**
  - **负责人**：I1
  - **依赖**：T01～T07、T10（至少）
  - **写入文件**：`tests/integration/*`、`docs/rpc-bridge/notes/T20.md`
  - **步骤**：
    1. 下载/校验 Electron 22.3.27 `linux-loong64`（ABI2.0）：
       ```text
       https://github.com/msojocs/electron-loongarch/releases/download/v22.3.27/electron-v22.3.27-linux-loong64.zip
       ```
       已知 SHA256（本次实测）：
       `6c43f49c1aa413477f1225e3d3cbf5de768f5937392b954ebd9677f325c36d0c`。
    2. 构建 proxy + server；准备真实库副本：
       - `be-server` 必须是**动态链接**的 x86_64 ELF（`file` 显示
         `dynamically linked`）；用静态 glibc 会在 `global_init`
         崩溃；
       - 检查 proxy 的 ELF `Flags: 0x43`；`nm -D` 至少 385 个
         `browser_engine_*` 符号；
       - server 需要找到 gtkmm 和 x86 媒体库：设置
         `LD_LIBRARY_PATH=$APP_DIR/x86_64:$APP_DIR`
         或确保 `RPATH` 顺序正确。
    3. 在临时目录组装：
       - 设置 `APP_DIR=<stage>/opt/baidunetdisk`，后续路径都相对它；
       - **用 T07 产出的重打包 `app.asar` + `app.asar.unpacked`**
         （包含 loong64 koffi 和原生插件）；
       - 保留原 `core.asar`、`video_player.asar` 及 `resources/`
         其余文件；
       - 用 loong64 Electron 运行时文件替换 x86 Electron：
         `baidunetdisk`、`chrome_*.pak`、`icudtl.dat`、
         `resources.pak`、`snapshot_blob.bin`、
         `v8_context_snapshot.bin`、`libEGL.so`、`libGLESv2.so`、
         `libvk_swiftshader.so`、`libvulkan.so.1`、`libffmpeg.so`、
         `chrome-sandbox`、`chrome_crashpad_handler`、`locales/`、
         `version`、`vk_swiftshader_icd.json`；
       - 保留百度 x86 原生部分：`libbrowserengine-x86_64.so`、
         `libkernel.so`、`libminosagent.so`、`libplayer.so`、
         `libbnusdk.so`、`libdls.so`、`netdisk_service`、
         `baidunetdiskhost`、x86 gtkmm 兼容库；
       - 把 x86 版 Electron/媒体运行库（`libEGL.so`、
         `libGLESv2.so`、`libvulkan.so.1`、`libvk_swiftshader.so`、
         `libffmpeg.so`）放到 `x86_64/` 子目录，server 的
         `LD_LIBRARY_PATH` 优先该目录；否则 `libplayer` 可能加载到
         原生 Electron 的 loong64 同名库；
       - `libbrowserengine.so` = loong64 代理；
       - `be-server` 放同目录。
    4. 用临时 `HOME` 启动，等待窗口（第一版只承诺 X11；
       Wayland 不作为验收条件）：
       ```bash
       HOME=/tmp/be-home XDG_CONFIG_HOME=/tmp/be-home/.config \
       XDG_CACHE_HOME=/tmp/be-home/.cache \
       ./baidunetdisk --no-sandbox
       ```
    5. 检查：
       - `pgrep` 有 loong64 `baidunetdisk` 和 x86 `be-server`；
       - 日志无 koffi/原生插件/加载错误；
       - `xwininfo` 有“百度网盘”窗口；
       - 没有 x86 `baidunetdisk` 主进程（只有 x86 server/helper）；
       - `pathLoaderProcess` 取下载目录没有崩溃；
       - 视频播放器进程/窗口能启动（如果 T14 已就绪）；
       - `netdisk_service` / `baidunetdiskhost` 能按需启动；
       - `libplayer` 加载的是 x86 的 EGL/GLES/vulkan（检查
         `/proc/<be-server-pid>/maps`），不是 Electron 的 loong64 库；
       - 启动时间。
    6. 检查 `app.asar` 更新/完整性提示不会阻塞启动；确认自动
       asar 更新不会把 T07 重打包的 `app.asar` 覆盖回 x86 版本
       （必要时禁用更新或依赖 `/opt` 只读）；记录日志。
  - **验证**：
    ```bash
    flock "${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock" \
      tests/integration/run_native.sh --smoke --stage build/T20/stage
    ```
    期望：窗口出现，退出码 0；脚本输出进程/窗口/耗时。
  - **验收**：G4 通过；失败时保留日志和 staging 目录。

- [x] **T21 端到端功能矩阵**
  - **负责人**：I1 / I2
  - **依赖**：T20；P0 相关组至少 T10/T11/T12 已完成
  - **写入文件**：`tests/e2e/*`、`docs/rpc-bridge/notes/T21.md`
  - **步骤**：
    1. 建立测试矩阵：登录、文件列表、下载、上传、分享、
       同步、播放器、文件对话框、托盘、退出。
    2. 自动部分：窗口、进程、日志、设置读取、本地历史、
       koffi/原生插件加载、`pathLoaderProcess` 下载目录、
       多 renderer 各一个 server、helper 进程启动。
    3. 人工部分：用测试账号登录、云端操作、播放；不存密码。
    4. 崩溃恢复：kill 一个 `be-server`，确认对应功能报错但不拖垮
       整个应用；重启应用能恢复。
    5. 对 `DEGRADATIONS.md` 里每一条降级做用户可见验证：功能是
       报错、隐藏还是部分可用；确认和记录一致。
    6. 用“全新 HOME”和“已有 LATX 用户数据”各测一遍，确认配置/
       缓存/数据库没有不兼容。
    7. 正常退出应用，确认所有 `be-server` 退出、无孤儿进程/
       stale socket。
    8. 记录每个用例：通过/失败/阻塞/日志路径/降级 ID。
  - **验证**：
    ```bash
    flock "${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock" \
      tests/e2e/run_matrix.sh --stage build/T20/stage
    ```
    自动部分通过；人工部分填表。
  - **验收**：G5；P0 自动项全通过；P0 人工项如果拿不到测试
    账号，标记“未验证”，不要伪造通过；P1 有明确记录。

### Wave 5：打包、性能、验收

- [x] **T22 打包 `+rpc1` deb（不破坏现有 LATX 包）**
  - **负责人**：I2
  - **依赖**：T07、T20、T21
  - **写入文件**：`packaging/*`、`docs/rpc-bridge/notes/T22.md`
  - **步骤**：
    1. 新建 `packaging/repack-native.sh`，不改现有 `repack.sh`；
       安装目录用变量 `APP_DIR=${APP_DIR:-/opt/baidunetdisk}`，
       不在脚本/代码里写死。
    2. 包内包含：
       - loong64 Electron 运行时；
       - T07 重打包的 `app.asar` + `app.asar.unpacked`；
       - `core.asar`、`video_player.asar`，以及原 `resources/`
         其余文件（wav、conf 等）；
       - loong64 代理 `libbrowserengine.so`；
       - x86_64 真实库 `libbrowserengine-x86_64.so`；
       - `be-server`（动态链接）；
       - 百度 x86 原生库/helper：`libkernel.so`、`libminosagent.so`、
         `libplayer.so`、`libbnusdk.so`、`libdls.so`、
         `netdisk_service`、`baidunetdiskhost`；
       - x86 gtkmm 兼容库；
       - `x86_64/` 下的 x86 Electron/媒体运行库
         （`libEGL.so`、`libGLESv2.so`、`libvulkan.so.1`、
         `libvk_swiftshader.so`、`libffmpeg.so`），避免和
         loong64 Electron 同名库冲突；
       - desktop 文件、图标、copyright/license。
    3. `Depends: lat, i386-runtime-extra, desktop-file-utils, xdg-utils,
       libgtk-3-0, libnss3, libasound2, libxss1, libxtst6,
       libatspi2.0-0, libuuid1, libsecret-1-0, libnotify4, libgbm1`；
       `Recommends: libappindicator3-1`。实际包名以 Loongnix 25 为准，
       用 `apt-cache policy` 核对；再用 `ldd`/运行日志补齐
       libxkbcommon0、libdrm2、libxcomposite1、libxdamage1、
       libxrandr2、libcups2 等 Electron 依赖。
    4. `Package: baidunetdisk`、`Architecture: loong64`；版本后缀
       `+rpc1`；`Installed-Size`/`md5sums` 重新生成。
    5. 校验关键文件、权限、RPATH（`$ORIGIN`/`$ORIGIN/x86_64`）、
       动态链接、proxy ABI `0x43`；`be-server` 可执行；
       `chrome-sandbox` 权限按 Electron 要求（或确认 desktop 的
       `--no-sandbox` 生效）。
    6. 保留第三方 license/copyright（Electron、gtkmm、libffi 等）；
       把当前 notes 里的降级/known issues 汇总进包内文档或 README；
       T24 的最终 `DEGRADATIONS.md` 可以单独作为验收附件。
    7. 检查 desktop 文件 `Exec` 仍带 `--no-sandbox`，图标/StartupWMClass
       不变；检查 x86_64 binfmt 指向 `/usr/bin/latx-x86_64`。
    8. 在文档里写回滚方法：保留 LATX 包版本，可用
       `apt install baidunetdisk=8.11.2+latx1` 回退。
  - **验证**：
    ```bash
    dpkg-deb -c <deb> | grep -E 'be-server|libbrowserengine'
    apt-get -s install <deb>
    ```
    实际安装/卸载为 `[manual]`。
  - **验收**：G6；可安装、可启动、可卸载；旧 LATX 包仍可用。

- [x] **T23 性能与回归**
  - **负责人**：I2
  - **依赖**：T20
  - **写入文件**：`tests/perf/*`、`docs/rpc-bridge/notes/T23.md`
  - **步骤**：
    1. 测 LATX 版启动到窗口时间作为 baseline。
    2. 测原生版启动到窗口时间。
    3. 测 200/1000 次桥接调用延迟（平均/尾延迟）。
    4. 测内存/CPU/fd 泄漏（主进程 + 每个 server）。
    5. 30 分钟 soak：反复打开/关闭窗口、文件列表刷新、
       回调高频触发，观察 server 数量和 RSS。
    6. 测多 renderer + 视频窗口时的 server 数量/资源占用。
    7. 测下载/上传吞吐（人工/测试账号）。
    8. 跑现有 LATX `repack.sh` 的模拟安装，确认未受影响。
  - **验证**：
    ```bash
    flock "${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock" tests/perf/run.sh
    ```
    目标：原生启动 < 5 秒；小调用平均 < 2 ms；
    文件吞吐下降 < 20%（记录实际值）。
  - **验收**：报告数据完整；无严重回归。

- [ ] **T24 最终验收与交付**
  - **负责人**：Lead
  - **依赖**：T17、T18、T20～T23
  - **写入文件**：`docs/rpc-bridge/ACCEPTANCE.md`
  - **步骤**：
    1. 跑全量测试：
       ```bash
       ./build.sh --full --out build/integration
       ./tests/run_all.sh --all
       ./tests/run_all.sh --suite rpc_equivalence
       flock "${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock" \
         tests/integration/run_native.sh --smoke --stage build/integration/stage
       flock "${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock" \
         tests/e2e/run_matrix.sh --stage build/integration/stage
       flock "${XDG_RUNTIME_DIR:-/tmp}/be-gui.lock" \
         tests/perf/run.sh
       ```
    2. 检查所有 `[x]` 任务、notes、`COVERAGE.md`（385 函数是否
       全部有归属/测试状态）。
    3. 汇总所有 `degradations/*.md`，写
       `docs/rpc-bridge/DEGRADATIONS.md`；逐条确认等级、影响、
       验证证据和用户是否接受。
    4. 检查没有未授权的共享文件修改（git diff 文件范围）。
    5. 写验收结论：可交付 / 有条件交付 / 不交付。
  - **验收**：用户确认；P0 自动项通过；P0 人工项有“通过/未验证”
    的明确记录；P1/P2 有明确记录。没有测试账号时，结论只能是
    “有条件交付”，不能写成完全通过。

---

## 5. 备选与降级方案

如果在 T14/T15 发现跨进程 X11/GTK 不可行，按以下顺序降级。
**降级前必须先完成对应任务的“最大努力”清单，并写 Dxx 记录。**

1. **播放器降级**：保留一个 x86 `libplayer` helper 窗口，主界面
   仍原生；写 `degradations/T14.md`，标记 P1、影响范围、验证结果。
2. **文件对话框降级**：由 Electron 侧实现文件选择，再把路径传给
   server；不调用 `choose_win_local_files`；写
   `degradations/T15.md`。
3. **部分功能降级**：如果某个库函数无法跨进程，代理返回
   错误码，UI 显示不可用，不阻塞主流程；在
   `degradations/Txx.md` 记录函数名/错误码/用户影响。
4. **最终降级**：保留 LATX 全量包作为 fallback，原生包作为
   “实验版”；这是 P0 降级，必须用户明确接受，验收结论只能写
   “有条件交付”。

所有降级最终由 T24 汇总到 `docs/rpc-bridge/DEGRADATIONS.md`。

---

## 6. 审核检查点（给用户）

请重点审核：

- [ ] 任务粒度和顺序是否合理；
- [ ] 文件所有权是否清晰、是否还有共享写冲突；
- [ ] 每个任务的验证命令是否足够；
- [ ] 需要人工登录/播放的验收项是否可接受；
- [ ] 交付范围（P0/P1/P2）是否符合预期；
- [ ] 是否同意新增 `scripts/baidunetdisk-8.11.2/rpc-bridge/`
      目录，而不改动现有 `repack.sh`。

审核通过后，从 **T00** 开始执行。
