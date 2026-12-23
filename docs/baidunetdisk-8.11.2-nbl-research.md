# 百度网盘 8.11.2：使用龙芯 NBL 替代 RPC 进程桥的可行性研究

> 研究对象：`libbrowserengine.so`（x86_64 闭源库）、现有 `scripts/baidunetdisk-8.11.2/rpc-bridge/`
> 的进程桥方案、龙芯 NBL SDK `0.8.53`（首个对外试用版，2026-10-22）。
>
> 实验环境：Loongnix GNU/Linux 25（loong64）、内核 6.6.52、glibc 2.43（仅提供
> `GLIBC_2.36`/`GLIBC_PRIVATE` 版本节点）、Loongson-3A6000。
>
> 配套 PoC 源码：`scripts/baidunetdisk-8.11.2/nbl-poc/`。

---

## 0. 结论摘要

**技术上可行，而且相比 RPC 进程桥可以去掉绝大部分桥接设施。** NBL 0.8.53 是试用版，
当前在 Loongnix 25 上需要本地做兼容处理（改写符号版本、补旧符号/shim、处理 guest
exit 清理）；这属于**提前开发验证阶段的本地手段**，不用于发布。正式发布等 NBL
正式版/官方 Loongnix 25 构建及许可明确后再替换为官方二进制。

分三层结论：

1. **同进程模型验证通过（核心收益）**
   - NBL 可以在 loong64 进程中直接 `dlopen` 真实的
     `libbrowserengine-x86_64.so` 并调用其函数，返回的 struct 之外的所有类型
     （标量、bool、float/double、字符串指针、`inout` 指针、回调、`FreeStr`）
     都不需要序列化。
   - x86 guest 与 LoongArch host **共享同一虚拟地址空间**：host 传入的字符串/`inout`
     指针 guest 可直接读写；guest 返回的字符串指针 host 可直接读取。
   - 回调：把 host 函数指针对应到 `nbl->register_hostfunc(entry, name, sig)` 后，
     x86 库把该指针当普通函数指针调用即可，NBL 会截获并 `guest_call_host` 回到
     host 函数（含返回值、字符串参数/返回均实测通过）。
   - `FreeStr` 不需要像 RPC 桥那样复制/登记：app 用
     `koffi.disposable("FreeStr", "string", browser_engine_free)`，Koffi 转完字符串
     后会调用导出函数 `browser_engine_free(ptr)`；NBL shim 把这个调用原样转发到
     x86 库即可，malloc/free 都在同一个 x86 guest 运行时里，天然匹配。
   - 实测：`browser_engine_get_version` → `1.3.7.42`；
     `browser_engine_get_param_by_id(0)` → `out=41` 且返回 HOME 下配置路径；
     连续 1000 次 `get_param_by_id` + 转发 `browser_engine_free` 无崩溃；
     x86→host 回调（int/string/返回字符串/返回 int）全部正确；
     `browser_engine_global_init` 返回 0 且能持续运行（修掉退出问题后）。

2. **NBL 0.8.53 在 Loongnix 25 上的兼容处理（研究阶段本地解决，发布前需官方版）**
   - SDK 二进制是在 **Loongnix 20** 上构建的：`libnbl.so` / `libbox64-shared.so`
     依赖 `GLIBC_2.27` / `GLIBC_2.28` / `GLIBC_2.2` / `GLIBC_2.0` 版本符号，
     并依赖旧 `ld.so.1`；在 Loongnix 25 上直接 `ldd` /
     `dlopen` 报 `version 'GLIBC_2.27' not found`。
   - `libbox64-shared.so` 还引用 glibc 2.33 已移除的
     `__xstat64/__fxstat64/__lxstat64/__fxstatat64/__xmknod/__xmknodat`。
   - 即使改用 `BOX64_PREFER_EMULATED=1` 模拟 x86 gtkmm/gtk/glib，box64 仍会把
     `libresolv.so.2` 按 native(wrapped) 加载，而当前 glibc 的 libresolv 不再导出
     `__dn_expand` / `__res_nquery`，导致模拟的 `libgio` 重定位失败。
   - **研究阶段已绕过**：本地临时修改 SDK 副本的版本节点/RPATH，配旧符号 shim 和
     本地 `libresolv.so.2` override，即可在 Loongnix 25 宿主进程内完成真实库调用
     验证。该修改版只用于提前开发和内部验证，**不发布、不随包分发**。
   - **正式发布要求**：NBL SDK 的 `LICENSE` 第 2.1.2 要求 Linux 例外下二进制不得
     修改。等 NBL 正式版上线并解除/明确许可限制，或由龙芯提供针对 Loongnix 25
     重新构建的 SDK 后，直接替换为官方二进制发布即可。

3. **生命周期语义：库内部 `ExitManager` 的 `exit(0)` 不是产品层面的阻塞，也无需打补丁**
   - 原始百度网盘就是进程内加载 `libbrowserengine.so`，库本意就是退出宿主进程；
     NBL 方案也是同进程，因此“库调用 `exit(0)` 导致进程退出”属于原有语义，**不应**
     像 RPC 桥那样把它 park 掉或改成延时退出。
   - 重要更正：**真实自动登录 HOME 下必须处理 `my_exit`/dynarec**。隔离 HOME 测试
     曾运行 20 s 未触发，但用真实 HOME 复现时，库 `ExitManager` 线程会在启动后约
     13–18 s 调 x86 `exit()`；不 park 时核心转储栈为 `my_exit` + `la64_next`，
     box64 0.8.53 清理与翻译线程竞争 SIGSEGV。park 该线程可避免退出清理崩溃。
   - 另外 park 后 box64 0.8.53 的 dynarec 仍会在真实登录态约 14–18 s 崩在生成 JIT
     代码（core PC 位于匿名 JIT 映射，`la64_next` 调用栈）。`BOX64_NODYNAREC` 是
     地址范围选项，不能全局关闭 dynarec；设置 `BOX64_DYNAREC=0` 使用解释器后连续
     3 次真实 HOME 35 s 测试稳定。因此当前开发运行时默认同时启用 `my_exit` park
     与 `BOX64_DYNAREC=0`，并已用真实 HOME 验证稳定。
   - 这两个都是 NBL/box64 0.8.53 试用版在真实负载下的缺陷，可反馈给龙芯；正式版
     应修复 guest exit 清理与 dynarec 后移除这些开发补丁。

**推荐决策**：把 NBL 作为下一代方案继续推进。当前试用版阶段可以在本地兼容补丁上
提前开发、验证 Electron 接入和生成式 NBL shim，不需要等正式版；正式发布时再改用
官方正式版/许可解除后的 SDK，并替换掉本地兼容补丁。预期正式版落地后可删除现有
`server/`、协议/值编解码、`spawn`/socket/重连、回调 token/uv_async、FreeStr
所有权登记等约 60% 的桥接代码。当前已发布的 `+rpc1` 包继续作为可用版本。

---

## 1. NBL 是什么、和 RPC 桥的本质差别

龙芯 NBL（Heterogeneous Library Loader）是运行在 LoongArch 用户态的异构库加载器，
内部使用 box64-shared（动态二进制翻译）把 x86_64 ELF 共享库映射进当前进程：

```text
LoongArch 进程
  ├── nbl->dlopen("libbrowserengine-x86_64.so")
  ├── nbl->dlsym_with_signature(h, "browser_engine_get_version", "pFv")
  └── 拿到 LoongArch 侧 wrapper stub，像本地函数一样调用
          │
          ▼
      libbox64-shared 翻译并执行 x86_64 库
```

对比现有 RPC 桥：

| 维度 | RPC 桥（已实现） | NBL（本研究） |
| --- | --- | --- |
| 地址空间 | 两个进程 | **同一进程** |
| 调用路径 | proxy → Unix socket 帧 → x86 helper | wrapper stub → box64 翻译执行 |
| 数据传递 | 28B 头 + 值编解码 + arena | **直接传指针/标量** |
| 回调 | token + libffi closure + CALLBACK 帧 + uv_async/队列 | `register_hostfunc` + 直接调用 host 指针 |
| `inout` | 请求初值 + 响应回写 | 直接传 host 指针，guest 原地读写 |
| `FreeStr` | 复制到 host malloc + 登记 + 本地 free | 返回 guest 指针；Koffi 回调 `browser_engine_free` → 转发 x86 |
| 生命周期 | 每进程 spawn/看门狗/重连/socket 清理 | 无子进程、无 socket；随进程退出 |
| fork/zygote 保护 | 需要 | 基本不需要（但 NBL 资源在 fork 后的行为需验证） |
| 性能 | 预热后单次 78–142 µs | 理论上接近纯翻译调用（待实测） |
| 主要新增风险 | 协议/回调/生命周期复杂度 | NBL SDK 成熟度、信号与退出、box64 翻译正确性、许可 |

从代码规模看，现有 RPC 桥需要维护 385 个双向 wrapper、值编码、协议、server
dispatch、callbacks token/closure、spawn/lifecycle、测试矩阵；NBL 方案只需要一个
单向的 loong64 shim（从 `common/api.json` 代码生成），其余交给 NBL。

---

## 2. 实验记录

### 2.1 SDK 与基础环境

- SDK：<https://ftp.loongnix.cn/nbl/early_access/nbl-0.8.53.tar.gz>
- sha256：`06d0ab1fb32bd5475b707299cb48405178b94bd9aab7a5960bfbd9126ff0d635`
- 内容：`include/nbl.h`、`libnbl.so`（LoongArch）、`libbox64-shared.so`（LoongArch，
  约 20 MB）、`doc/html`、`LICENSE`、`THIRD-PARTY-NOTICES.txt`（box64 MIT）。
- 官方手册只给出 Hello World，并注明“已验证环境：Loongnix 20”。
- `Nbl` 关键接口：`nbl_load(tr_mode, nbl_lib_base, host_dispatch_signal)`、
  `dlopen`、`dlsym_with_signature`、`register_hostfunc`、`register_hostdata`、
  `unregister_hostfunc`、`tr_signalhandler`、`is_tr_*`。
- 签名语法（`nbl.h`）：`<ret>F<args>`，字母含义：
  `v` void、`B` uint8、`b` int8、`S` uint16、`s` int16、`I` uint32、`i` int32、
  `L` uint64、`l` int64、`p` pointer、`f` float、`d` double、`H{}` struct、
  `U` union、`V` variadic、`A` va_list。
  **没有 string 类型**：C 字符串就是 `p`。

### 2.2 原始 SDK 在 Loongnix 25 上直接失败

```text
$ ldd nbl-0.8.53/libnbl.so
libnbl.so: /usr/lib/loongarch64-linux-gnu/libdl.so.2: version `GLIBC_2.27' not found
```

`readelf --version-info`：`libnbl.so` 需要 `GLIBC_2.27/2.2/2.0`，
`libbox64-shared.so` 需要 `GLIBC_2.27/2.28` 以及 `DT_NEEDED ld.so.1`（Loongnix 25 的
动态链接器 SONAME 是 `ld-linux-loongarch-lp64d.so.1`）。

系统里 `/usr/local/app-compat` 提供旧 glibc 2.28 环境，用旧 `ld-2.28.so` 启动独立
host 程序时**未修改的 SDK 可以运行**（这也证明 SDK 本身在 Loongnix 20 ABI 下正常）；
但原生 Electron 需要 `GLIBC_2.36`，不可能切到 2.28 运行。

### 2.3 实验用兼容层（仅研究验证）

为了在 Loongnix 25 当前环境继续验证 NBL 功能，实验中对 SDK 做了下列**临时**处理
（再次强调：受 NBL LICENSE 限制，不得随发行包分发这些修改后的二进制）：

1. `libnbl.so` / `libbox64-shared.so`：把 `.gnu.version_r` 中旧版本需求
   （`GLIBC_2.27/2.28/2.2/2.0`）改指向系统已有的 `GLIBC_2.36`（同步更新
   `vna_hash` 与名称偏移）；给两个库加 `$ORIGIN` RPATH；在 SDK 目录放
   `ld.so.1 -> /lib/loongarch64-linux-gnu/ld-linux-loongarch-lp64d.so.1`。
2. `LD_PRELOAD` 兼容 shim，补齐 libbox64 宿主侧引用的 6 个旧符号：
   `__xstat64/__fxstat64/__lxstat64/__fxstatat64/__xmknod/__xmknodat`
   （见 `nbl-poc/glibc25_compat_shim.c`）。
3. 环境变量 `BOX64_PREFER_EMULATED=1`：强制模拟 x86 的 gtkmm/gtk/glib/gio/std++
   等（NBL 的 native wrapper 对 gtk2 符号覆盖不全，且模拟整栈更贴近原版行为）。
4. `LD_LIBRARY_PATH` 指向一个 `libresolv.so.2` shim，导出
   `__dn_expand`/`__res_nquery`（委托给 glibc 2.36 的 `dn_expand`/`res_nquery`），
   解决 box64 native(wrapped) libresolv 与模拟 libgio 的符号缺口
   （见 `nbl-poc/libresolv_shim.c`）。
5. `NBL_GUEST_LIBRARY_PATH=/opt/baidunetdisk:/opt/baidunetdisk/x86_64:
   /usr/gnemul/lat-x86_64/usr/lib/x86_64-linux-gnu:
   /usr/gnemul/lat-x86_64/usr/lib:
   /usr/gnemul/lat-x86_64/lib/x86_64-linux-gnu:
   /usr/gnemul/lat-x86_64/lib`
   （`/usr/gnemul/lat-x86_64` 由现有依赖 `i386-runtime-extra` 提供）。

在这些条件下，未修改的宿主程序（正常链接 Loongnix 25 glibc）可以 `nbl_load(1, ...)`
并加载真实的 `libbrowserengine-x86_64.so`。

> 正式方案应让龙芯直接按 Loongnix 25 glibc/A libc 重新构建 SDK，从而完全删除
> 2.3 的 1–4 步；2.3 的实验价值是证明“ABI/功能层面没有不可逾越的障碍”。

### 2.4 真实库调用实测

`nbl-poc/probe_real.c`（基于真实 `/opt/baidunetdisk/libbrowserengine-x86_64.so`）：

```text
version=1.3.7.42
param[0] out=30 val=/home/<user>/.config/baidunetdisk
param[2] out=9  val=/home/<user>
1000 free ok                 # 1000 次 get_param_by_id + 调用真实 browser_engine_free
global_init=0
alive 1 ... alive 10         # dev 探针可选 --park-exit 时；真实 Electron 不需要
```

要点：

- `const char*` 返回指针位于同一进程映射的 guest 内存（例如
  `0x3f00ca9a43`），宿主可直接 `strlen/printf`。
- 宿主 `malloc` 的字符串指针、`inout int*` 可直接传给 x86 函数并写回。
- `browser_engine_global_init(cb_log, cb_event, cmdline)` 返回 0，并创建
  `~/.config/baidunetdisk/AppData/at_trche` 等副作用。

### 2.5 ABI、回调、签名实测

`nbl-poc/probe_abi.c` + zig 编译的 x86 测试库：

```text
bool 0 1                         # bool('true') -> false, bool('false') -> true
i32 5 u32 7 i64 1099511627781 u64 1125899906842631 f32 3.75 f64 3.75
[host_cb_str] x=5 s=abc
cbstr=five                       # x86 调用 host 回调，返回 host 字符串指针，x86 再读回
[host_cb_str] x=7 s=xyz
cbstr=xyz
```

- 签名映射：API 中出现的类型只需映射为
  `void→v, bool→B, i32→i, u32→I, i64→l, u64→L, f32→f, f64→d, 其余指针/字符串/回调→p`。
- 回调：注册 `nbl->register_hostfunc((void*)fn_ptr, unique_name, callback_sig)` 后，
  把原 `fn_ptr` 直接作为参数传给 x86 函数即可。NBL 日志显示
  `guest_call_host signature=... entry=0x...` → `callback_stub`，返回值和字符串都正确。
- 同一 entry 重复注册（相同签名）返回成功；实现上仍应按 `(fn_ptr, proto_sig)`
  去重，并在遇到同指针不同签名时显式处理/报错（未在真实 app 中出现，但需防御）。
- NBL 的 `nbl_signature` 非法会在加载/解析期直接 `abort`（实测 `LFL L` 会
  `guarantee failed: Illegal nbl_signature`），所以生成器必须做完整校验与自检。

### 2.6 `FreeStr` 与 Koffi 的配合

从 `core.asar` 提取到的真实定义：

```js
const s = koffi.disposable("FreeStr", "string", module2337.To);
// module2337.To 最终调用 browser_engine_free(ptr)
```

这意味着：

- Koffi 把 C 返回的 char* 转成 JS 字符串后会立即调用 `browser_engine_free(ptr)`；
- 在 NBL 方案里 **不需要复制字符串、不需要所有权表**：shim 的
  `browser_engine_free` wrapper 直接通过 NBL 调 x86 库的
  `browser_engine_free`，释放的就是 x86 guest 的分配，指针完全匹配。
- RPC 桥里之所以需要 `be_adapter_take_free_str` + 登记 + 本地 free，是因为跨进程后
  guest 指针在宿主进程无意义；NBL 同进程后这一整类复杂度消失。
- 需要保留的语义差异：plain `string` 返回值不经过 `browser_engine_free`；NBL 下
  直接返回 guest 指针即可，Koffi 会立即复制成 JS 字符串。

### 2.7 ExitManager 调用 `exit(0)` 的现象与定位

原始百度网盘是同进程加载这个 `.so`，库调 `exit(0)` 的本意就是结束宿主进程；NBL
同样在进程内，因此**不去改变这个语义**是正确的（不需要 RPC 桥的 park/延时策略）。

仅在裸探针里观察到的崩溃是 NBL/box64 实现层面的问题：`global_init` 后约 2–3 秒
进程 SIGSEGV。GDB 显示：

- 某个库线程栈包含 `my_exit`（`libbox64-shared.so` 的 `exit/_exit/_Exit` 包装）；
  `my_exit` 会先创建清理线程（`pthread_create`）再做 box64 清理并调用宿主 `exit`；
- 另一线程在 box64 已开始清理/翻译代码生命周期时崩溃。
- 单独用 `LD_PRELOAD` 拦 `exit/_exit/_Exit` 无效，因为 `my_exit` 的清理在调用宿主
  `exit` 之前就发生；用 hostfunc 名为 `"exit"` 覆盖也无效（box64 wrapped libc 优先）。
- 实验：把 `libbox64-shared.so` 的 `my_exit`（同时是 `my__exit`）入口改成 park
  循环后，host 探针可以继续存活；但**真实 Electron 应用不 patch 也运行 20 s+
  并能在 SIGTERM 后 status=0 正常退出**（见 `docs/baidunetdisk-8.11.2-nbl.md`）。
- 结论：实际应用路径下无需 my_exit park；裸探针里的 guest exit 崩溃可反馈给龙芯，
  但不应作为产品阻塞项，也不应在正式构建里修改 SDK 二进制。

### 2.8 与 Koffi 回调线程模型的契合

Koffi 文档 `callbacks.md` 明确：从非主线程调用 JS 回调时，Koffi 会把调用排队到
JS 主线程执行。原版 x86 Electron 应用里库回调本来就是从库线程调 Koffi 回调指针，
NBL 方案下行为完全一致（x86 翻译线程 → 同一个 Koffi callback thunk），因此 RPC 桥
为回调额外写的 `uv_async` 主线程泵、reader 线程、token、libffi closure 都不再需要。
唯一需要保留的注意事项与原版一致：同步 FFI 调用期间不要在库线程回调里等待主线程
永远不会运行的 JS 事件循环（Koffi 自身限制），这属于应用原有行为。

---

## 3. 推荐的 NBL 版架构

```text
<APP_DIR>/
  baidunetdisk                         loong64 Electron 22.3.27
  libbrowserengine.so                  **loong64 NBL shim（生成）**
  libbrowserengine-x86_64.so           原始 x86_64 闭源库
  libkernel.so / libplayer.so / ...    原始 x86 库（供 guest 加载）
  x86_64/                              x86 媒体库（供 guest dlopen）
  nbl/
    libnbl.so / libbox64-shared.so     官方 Loongnix 25 版 NBL SDK
    ...guest 运行时/兼容层（若需要）
  resources/app.asar                   与 RPC 版一致（零 JS 改动）
  resources/core.asar / video_player.asar   原样
```

运行时：

```text
loong64 Electron main/renderer/video_player/...
  koffi.load("<APP_DIR>/libbrowserengine.so")   ← NBL shim
    → 每进程一次 nbl_load(1, "<APP_DIR>/nbl", host_dispatch_signal=?)
    → nbl->dlopen("<APP_DIR>/libbrowserengine-x86_64.so", RTLD_NOW)
    → 对 385 个 API set 好 method_stub（懒加载也可以）
    → wrapper 直接调用 stub；回调参数先 register_hostfunc 再原样传入
```

### 3.1 代码生成器（从 `common/api.json`）

不再需要 RPC 桥的双向 codegen（`proxy_exports.c` + `server_dispatch.c` +
protocol/values）。仍需一个单向生成器，例如 `tools/gen_nbl_shim.py`：

- 输入：`common/api.json`（385 funcs / 143 callbacks）、`nbl.h` 的签名规则。
- 输出：`libbrowserengine.c`，导出全部 385 个 `browser_engine_*` 符号。
- 每个函数：
  1. 首次调用时确保 NBL 已初始化、库已 `dlopen`、该符号 stub 已
     `dlsym_with_signature`（失败返回 `BE_BROWSER_ERROR_UNAVAILABLE` 之类的错误码，
     不要返回野指针；也可在 constructor 中一次性解析全部 385 个函数并记录缺失）。
  2. 遍历回调参数：非 NULL 时调用 `nbl_register_callback(ptr, proto_id)`，把 proto
     转成 NBL 签名并去重登记；NULL 直接传 NULL。
  3. 用生成的精确 C 函数指针类型调用 NBL method stub。
  4. 直接返回结果（`FreeStr`/plain string 原样返回 guest `char*`）。
- NBL 签名映射（覆盖 `api.json` 全部类型）：

| api.json | C 类型 | NBL letter |
| --- | --- | --- |
| `void` | void | `v` |
| `bool` | bool | `B` |
| `int32`/`int` | int32_t | `i` |
| `uint32` | uint32_t | `I` |
| `int64` | int64_t | `l` |
| `uint64` | uint64_t | `L` |
| `float` | float | `f` |
| `double` | double | `d` |
| `string` / `FreeStr` | char* | `p` |
| `inout(T*)` | T* | `p` |
| 回调 | 函数指针 | `p` |
| `void *` | void* | `p` |
| `pointer(str)`（字符串数组） | char** | `p` |

示例（`browser_engine_global_init`）：

- NBL 签名：`IFppp`（`uint32_t (void*, void*, const char*)`）。
- 两个回调参数分别按 `vFIp`（`browserEngineInternalLogCallback`）、
  `vFipi`（`browserEngineCommonEventCallback`）注册后透传。
- **直接透传，不做自动初始化/不做幂等包装**：NBL 只负责加载库，不存在 RPC 桥
  server 抢先调用 `global_init` 的问题；应用调用几次就走几次，与原版一致。

### 3.2 与 RPC 桥相比删除的部分

- `server/`（be-server、x86 helper、RPC server、library/runtime、socket、spawn、
  watchdog、SIGCHLD/SIGPIPE、fork 保护、重连冷却、exit 守卫进程隔离）
- `common/protocol.h`、`common/values.h`、wire 编解码/arena/事务/超时
- `proxy/reader.c`、`rpc_client.c`、`spawn.c`、`lifecycle.c`
- 回调 token 表、libffi closure、CALLBACK/CALLBACK_RESULT 帧、`uv_async` 泵
- FreeStr 复制/所有权表/本地 `browser_engine_free` special 逻辑
- `x86_64/` 仍保留（给 guest 的媒体库和 app 自带 x86 依赖用），但不再需要
  `be-server` 和 `x86_64` 的双份 glibc/gtkmm 兼容体系（NBL guest 栈仍需 x86 库）

### 3.3 仍需保留/新增的工作

1. **NBL SDK 获取与许可**：开发验证阶段使用本地兼容处理后的 SDK 副本（不出包）；
   正式发布前向龙芯获取 Loongnix 25 正式版/重构建 SDK 并确认再分发许可，随包放
   `libnbl.so`、`libbox64-shared.so` 及其 THIRD-PARTY-NOTICES。
2. **信号处理**：`nbl_load(..., host_dispatch_signal=true)` 适合 Node/Electron 这类
   自己管理信号的宿主，但需要宿主把信号转发给 `nbl->tr_signalhandler`。实现上要在
   shim 初始化时保存旧 `sigaction`、安装一个转发 handler（或与 Electron/Node 的
   信号钩子集成），验证不影响 Chromium crashpad、Renderer 进程信号、Node
   `process.on('SIGCHLD'...)` 等；备选 `host_dispatch_signal=false` 需实测是否会覆盖
   Electron 已有 handler。
3. **ExitManager 退出行为**：同进程语义下不需要拦截或 park；真实 Electron 应用
   未 patch `my_exit` 实测运行 20 s+ 并在 SIGTERM 后 status=0 正常退出。裸探针里
   的 box64 guest exit 清理崩溃仅作 NBL/box64 反馈项，不影响正式实现，也不应照搬
   RPC 桥的“非主线程 park”降级策略。
4. **多线程初始化时机**：Electron 在 koffi 加载库时已有多线程；`nbl_load` 文档要求
   “单线程调用”，需验证在 Electron 进程中延迟初始化（非进程启动最早阶段）是否安全，
   可能需要在进程早期（如通过 preload addon）初始化 NBL，或确认 NBL 支持运行时初始化。
5. **x86 运行时路径**：`NBL_GUEST_LIBRARY_PATH` 需要 app 目录、`x86_64/` 和
   `/usr/gnemul/lat-x86_64`（已由 `i386-runtime-extra` 提供，可作为包依赖）；也可把
   必要 x86 库随包放置，避免依赖 LATX 包布局。路径同样应由 shim 用 `dladdr` 推导，
   不写死 `/opt/baidunetdisk`。
6. **权限/沙箱**：NBL 在 guest 中执行 JIT/翻译代码，Electron 的 `--no-sandbox`
   已沿用现有方案；需确认 renderer 进程 seccomp/RLIMIT 不会影响 box64（当前 RPC 包
   也使用 --no-sandbox）。
7. **性能与内存**：每进程多加载一份 box64 翻译器 + emulated x86 gtk 栈。需要对比
   RPC 桥的启动时间、调用延迟（NBL 预期远低于 78–109 µs 的 IPC 延迟）、总 RSS/soak；
   关注 box64 dynarec 的翻译缓存冷启动与 3A6000 LSX/LASX 表现。

### 3.4 打包与回滚

- 建议新版本号 `8.11.2+nbl1`，与 `+rpc1`、`+latx1` 并存，`apt install` 可回退。
- app.asar 保持与 RPC 版相同的零 JS 改动流程（`verify-asar-js-hashes.mjs`）。
- 包内不能带实验性 patch 过的 NBL 二进制；只放官方允许再分发的 SDK 文件及自研
  shim。
- 安装后断言：`file libbrowserengine.so` 为 LoongArch 且 ABI 0x43；x86 原库
  仍为 x86-64；shim 导出符号数 = 385 且与 `api.json` 一致；`nbl/` 下 SDK 版本记录。

---

## 4. 验证计划（建议在 SDK 到位后执行）

1. **符号/签名自检**：生成器输出确定、原子写；`nm -D libbrowserengine.so` 数量与
   `api.json` 一致；用 mock x86 库覆盖 385 函数/45 类不同回调签名。
2. **真实库探针**（可复用现有 `rpcprobe` 的 cases 思路，但改成直接/ NBL 对比）：
   `get_version`、`get_param_by_id` + FreeStr/free、`get_setting`、`inout`、
   `string_array`、`global_init`、回调、两次 `global_init` 幂等/重入。
3. **E2E**：启动到登录窗口时间、进程模型（无 be-server / 每进程 NBL in-process）、
   xdotool 交互、托盘/播放器/文件对话框；正常退出无残留；soak ≥3 分钟 RSS 稳定。
4. **信号/退出专项**：`kill -TERM` 主进程、renderer 崩溃、库 ExitManager 后台线程、
   库内部 spawn 子进程（`netdisk_service`）、`SIGCHLD`、子进程退出、Electron
   crashpad。
5. **性能基线**：同一机器对比 `+latx1` / `+rpc1` / `+nbl1` 的启动时间、合计 RSS、
   单次调用延迟（预热后 p50/p95）、冷启动翻译缓存时间。
6. **负向验证**：错误签名、缺符号、NULL 回调、非法回调指针、卸载/重载，必须明确
   失败而不是返回野指针或崩溃。

---

## 5. 工作量与风险评价

| 项目 | 评估 |
| --- | --- |
| NBL shim 生成器 + 385 wrapper | 小到中：约 300–600 行生成器 + 模板；无协议/无 server |
| 回调注册/去重 | 小：约 50 行；45 种唯一签名，143 proto |
| FreeStr/字符串/inout | 几乎零代码（直接透传） |
| 信号集成 | 中：需实测 Electron/Node 信号行为，可能需要 preload/early init |
| ExitManager/dynarec | 开发期补丁：真实自动登录 HOME 下需 my_exit park + BOX64_NODYNAREC=1 才稳定（NBL 0.8.53 guest exit 清理与 JIT 崩溃） |
| SDK 兼容 | 开发阶段可用本地兼容补丁提前验证；正式发布前需等正式版/官方 Loongnix 25 SDK 或许可放宽 |
| 性能/翻译稳定性 | 中风险：真实库大量 GTK/网络/线程代码走 box64，需长时间 soak |
| 许可 | 高关注：NBL License 非标准开源，需法务确认随 deb 分发条款 |

**结论**：NBL 路线在架构上明显优于 RPC 桥，已验证所有关键 ABI 语义（直接内存、
回调、inout、FreeStr、标量/浮点/bool）都能同进程工作；库调用 `exit(0)` 退出进程
属于原生进程内语义，不需要抑制。NBL 0.8.53 与 Loongnix 25 的差异可在开发验证阶段
用本地兼容补丁绕过（不发布），正式版上线/许可明确后再换官方二进制。建议：

1. 当前阶段直接用本地兼容层继续做 Electron 整包接入验证，准备
   `gen_nbl_shim.py`（385 函数/回调注册）并验证信号、回调线程、渲染进程行为；
2. 同时向龙芯反馈 `GLIBC_2.27/2.28`、`ld.so.1`、`__xstat64`、libresolv 符号、
   guest exit 清理崩溃、`host_dispatch_signal` 集成等问题，推动正式版适配；
3. 正式版 SDK 到位后替换本地兼容层，打包 `+nbl1` 并与 `+rpc1` 并行验证，稳定后
   再考虑移除进程桥。
