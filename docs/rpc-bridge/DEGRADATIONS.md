# 百度网盘 8.11.2 RPC 桥接：降级与已知差异汇总（T24）

> 状态：**草稿，随最终验收更新**。
> 生成方式：汇总 `docs/rpc-bridge/degradations/*.md`、T18 等价性结果与实际 E2E 证据。
> 原则：没有任何“静默降级”。每条都写明影响、证据与是否经用户确认。

## 1. 汇总表

| ID | 等级 | 任务 | 功能点 | 状态 | 影响 | 用户确认 |
| --- | --- | --- | --- | --- | --- | --- |
| D01 | P2 | T02 | 客户端 `global_init` 回调替换 | 默认已消除；仅在 `BE_SERVER_AUTO_INIT=1` 时可能 | 显式开启自动初始化时，先于 `global_init` 的非白名单调用会让库提前初始化，随后 JS 回调装不上 | 默认配置无需确认 |
| D02 | — | T22 | 依赖替换 | 不适用 | 依赖均可在 Loongnix 25 找到（含 t64 改名），无删除 | 不需要 |
| D03 | P2 | T02 | 库内部 `ExitManager` 主动 `exit(0)` | 已抑制：非主线程 exit 改为 park | 库自带的“退出/重启宿主”不会再发生；被 park 的线程若持有锁，可能让部分库功能失效 | 待用户确认（默认启用） |
| D04 | P3 | T06/T18 | `FreeStr` 的 NULL 与空串 | 已知差异 | 未初始化时 `encrypt/decrypt/get_cmdline` 库返回 NULL，桥接返回 `""`；应用未观察到异常 | 待用户确认 |

## 2. D01：`global_init` 回调替换

- **原问题**：真实库不允许在已初始化后替换回调。旧实现启动即用 trampoline 初始化，
  导致应用真正的 `global_init(logCb, eventCb, cmdline)` 无法把 JS 回调装进库。
- **现状**：server **默认不自动初始化**（`BE_SERVER_AUTO_INIT` 未设置）。
  应用的 `global_init` 是第一次初始化，日志为
  `callbacks: client=2 trampoline=0` / `source=client-callbacks`。
- **残留**：显式设置 `BE_SERVER_AUTO_INIT=1` 时仍可能出现（需要该模式做实验时）。
- **证据**：`notes/T02.md` §1.2、`unit/server_runtime/test_lazy_init.py`、
  真实应用 `engine.log` 中的 `client=2`。

## 3. D03：库主动退出被抑制（线程 park）

- **现象**：`global_init` 后约 5–15 秒，库的 `ExitManager` 工作线程调用 `exit(0)`
  （栈回溯 `exit ← libbrowserengine+0x91ef1b ← +0xb78164 ← pthread`），
  在原始应用里等于关闭应用；在桥接里会把 engine 进程带走。
- **处理**：be-server 导出并拦截 `exit/_exit/_Exit/abort`：
  - 非主线程：记录调用地址 + 栈回溯，然后 **park** 该线程（`nanosleep` 循环），
    不展开栈、不跑 TLS 析构（`pthread_exit` 会触发 SIGBUS，已实测）。
  - 主线程：仍然退出，并记录 `shutdown reason=library-exit`。
  - `abort`/`__assert_fail`：记录后仍以 SIGABRT 结束（真实崩溃不掩盖）。
- **影响**：库发起的“重启/退出宿主”不会发生；被 park 的线程可能持有库内部锁，
  极端情况下会让部分引擎功能不可用。
- **证据**：真实应用 60 s 与 180 s soak 中 server 常驻、请求持续成功、
  仅 1 次 `thread-park`、无 SIGBUS；退出时 `shutdown reason=signal:15`。
  测试：`unit/server_runtime/test_exit_guard.py`。
- **回退**：`BE_SERVER_EXIT_THREAD_POLICY=process` 恢复旧行为（server 会随库退出）。

## 4. D04：`FreeStr` 的 NULL 与空串

- **现象**：真实库在 **未初始化** 时对 `browser_engine_encrypt`、`decrypt`、
  `get_cmdline` 返回 NULL `FreeStr`；代理把 NULL 物化为长度为 0 的字符串。
- **影响**：如果应用区分 NULL 与 `""`，行为可能不同。当前应用在登录页流程中未观察到异常。
- **证据**：`tools/rpcprobe/rpcprobe suite --lib real` 的 6 个差异字段（T18 报告），
  以及 `notes/T18.md`。
- **可能的修正**：协议层增加 NULL 标志（需要 T00 改 `common/values.h` 并升版本），
  目前不作为 P0 阻塞项。

## 5. 未验证项（不是降级，但必须记录）

| 项目 | 原因 | 结论 |
| --- | --- | --- |
| 账号 / 短信 / 扫码登录 | 没有测试账号 | `[manual]`，未验证 |
| 云端文件列表、上传、下载、分享、同步 | 依赖登录 | `[manual]`，未验证 |
| 播放器画面（X11 嵌入）、文件对话框、托盘 | 需要交互与账号内容 | `[manual]`，未验证 |
| 真实安装/卸载 deb | 需要 root 且会影响已安装应用 | `[manual]`，仅 `apt-get --simulate` 通过 |

## 6. 结论

- 启动到登录窗口、引擎调用、进程模型、崩溃后恢复（见 `ACCEPTANCE.md`）为**已验证**。
- 登录后的云端功能因缺少账号为**未验证**，不能写成“通过”。
- 因此最终交付状态是：**有条件交付**（默认配置下无 P0 已知缺陷；
  D03 需用户确认接受；登录与云端功能需用真实账号做人工验收）。
