# 百度网盘 8.11.2：用 RPC 桥接 libbrowserengine 实现原生 Electron

本文研究一个具体方案：

1. 用 Zig 写一个 **x86_64 server**，在 LATX 里加载真实的
   `libbrowserengine.so`；
2. 在 Electron 侧提供一个 **loong64 代理 `libbrowserengine.so`**，
   通过 Unix domain socket / 管道把调用转发给 server。

结论：**方案可行，且已经用 PoC 验证了核心链路。**
它不是“改几行就能用”，但比等百度发布 LoongArch 原生库更现实。
主要工作量在 385 个函数包装、143 种回调、以及 X11/播放器边界测试。

配套 PoC：

```text
scripts/baidunetdisk-8.11.2/rpc-poc/
```

---

## 1. 为什么值得做

直接替换 Electron 会卡在：

```text
koffi.load("<APP_DIR>/libbrowserengine.so")
```

因为 `libbrowserengine.so` 是 x86_64 ELF，loong64 进程不能 `dlopen`。
但这个库的接口比预想的“干净”：

- 顶层 API 没有结构体、没有裸二进制缓冲区；
- 参数主要是字符串、整数、bool、`inout` 标量指针和回调；
- 窗口/播放器通过 X11 window id（int64 或 JSON 里的 `hwnd` 字符串）
  传递，可以跨进程；
- 回调参数也基本是标量/字符串。

所以它适合做一层“同 ABI 的代理库 + 跨进程调用”，而不需要把
整个 Chromium/Electron 都搬过去。

---

## 2. API 实测数据

把真实的 koffi 模块替换成一个只记录定义的 mock，在原生 loong64
Electron 里跑一遍，得到 API 表（`api-spec.jsonl`）。

注意：PoC 的 dump 只覆盖了 `core/main.js` + `core/renderer.js`
（主窗口进程），没有覆盖 `video_player/main.js`。补上视频播放器后：

| 项目 | core | video 额外 | 完整 |
| --- | ---: | ---: | ---: |
| `.func()` 绑定函数 | 351 | 34 | **385** |
| 回调 proto 定义 | 132 | 11 | **143** |
| 被函数使用的 proto | 130 | 11 | **约 141** |

因此实施任务书里的目标是 **385 个函数、143 个 proto**，
不是 351。T00 必须合并三处 koffi 定义，并检测同名函数签名冲突。

其余统计（以 core 为主，完整值由 `common/api.json` 生成）：

| 项目 | 数量 |
| --- | ---: |
| 库导出的 `browser_engine_*` 符号 | 421 |
| core 中出现的函数名 | 411 |
| 带回调参数的 core 函数 | **123** |
| core 回调参数总数 | **167** |
| 单个函数最多回调数 | 8 |
| core 返回 `FreeStr` 的函数 | 28 |

### 2.2 参数类型

| 类型 | 次数 | 说明 |
| --- | ---: | --- |
| `string` | 262 | UTF-8 / JSON |
| 回调指针 | 167 | 130 种 proto |
| `int32` | 125 | |
| `inout int64*` | 95 | 请求号/任务号/大小等 |
| `bool` | 70 | |
| `inout int32*` | 48 | |
| `uint32` | 44 | |
| `int64` | 21 | 常见于 X11 window id |
| `inout bool*` | 8 | |
| `void *` | 3 | 只有 2 个函数用到 |
| `inout uint32*` | 3 | |
| `int` | 2 | |
| `inout double*` | 1 | 帧率 |
| `pointer("str")` | 1 | 字符串数组，特殊处理 |

没有顶层结构体指针，没有 `uint8*` 大缓冲区。也就是说：

- **不需要共享内存**（除非以后发现某个字符串特别大）；
- Unix socket 足以承载；
- 字符串用“长度 + 字节”传输，避免 NUL 问题。

### 2.3 两个特殊函数

**字符串数组**：

```c
browser_engine_sharedir_dirsize(
    const char *owner_uk,
    const char **fsid_list,   // pointer("str")
    int count,
    int64_t *out_task_id,
    callback
);
```

JS 传的是 `string[]`，第三个参数是数组长度。桥接时按 `count`
序列化，server 侧分配 `char*[]` 再调用即可。

**回调里的 `void *`**：

```c
browser_engine_video_ipc_set_message_callback(cb, NULL);
```

JS 第二个参数固定传 `null`；回调的第三个 `void *` 也没有被 JS
使用，可以传 0。`seston_register_drag_monitor` 虽然有 `void *`，
但 JS 里只有定义、没有实际调用。

---

## 3. PoC 结果

PoC 实现了两个函数：

- `browser_engine_get_version`
- `browser_engine_get_param_by_id`

### 3.1 结构

```text
loong64 Python / Electron
  └── ctypes / koffi 加载 libbrowserengine-proxy.so
        └── Unix socket
              └── x86_64 be-server（binfmt → LATX）
                    └── dlopen <APP_DIR>/libbrowserengine.so
```

### 3.2 实测

```text
version: 1.3.7.42
param[0]: out=46 value='/tmp/be-poc-home-xxxx/.config/baidunetdisk'
param[2]: out=25 value='/tmp/be-poc-home-xxxx'
param[14]: out=40 value='/tmp/be-poc-home-xxxx/RemoteDownload'
```

200 次调用耗时约 **0.078 秒**，约 **0.4 ms/次**。对于 UI 操作
（文件列表、任务状态、设置项）这个开销可以接受。

server 能稳定运行，`global_init` 成功，返回的路径与真实库一致。

### 3.3 一个关键坑：必须动态链接

最开始用 Zig 默认的静态链接构建 server，`global_init` 直接
SIGSEGV。改用动态链接 glibc 2.28 后正常：

```bash
zig cc -target x86_64-linux-gnu.2.28 server.c -ldl -lpthread
```

或者 Zig 语言：

```bash
zig build-exe server.zig -target x86_64-linux-gnu.2.28 -lc -dynamic
```

原因大概率是静态 glibc 与 `libbrowserengine.so` 依赖的动态 glibc /
libstdc++ / pthread 混用，TLS 和线程局部状态不一致。server 必须
和 Electron 一样使用 LATX 的动态 glibc 环境。

另外，真实库自己没有 RPATH，gtkmm 依赖是靠主程序
`baidunetdisk` 的 `RPATH=$ORIGIN` 找到的。server 运行时需要：

```bash
LD_LIBRARY_PATH=$APP_DIR/x86_64:$APP_DIR
```

或者给 server 加 `-Wl,-rpath,'$ORIGIN'` 并放到 `<APP_DIR>`。

### 3.4 Zig 生成 loong64 代理没有问题

```text
Class:   ELF64
Machine: LoongArch
Flags:   0x43, DOUBLE-FLOAT, OBJ-v1
```

`zig cc -target loongarch64-linux-gnu` 产出的是新世界 ABI2.0，
可以被 Loongnix 25 的原生 Electron 加载。代理 .so 的单元测试
（ctypes 直接 `dlopen`）已经通过。

---

## 4. 完整架构

### 4.1 文件布局

```text
<APP_DIR>/
  baidunetdisk                     loong64 原生 Electron 22.3.27
  libbrowserengine.so              loong64 代理（由我们生成）
  libbrowserengine-x86_64.so       原始 x86_64 库（改名保留）
  be-server                         x86_64 Zig server
  libkernel.so / libplayer.so ...  原始 x86_64 依赖（保留）
```

`<APP_DIR>` 是运行时推导出来的应用根目录，不是硬编码路径：
代理用 `dladdr` 找自身位置，Electron 用 `app.getPath('exe')`。
打包脚本可以默认安装到 `/opt/baidunetdisk`，但代码不依赖这个值。

`core.asar` 里的代码不用改：它仍然 `koffi.load("libbrowserengine.so")`，
只是加载到的是代理。代理再去找同目录的 `libbrowserengine-x86_64.so`
和 `be-server`。

### 4.2 进程模型

**每个加载 koffi 的 Electron 进程启动一个独立的 server**：

- main process；
- 每个 BrowserWindow renderer；
- video_player renderer；
- `pathLoaderProcess` 这样的 utility process。

原因：原库有 `global_init`、登录状态、缓存、任务表等全局状态。
现在 x86 版在 main/renderer 里各加载一份，本来就是多实例；桥接后
也应保持 1:1，不能把 main 和 renderer 合并到同一个 server。

每个 server 用独立 socket：

```text
$XDG_RUNTIME_DIR/baidunetdisk-be-<pid>-<random>.sock
```

代理在第一次调用时：

1. `fork/exec` 启动 `be-server`；
2. 传入 socket 路径、`DISPLAY`、`HOME`、`XDG_*`、`LANG`；
3. server 设置 `PR_SET_PDEATHSIG` 或监听 socket EOF，客户端退出就退出；
4. 代理连接并缓存 fd。

server 的 cwd 建议设为 `<APP_DIR>`，并让它继承 Electron 的
环境变量。

### 4.2.1 初始化顺序

原应用里有一个容易忽略的点：`pathLoaderProcess.js` 是在 utility
process 里直接调用 `browser_engine_get_param_by_id` 的，并没有先
调用 `global_init`。而在一个全新的 x86_64 进程里，未初始化就调用
`get_param_by_id` 会 SIGSEGV（PoC 实测）。

所以代理不能假设“客户端一定会先调 `global_init`”。建议：

- server 启动后自动调用一次 `global_init`，cmdline 用
  `/proc/self/cmdline` 拼成应用格式（`exe|arg1|arg2...`），
  回调先挂到代理的转发器；
- 客户端之后真正调用 `global_init` 时，代理把回调 token 和
  cmdline 发给 server；server 可以选择再次调用（若库幂等）或
  直接返回成功；
- `set_config` 仍然按客户端的调用转发；它可能依赖 `global_init`
  已执行。

这一点需要在阶段 1 重点验证，否则主进程能起来，utility process
仍可能在取下载目录时崩溃。

### 4.3 调用流程

```text
proxy wrapper
  -> 序列化参数
  -> 写 REQUEST
  -> 等待 RESPONSE（条件变量）
        reader thread 同时处理 CALLBACK
  -> 反序列化返回值 / inout
```

server：

```text
读 REQUEST
  -> 查 spec，构造 ffi_cif / 参数数组
  -> 调用真实函数
  -> 写 RESPONSE
```

### 4.4 回调

这是整个方案最需要小心的地方。

- core 有 130 种 callback proto、167 个回调参数；完整表是 143 种 proto；
- 所有 proto 都返回 `void`，只有一个例外：
  `browserEnginePlayerBufCallback` 返回 `inout string`；
- 多数回调是异步的（任务进度、同步状态、文件列表分页）；
- 库可能从工作线程调用回调。

代理侧：

1. koffi 传进来一个函数指针（`koffi.register` 的返回值）；
2. 代理为它分配一个 64 位 token，记录 `token -> (函数指针, proto)`；
3. 把 token 作为回调参数发给 server；
4. reader thread 收到 `CALLBACK` 消息后，按 proto 把参数转成 C 类型，
   调用函数指针；
5. 对返回 string 的那个 proto，发 `CALLBACK_RESULT` 回去。

server 侧：

- 用 **libffi closure** 为每个 token 创建回调函数指针。x86 的
  `libffi.so.6` 在 `/usr/gnemul/lat-x86_64` 里已有；需要把
  x86_64 的 `ffi.h`/`ffitarget.h` 一起带进 server 源码（或
  vendor 一份 libffi）。
- 也可以用“生成的静态 trampoline”代替 libffi，但 143 种 proto
  乘上槽位数会生成很多函数；libffi 更省事。
- 回调里只做“序列化 + 写 socket + 等待（仅 string 返回）”，
  不碰业务逻辑。

**线程风险**：

- 原库调用回调的线程，和代理 reader thread 不是同一个。如果 JS
  回调必须在 Electron 主线程执行，需要在代理里把回调排队到主线程；
  这会引入额外的线程亲和设计。先按“回调只做 IPC/状态更新”测试，
  如果遇到 Electron API 的线程断言，再加主线程调度。
- 如果 JS 回调里又同步调用 `browser_engine_*`，server 的库线程
  可能正阻塞在回调上，形成嵌套请求。需要在协议里支持嵌套，或者
  在 server 用可重入的调度；这是完整实现的主要风险之一。

### 4.5 FreeStr 和字符串所有权

28 个函数返回 `FreeStr`：

```c
koffi.disposable("FreeStr", "string", free)
```

代理收到 server 返回的字节后，用**客户端 libc 的 `malloc`** 分配
`len + 1`，复制并返回。koffi 之后会在 loong64 进程里 `free`，
不会有跨进程释放问题。

普通的 `string` 返回值（如 `get_version`）不会被 free，代理可以
返回静态缓存或每次 malloc；建议用线程局部缓存，避免泄漏。

### 4.6 X11 / GTK / 播放器

好消息是接口里大量使用 X11 window id：

- `browser_engine_seston_apply_topmost(int64 hwnd, int level)`
- `browser_engine_seston_order_front(int64 hwnd)`
- `browser_engine_choose_win_local_files(int64 page_hwnd, ...)`
- `browser_engine_hide_taskbar(JSON {hwnd: "..."})`
- 播放器初始化时通过 `media_set_param` 的 JSON 传 `hwnd`

X11 id 在不同进程之间是有效的。server 和 Electron 只要连同一个
`DISPLAY`，理论上可以：

- 把文件对话框挂到 Electron 窗口下；
- 调整窗口层级；
- 让 `libplayer` 把视频窗口嵌入 Electron 的 XID。

需要重点实测：

1. `choose_win_local_files` 的 GTK 文件对话框，父窗口是外部 XID；
2. `libplayer` 是否只依赖 X11，还是依赖进程内的 GTK/GL 上下文；
3. 视频窗口的尺寸/位置/鼠标事件是否正常；
4. `screen_guard`、拖拽、托盘等桌面集成。

如果 `libplayer` 强依赖进程内 Chromium/GL，最坏情况是播放器仍需
一个 x86 helper 窗口；这不会影响主界面和文件功能，但会保留一部分
x86 代码。

---

## 5. 代码生成

`api-spec.jsonl` 已经包含每个函数的完整类型。下一步是生成三份代码：

### 5.1 代理导出

对每个函数生成一个 C 函数，签名与真实库一致：

```c
uint32_t browser_engine_fetch_file_list(
    const char *path, const char *key, int32_t a, int32_t b,
    uint32_t c, bool d, int64_t *out, void *cb);
```

内部统一调用：

```c
be_request(fn_id, args...);
```

类型映射：

| koffi 类型 | C 类型 |
| --- | --- |
| `string` | `const char *` |
| `int32` / `uint32` / `int64` / `bool` | 对应标量 |
| `inout("int64*")` | `int64_t *` |
| `pointer(proto)` | 对应回调函数指针 |
| `pointer("str")` | `const char **` + count（特殊） |
| `void *` | `void *` |
| 返回 `FreeStr` | `char *` |
| 返回 `string` | `const char *` |

生成后必须核对：代理 .so 的导出符号数量覆盖 385 个 `.func` 名字。
少一个，`koffi.load(...).func(...)` 就会在启动时抛异常。库一共导出
421 个 `browser_engine_*`，建议全部导出，防止运行时按名字动态查找
时缺符号。

### 5.2 server 调度

server 可以：

- 生成 `switch (fn_id)`，每个 case 用正确的函数指针类型调用；
- 或者用 libffi：从 spec 构造 `ffi_cif`，统一用 `ffi_call`。

libffi 方式代码更少，也方便处理 385 个函数；但需要把 x86_64 的
libffi 头文件 vendor 进来。生成 switch 方式没有额外依赖，但代码量大。

### 5.3 回调 proto

为 143 个 proto 生成 typedef，例如：

```c
typedef void (*browserEngineFetchFileListCallback)(
    const char *path, int32_t a, int32_t b, const char *json,
    int32_t c, int32_t d, int32_t e, bool ok);
```

server 的 libffi closure 和代理的回调分发都用这份 typedef。

---

## 6. 协议建议

消息头（固定 24 字节，小端）：

```text
u32 magic       0x42454E31 ("BEN1")
u16 version
u16 type        1=REQUEST 2=RESPONSE 3=CALLBACK 4=CALLBACK_RESULT 5=ERROR
u32 flags
u64 request_id
u32 fn_id / callback_token
u32 payload_len
```

- 用 `SOCK_SEQPACKET` 可以保留消息边界；用 `SOCK_STREAM` 则必须
  严格按长度读。
- 单条消息建议限制在 16 MiB；文件列表 JSON 可能较大，但通常远小于
  这个值。超过上限时分片或改用临时文件。
- 字符串：`u32 len + bytes`，不做 NUL 终止假设；server 侧再补 NUL。
- `inout`：请求里带初值，响应里带更新值。
- 错误：返回 `status != 0` 或 `ERROR` 消息；代理返回库的错误码/0。
- 回调：`CALLBACK` 里带 token + 参数；`CALLBACK_RESULT` 只用于
  返回 string 的那个 proto。
- 安全：socket 放 `$XDG_RUNTIME_DIR`，权限 0600；server 校验
  `SO_PEERCRED` 的 uid。
- 并发：同一个 socket 上可能有“请求线程”和“回调线程”同时写，
  两端都需要写锁；读侧建议由单独的 reader thread 负责，再按
  request_id / callback_token 分发。

---

## 7. 分阶段实施

### 阶段 0：验证（已完成）

- API dump；
- x86 server 加载真实库；
- loong64 代理跨进程调用；
- 200 次调用稳定性测试。

### 阶段 1：启动到登录窗口

- 生成 385 个代理函数（先全部返回 0/空，保证 koffi 绑定成功）；
- 实现 `global_init`、`global_uninit`、`set_config`、
  `get_version`、`get_cmdline`、`get_param_by_id`、
  `set_login_state`、`clear_login_state`；
- 把 `global_init` 的两个回调桥接；
- 目标：原生 Electron 能显示登录窗口，日志正常。

### 阶段 2：文件与任务

- 回调框架（libffi/trampoline）；
- `fetch_file_list`、`get_task_items`、`get_history_items`；
- 上传/下载/分享/同步相关函数；
- 目标：登录、浏览目录、下载/上传小文件。

### 阶段 3：桌面集成

- `choose_win_local_files`（GTK 对话框 + 外部 XID 父窗口）；
- `seston_apply_topmost` / `order_front`；
- 播放器 `media_*`、`libplayer` 嵌入；
- 拖拽、屏幕保护、剪贴板、托盘。

### 阶段 4：打包

- 用 loong64 Electron 22.3.27 替换主程序；
- 把真实库改名，代理和 server 放进 deb；
- 处理多个 Electron 进程的 server 生命周期；
- 回归测试、崩溃恢复、日志。

阶段与风险：

| 阶段 | 内容与风险 |
| --- | --- |
| 阶段 1 | 协议、代理、server 运行时；风险低 |
| 阶段 2 | 全量 codegen、回调、特殊类型；风险中 |
| 阶段 3 | 真实库与真实应用集成；风险最高 |
| 打包/回归 | 打包、稳定性、崩溃恢复与回归 |

风险主要集中在回调线程模型、X11/GTK/播放器跨进程边界，
以及 video-only 函数与原生插件/app.asar 的处理。
如果播放器/文件对话框的 X11 跨进程行为不理想，集成风险会明显上升。

---

## 8. 风险清单

| 风险 | 影响 | 应对 |
| --- | --- | --- |
| 回调线程亲和性 | JS 回调在非主线程执行，可能触发 Electron 断言 | 代理把回调排队到主线程；先测再改 |
| 回调里再调用库函数 | server 线程阻塞，嵌套请求死锁 | 协议支持嵌套；或 server 可重入调度 |
| `libplayer` 依赖进程内上下文 | 视频窗口无法跨进程嵌入 | 单独 x86 播放器 helper；或接受降级 |
| GTK 文件对话框父窗口 | 对话框层级/模态异常 | 用 XID foreign window 测试；必要时自己实现文件选择 |
| 进程身份/PID | 库按 PID/`/proc/self/exe` 做路径或锁 | 转发 cmdline；固定 cwd；server 放在 `<APP_DIR>`；测试多进程 |
| 未初始化调用 | utility process 直接 `get_param` 会崩 | server 启动时自动 `global_init`；代理处理重复 init |
| 多 server 资源占用 | 多个 x86 进程 + 库实例 | 按需启动、空闲回收、限制 renderer 数量 |
| 库升级 | API 变化，代理符号缺失 | 从新版 asar 重新 dump + 生成 |
| 性能 | 大 JSON/频繁回调的 IPC 开销 | 0.4 ms/次可接受；大消息用分片/共享内存 |
| 稳定性 | server 崩溃导致功能失效 | 代理重连/重启；记录错误；不影响 Electron UI |

---

## 9. 与其它方案对比

| 方案 | 原生 UI | 功能完整度 | 工作量 | 结论 |
| --- | --- | --- | --- | --- |
| 继续 LATX | 否 | 完整 | 0 | 当前可用，但慢 |
| 只换 Electron | 是 | 无法启动 | 小 | 不可行 |
| **RPC 桥接** | **是** | **可做到完整** | **大** | **推荐的自研路线** |
| 等百度原生库 | 是 | 完整 | 取决于百度 | 最省事，但不可控 |
| 原生 4.3.0 | 是 | 旧版，网络不可用 | 0 | 不推荐 |
| 网页版壳 | 是 | 只有网页功能 | 小 | 临时替代 |

RPC 桥接的关键优势是：**Electron/Chromium/V8/渲染全部原生**，
启动和界面交互的 40～60 秒翻译开销基本消失；剩下的 x86 部分只
在文件/网络/媒体这些本来就需要大量计算的模块里。

---

## 10. 结论

这个方案**技术上成立**，而且 PoC 已经跑通：

- x86_64 Zig server 能在 LATX 里加载并初始化真实库；
- loong64 代理 .so 能通过 Unix socket 调用它；
- 返回值和路径与真实库一致；
- 调用开销约 0.4 ms/次，可接受。

它不是“直接替换”那么简单，完整实现需要：

1. 从 `common/api.json` 生成 385 个代理函数；
2. 实现 143 种回调的跨进程转发；
3. 处理 X11/GTK/播放器的跨进程边界；
4. 打包并回归测试。

如果目标是“让百度网盘在 loong64 上真正流畅”，这是目前最现实的
自研路线。配套 PoC 和 API 表已经放在：

```text
scripts/baidunetdisk-8.11.2/rpc-poc/
```

下一步建议先做阶段 1：生成全量代理 stub，把原生 Electron 启动到
登录窗口，再按文件列表 → 下载/上传 → 播放器的顺序推进。
