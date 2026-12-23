# Weft（基于 box64 自研通用 NBL 替代品，方案 A）：设计与实施步骤

> 目标：基于 MIT 许可的 **box64** 源码，独立实现一套可在 LoongArch 原生进程内
> 加载并调用 x86_64 共享库的通用 NBL 运行时，替代龙芯 NBL 0.8.53 试用版，
> 解决其许可、Loongnix 25 兼容、`my_exit` 崩溃和 dynarec 崩溃问题。
>
> 与“方案 B：面向百度网盘的专用桥”不同，方案 A 要做的是**通用基础设施**：
> 任意 C 函数签名、结构体/联合体/位域、回调、变参、多线程、信号、dlopen/dlsym
> 语义都要覆盖。

---

## 0. 目标与边界

### 0.1 交付物

```text
weft/                             仓库目录
  include/weft.h                    自研公开头文件（API 前缀 weft_）
  src/
    api/                          weft_load/unload、weft_dlopen/weft_dlsym/weft_dlerror/weft_dlinfo/weft_dlclose
    sig/                          weft signature 解析、类型 AST、ABI 分类
    stub/                         host→guest 调用桩、guest→host 回调分派
    registry/                     hostfunc / hostdata 注册表、符号回退
    signal/                       信号捕获、转发、sigreturn
    runtime/                      线程、TLS、fork/exit 策略、错误与日志
  third_party/box64/              上游 box64（MIT）+ 我们的 embedded 补丁
  tests/
    abi/                          标量/浮点/结构体/联合体/位域/变参
    callbacks/                    双向回调、重入、多线程
    loader/                       dlopen/RPATH/TLS/IFUNC/symbol version
    real/                         百度网盘 libbrowserengine 等真实库
    perf/                         dynarec/解释器性能对比
  tools/                          构建、符号校验、测试生成
  packaging/                      SDK、.deb、THIRD-PARTY-NOTICES
```

产物：

```text
libweft.so                 LoongArch64，宿主进程加载的 Weft 运行时
libweft-engine.so          LoongArch64，embedded 模式 box64 引擎（内部依赖）
include/weft.h             开发头文件
```

### 0.2 非目标（首版不做）

- 不支持 x86_64 可执行文件直接作为进程入口（这是 box64 本来的 CLI 模式，
  不属于“进程内库加载”需求）；
- 不追求支持所有 x86 指令扩展（先覆盖 SSE2/SSSE3/SSE4/AVX 常用集，
  由 box64 现有翻译器能力决定）；
- 不追求跨进程/分布式的 guest 调用；
- 不兼容龙芯 NBL 私有二进制接口细节（只兼容功能语义和必要 API 形态）。

### 0.3 许可原则

- 只基于 **MIT 许可的 box64 上游源码** 开发与修改；
- 保留 box64 的 MIT 版权声明、LICENSE 和 `THIRD-PARTY-NOTICES.txt`；
- 不复制、反编译或修改龙芯 `libnbl.so`/`libbox64-shared.so` 的二进制代码；
- `weft` 的 API 设计参考公开文档中的概念（签名语法、dlopen/dlsym 习惯），
  实现代码独立编写；
- 发布物包含我们自己的 `weft` 代码 + 修改后的 box64 源码/许可证。

### 0.4 NBL 资源位置（资料与本地参考）

开发 Weft 时可以参考现有的 NBL 试用版和本项目已经完成的验证材料，但**不要复制或
修改 NBL 二进制代码**；下面只作为行为对照和资源路径说明。

#### 官方下载 / 文档

- 产品页：<https://www.loongnix.cn/zh/api/nbl/>
- 下载列表：<https://www.loongnix.cn/zh/api/nbl/downloads/index.html>
- 使用手册：<http://docs.loongnix.cn/nbl/usage.html>
- 发行注记：<http://docs.loongnix.cn/nbl/Release_notes/list/20261022-0.8.53.html>
- SDK 0.8.53 tar.gz：
  <https://ftp.loongnix.cn/nbl/early_access/nbl-0.8.53.tar.gz>
- SDK sha256：
  `06d0ab1fb32bd5475b707299cb48405178b94bd9aab7a5960bfbd9126ff0d635`

#### 当前机器上的本地路径

| 路径 | 内容 |
| --- | --- |
| `/tmp/opencode/nbl/nbl-0.8.53.tar.gz` | 已下载的官方 SDK 0.8.53 压缩包 |
| `/tmp/opencode/nbl/nbl-0.8.53/` | 解压后的官方 SDK（已用于实验） |
| `/tmp/opencode/nbl/nbl-0.8.53/include/nbl.h` | 公开 API 头文件（`Nbl` 结构、签名语法说明） |
| `/tmp/opencode/nbl/nbl-0.8.53/include/nbl/ext/nbl_experiment.h` | 实验接口（`NblTrappedMethodOps`、`NblTranslatedPcOps`） |
| `/tmp/opencode/nbl/nbl-0.8.53/doc/html/` | Doxygen API 文档 |
| `/tmp/opencode/nbl/nbl-0.8.53/libnbl.so` | 官方 LoongArch 桥接层（仅参考行为） |
| `/tmp/opencode/nbl/nbl-0.8.53/libbox64-shared.so` | 官方 box64 shared 版（仅参考行为） |
| `/tmp/opencode/nbl/nbl-0.8.53/LICENSE` | 龙芯 NBL 许可（禁止改二进制再分发） |
| `/tmp/opencode/nbl/nbl-0.8.53/THIRD-PARTY-NOTICES.txt` | box64 等第三方声明（box64 MIT） |
| `/tmp/opencode/nbl/nbl-0.8.53/version` | 版本/构建信息（`0.8.53`） |
| `/tmp/opencode/nbl/nbl20/` | 未修改的 SDK 原始库副本（*nix 兼容实验用） |
| `/tmp/opencode/nbl-app/` | 当前 NBL dev 包的可运行目录副本（含 `nbl/`、`libbrowserengine.so`） |
| `/opt/baidunetdisk/` | 已安装的 `+nbl-dev1` 包 | 
| `/opt/baidunetdisk/nbl/` | 当前包内 NBL dev 运行时（`libnbl.so`、`libbox64-shared.so`、shims） |
| `/opt/baidunetdisk/libbrowserengine-x86_64.so` | 真实 x86_64 闭源引擎（测试目标库） |
| `/opt/baidunetdisk/libbrowserengine.so` | 当前生成的 NBL shim（loong64） |
| `/opt/baidunetdisk/libresolv.so.2`、`libresolv_real.so.2` | 当前 dev 包的 resolver 兼容层 |
| `/usr/gnemul/lat-x86_64/` | `i386-runtime-extra` 提供的 x86_64 系统运行库（guest 库搜索路径） |
| `/opt/baidunetdisk/x86_64/` | 百度网盘附带的 x86_64 媒体库（`$ORIGIN/x86_64`） |

本仓库中的既有参考实现：

| 路径 | 用途 |
| --- | --- |
| `scripts/baidunetdisk-8.11.2/nbl-poc/` | NBL 最小 ABI/回调/真实库探针（PoC） |
| `scripts/baidunetdisk-8.11.2/nbl-bridge/` | 当前百度网盘 NBL dev shim/生成器/打包脚本 |
| `scripts/baidunetdisk-8.11.2/nbl-bridge/generated/nbl_shim.c` | 现有 385 函数 wrapper 生成示例（Weft 后续可复用生成器） |
| `docs/baidunetdisk-8.11.2-nbl-research.md` | NBL 行为、兼容问题、崩溃定位记录 |
| `docs/baidunetdisk-8.11.2-nbl.md` | 当前 NBL dev 版实现与验证记录 |

说明：

- 这些 NBL 资源用于**行为对照、签名/ABI 测试和真实库回归**；Weft 的
  `libweft-engine.so` 必须从 MIT 的 box64 上游源码独立构建，不链接/复制
  `libbox64-shared.so`；
- `libnbl.so` 的 LICENSE 禁止逆向和修改二进制再分发，不能作为 Weft 的依赖或
  发行内容。

---

## 1. 总体架构

```text
宿主进程（LoongArch64，例如 Electron/Node/Python）
  │
  ├── libweft.so（我们的通用桥接层）
  │     ├── API 层
  │     │     weft_load / weft_dlsym_with_signature / weft_method_stub
  │     │     weft_dlopen / weft_dlclose / weft_dlsym / weft_dlerror / weft_dlinfo
  │     │     weft_register_hostfunc* / weft_register_hostdata / weft_unregister_hostfunc
  │     │     weft_tr_signalhandler / 扩展接口
  │     ├── 签名系统
  │     │     tokenizer + 语法解析 + 类型大小/对齐/ABI 分类
  │     ├── 调用桩
  │     │     host→guest：参数打包到 x86_64 ABI 寄存器/栈
  │     │     guest→host：从 x86_64 寄存器/栈还原并调用宿主函数
  │     ├── 回调/符号表
  │     │     gemu 符号回退、hostfunc 名字+地址注册、hostdata
  │     ├── 生命周期/线程
  │     │     TLS、pthread 包装、fork/exit 策略、错误码、日志
  │     └── 调用下层
  │
  └── libweft-engine.so（box64 改造为共享库/嵌入式引擎）
        ├── x86_64 ELF loader/relocator/dynamic linker
        ├── x86_64 解释器 + LoongArch dynarec
        ├── x86_64 pthread/TLS/signal/exit 模拟
        ├── wrapped native libs / emulated x86 libs
        └── weft_engine_* API：
              init/cleanup
              load_library / lookup_symbol / close_library
              guest_call(entry, reg_state) → reg_state（可重入）
              callback_trap_region / callback_return
              signal_dispatch
```

### 1.1 关键设计选择

1. **一个引擎上下文，单进程多库**
   - `weft` 每个进程默认一个 box64 引擎实例（可引用计数），支持多个 x86
     `.so` 同时加载和互相引用；
   - 后续若需要多隔离 guest 空间，再评估多实例；首版先保证单实例稳定。

2. **guest 与宿主共享同一虚拟地址空间**
   - 与 NBL 同理：x86 guest 指针就是宿主可直接读写的地址；
   - 必须避免 guest 的 `mmap/brk` 与宿主 Chromium/Electron 的堆冲突：
     给 guest 分配独立的地址区域（高地址/保留区），guest 系统调用由 box64
     转接到宿主内核时限制在其内存域，防止覆盖宿主映射。

3. **调用桩使用 libffi 优先，必要时自研机器码 trampoline**
   - host→guest：libffi closure 接收任意 C 签名的参数，打包成 x86_64
     寄存器/栈结构，调用 `weft_engine_call`；
   - guest→host：libffi `ffi_call` 调用宿主函数指针；
   - 若目标平台 libffi 不支持 LoongArch64 closure，则在 `stub/` 实现
     LoongArch64 调用模板发射器（小代码生成器，约 1000 行，按签名缓存）。

4. **符号解析优先级**
   ```text
   x86 guest 请求符号
     1. 本库/x86 已加载库定义
     2. NBL2 hostfunc 注册表（按名字，显式注册的宿主函数）
     3. wrapped native 库（按白名单/包装表，调用宿主库）
     4. emulated x86 依赖库（从 guest library path 加载）
     5. 失败：返回 dlerror，绝不静默返回空指针
   ```
   host data 符号用 `weft_register_hostdata` 单独处理，用于 GOT/data 重定位。

---

## 2. box64 改造步骤（核心）

上游 box64 默认是独立可执行 emulator：有自己的 `main()`、命令行参数、全局
状态和“box64 即进程”的假设。需要改造成共享库并被宿主嵌入。

### 2.1 先确定基线

1. 拉取支持 LoongArch64（LA64）的 box64 上游版本（记录 commit、版本号）；
2. 验证现有 box64 能在本机独立运行一个 x86_64 hello 程序；
3. 对比其与 NBL `libbox64-shared.so` 的功能差异，列出需要的 embedded/
   shared 能力（不复制 NBL 代码）：
   - `box64_init/cleanup`
   - 库加载/符号查询 API
   - 执行 guest 函数入口与 x86_64 寄存器上下文
   - 宿主回调派发入口
   - 信号转发入口
   - 查询 native PC → guest PC（调试/异常用）

### 2.2 构建为共享库

目标：

```sh
# 产出 libweft-engine.so（PIC），不导出内部符号污染宿主
-fPIC -shared -fvisibility=hidden
-Wl,--version-script=box64-embed.map   # 只导出 weft_engine_* 等接口
```

改造点：

- 去掉/隔离 `main()`，将初始化逻辑改成 `weft_engine_init(cfg)`；
- 全局配置/日志/内存管理从“进程唯一静态变量”覆盖为显式 `weft_engine_t*`
  或受保护的全局单例；
- 符号冲突处理：
  - box64 内部大量 `my_*` 符号、libc 包装、JIT 代码不能导出或与宿主 glibc
    冲突；
  - 使用隐藏可见性 + 独立命名空间，必要时用自定义 ELF loader 解析内部符号；
  - 对宿主 libc/libstdc++/libpthread 的依赖限制在稳定版本 API（Loongnix 25
    glibc 2.43 可直接编译，不再需要旧 `GLIBC_2.27` 符号）；
- 去掉对宿主 `LD_PRELOAD`、`LD_LIBRARY_PATH` 缓存的依赖；库搜索路径通过配置
  对象传入并在每次 `dlopen` 时显式解析；
- 线程/信号：
  - 不在库加载时抢装全局信号 handler，改为显式配置；
  - 所有线程局部状态用 `pthread_key`/`__thread` 挂在宿主线程上，支持宿主
    已有几十个线程后再初始化。

### 2.3 Embedded API 设计（草案）

```c
/* third_party/box64 改造后导出 */
typedef struct weft_engine weft_engine_t;

typedef struct {
    const char *library_paths;   /* guest x86 库搜索路径 */
    int         dynarec;         /* 0=解释器, 1=dynarec */
    int         trace;           /* 调试跟踪 */
    const char *log_path;
    int         host_dispatch_signal;
} weft_engine_config;

int  weft_engine_init(weft_engine_config *cfg, weft_engine_t **out);
void weft_engine_cleanup(weft_engine_t *e);

/* x86_64 ELF 加载 */
void *weft_engine_dlopen(weft_engine_t *e, const char *path, int mode);
void *weft_engine_dlsym(weft_engine_t *e, void *handle, const char *name);
int   weft_engine_dlclose(weft_engine_t *e, void *handle);
int   weft_engine_dlinfo(weft_engine_t *e, void *handle, int req, void *arg);
char *weft_engine_dlerror(weft_engine_t *e);

/* guest 调用：寄存器上下文由 weft 的 stub 填充 */
typedef struct weft_guest_regs {
    uint64_t gp[16];       /* rax..r15 等通用寄存器 */
    uint64_t xmm[16][2];   /* XMM0..XMM15 原始位 */
    uint64_t rip;
    uint64_t rflags;
    uint64_t stack_ptr;    /* 需要时由 engine 维护 guest 栈 */
} weft_guest_regs;

int weft_engine_call(weft_engine_t *e, void *entry, weft_guest_regs *regs);

/* 回调：x86 guest 调用一个由 weft 注册的宿主函数 */
/* guest 侧每个回调分配一个 guest trampoline，trampoline 触发 engine trap；
 * engine 回调宿主派发钩子，传入 guest 寄存器上下文和 token。 */
typedef struct {
    uint32_t token;
    weft_guest_regs *regs;      /* 可读参数、写返回值 */
} weft_callback_ctx;

typedef int (*weft_callback_fn)(weft_engine_t *, weft_callback_ctx *, void *user);
int weft_engine_set_callback_hook(weft_engine_t *e,
                                  weft_callback_fn fn, void *user);

/* 为一个参数签名生成 guest 可调用的回调 trampoline 地址 */
void *weft_engine_make_callback_trampoline(weft_engine_t *e, uint32_t token);

/* 信号 */
int weft_engine_handle_signal(weft_engine_t *e, int sig, siginfo_t *info,
                              ucontext_t *uc);
```

### 2.4 guest 内存与系统调用改造

重点处理：

- guest ELF 加载地址：保留 NBL 类似的高地址区（如 `0x3f00000000` 附近），
  避免与宿主 Electron/Chromium 的 mmap 冲突；
- guest 的 `mmap/mprotect/munmap/brk/madvise`：
  - 只允许分配在 guest 保留区或显式受控区域；
  - 禁止 `MAP_FIXED` 覆盖宿主地址空间；
  - 向宿主返回真实指针（guest 代码可直接访问）；
- 线程栈分配、TLS（x86 的 `%fs` 基址）需通过 box64 的 TLS 模拟映射到宿主
  线程，确保同进程内多线程并发调用不串 context；
- `dlopen` 的 `RTLD_GLOBAL/LOCAL/NOW/LAZY`、`RTLD_NODELETE`、`RTLD_DEEPBIND`
  语义尽量对齐 POSIX；
- x86_64 ELF 特性：TLS（initial-exec/local-exec/global-dynamic）、IFUNC
  (`R_X86_64_IRELATIVE`)、copy reloc、weak symbol、symbol versioning、
  `$ORIGIN` RPATH/RUNPATH、`DT_NEEDED` 递归加载。

### 2.5 退出与生命周期修复（当前 NBL 两个已知 bug）

1. **`my_exit`/`my__exit` 清理竞争**
   - 现状：库线程调用 x86 `exit()`，box64 清理线程与其它翻译线程竞争 SIGSEGV
     （NBL 0.8.53 实测）；
   - 自研方案：
     - guest `exit/_exit/_Exit` 默认走**干净进程退出**：直接在调用线程执行
       宿主 `exit_group(status)`，不做耗时的多线程 box64 全局销毁；
     - 或提供策略枚举：`NATIVE`（默认，exit_group）/`PARK_THREAD`（仅调试）/
       `RETURN_ERROR`；
     - `exec`/fork 后不继承父进程的退出清理任务。
2. **dynarec 生成的代码崩溃**
   - 上游源码编译带调试符号，保留 `BOX64_DYNAREC_TRACE` 和 guest PC 映射；
   - 建立可复现 crash case（用真实 `libbrowserengine` + 自动登录 HOME）；
   - 修复 translator bug；短期提供 `BOX64_DYNAREC=0` 回退开关；
   - 修复后恢复 JIT 性能。

### 2.6 wrapped vs emulated 库策略

NBL 0.8.53 的经验：默认 `native(wrapped)` 的 GTK 符号表不全，强制
`BOX64_PREFER_EMULATED=1` 后又被 native libresolv 的 `__dn_expand` 卡住。

自研实现改为**显式策略**：

```text
对每个 NEEDED 库：
  1. 查用户配置的 forced_emulated / forced_wrapped 列表
  2. 默认策略：
     - glibc/libm/libpthread/libdl/librt 等系统基础库：wrapped（映射宿主 libc）
     - X11/GL/ALSA 等系统库：可配置 wrapped 或 emulated
     - 应用目录自带 x86 库 / gtkmm 等：emulated
  3. wrapped 库符号解析失败时：
     - 先尝试宿主库真实符号（dlsym），并检查 ABI/版本；
     - 仍失败则明确报错，或回退到 emulated x86 库（可配置）
```

并提供 `weft-check-deps` 工具，启动前端检查所有未解析符号。

---

## 3. 通用签名与 ABI 系统

### 3.1 签名语法

支持与 NBL 公开文档同风格的语法（我们独立实现解析器）：

```text
<sig> ::= <ret> "F" <args>
类型：
  v B b S s I i L l p f d D     基本类型
  H{...}  struct（支持嵌套、数组如 i2）
  U{...}  union
  V       variadic（printf 风格，NULL 结束）
  A       va_list
  C1/2/3  _Complex（可选，后置）
```

解析产物：

```c
typedef struct weft_type {
    enum { NBL_T_VOID, NBL_T_INT, NBL_T_FLOAT, NBL_T_PTR,
           NBL_T_STRUCT, NBL_T_UNION, NBL_T_VAARGS, NBL_T_VALIST }
    type;
    size_t size, align;
    int is_signed;
    // struct/union: member array, offset/layout, bitfields
} weft_type;
```

### 3.2 结构体布局与位域

- 按 x86_64 SysV ABI 的 `sizeof/alignof` 计算布局；
- 检查宿主 LoongArch LP64D 布局是否一致；不一致时：
  - 由 stub 做 member-by-member 转换（深拷贝，生成代码），或
  - 明确返回 `NBL_ERR_UNSUPPORTED`，不做静默错误调用；
- 位域的 storage unit、endianness（均为小端）和跨成员 padding 要测试。

### 3.3 调用约定编组（核心难点）

需实现两套 ABI 分类：

- **宿主 LoongArch64 LP64D**：整型寄存器 `a0-a7`、浮点 `fa0-fa7`、栈；
- **guest x86_64 SysV**：`rdi,rsi,rdx,rcx,r8,r9`、`xmm0-7`、栈；
- 结构体按 SysV 规则分 `INTEGER/SSE/MEMORY`，>16B 走 MEMORY；
- 返回值 `rax/rdx`、`xmm0/xmm1`、隐藏 sret 指针；
- 变参：x86_64 `AL` 传递向量寄存器个数；`va_list` 布局与宿主不同；
- 规则实现为独立的 `abi_classify.c`，用编译生成的测试矩阵验证。

### 3.4 调用桩实现

```text
method_stub(sig, guest_addr):
  if cache[sig] exists: return it

  方案 1（首选）：libffi closure
    - 为 sig 构造 ffi_cif（LoongArch 侧类型描述）
    - ffi_closure_alloc + ffi_prep_closure_loc
    - handler(ffi_cif*, ret, args[], userdata):
        将 args[] 打包成 x86_64 guest 寄存器/栈布局
        调用 weft_engine_call(guest_addr, regs)
        将 ret 写回
  方案 2（如果 LoongArch closure 不可用）：
    - 自研 LoongArch64 小代码生成器（W^X mmap：写-改-执行权限切换）
    - 每唯一签名生成一次桩，缓存，进程退出清理
```

回调分派：

```text
weft_register_hostfunc(host_entry, name, sig):
  token = alloc_token(host_entry, sig, cif)
  生成/分配一个 guest x86_64 trampoline（触发 box64 callback trap）
  返回 token（内部保存 host_entry 与 trampoline 映射）

guest 调用 callback:
  box64 trap hook(token, guest_regs)：
     按 sig 从 guest_regs 取出参数
     ffi_call(&cif, host_entry, ret_buf, arg_ptrs)   ← 调回宿主
     将 ret_buf 写入 guest_regs 返回值位置
```

需要支持：

- 回调内重入调用其它 guest 函数；
- 多线程同时触发回调；
- 回调返回 struct/浮点/指针/字符串；
- 回调抛异常（C++ 不能跨 ABI 传播，按 C 约定返回错误/0）；
- hostfunc 按“名字”被 guest 引用时（GOT/PLT 重定位），注册表要提供
  地址/符号解析，需要构造 guest 侧可执行 stub 或让 box64 直接解析到
  callback trampoline。

### 3.5 变参

- `weft_register_hostfunc_with_callback`：宿主提供静态固定签名 + `c_entry`
  在调用时返回变参部分签名（对齐 NBL 公开文档机制）；
- `weft_register_hostfunc_with_vaargs_policy`：支持 NULL 结尾的 printf 风格；
- guest 函数调用变参时：x86_64 需要维护寄存器保存区（`va_list`），
  box64 已有部分实现，需按我们的 ABI 分类器接线并测试。

---

## 4. 符号注册表与 wrapped/emulated 库

### 4.1 注册表

```c
bool register_hostfunc(const void *entry, const char *name, const char *sig);
bool weft_register_hostfunc_with_callback(...);
bool weft_register_hostfunc_with_vaargs_policy(...);
bool weft_register_hostdata(const void *addr, const char *name);
bool weft_unregister_hostfunc(const void *entry, const char *name);
```

要求：

- 线程安全（读写锁），允许在 guest 执行期间注册/查询；
- 同名冲突：同名同签名重复注册按文档规则处理，不同签名显式报错；
- `hostfunc` 解析优先于依赖库搜索（保证应用把回调/宿主符号覆盖 guest 定义）；
- `hostdata` 只用于数据重定位，不能调用。

### 4.2 wrapped native 库

- 包装表由生成器维护（类似 box64 现有 wrapped libs）；
- 每个包装函数检查符号是否存在/版本兼容；缺符号列出清单，测试阶段阻断；
- 支持用户显式指定 `forced_wrapped`/`forced_emulated`；
- 不再依赖宿主 `LD_PRELOAD` 或修改系统库；所有 shim 放在 SDK 目录内通过
  绝对路径加载。

---

## 5. 线程、信号、fork、退出

| 主题 | 要求 |
| --- | --- |
| 宿主多线程调用 | 多线程可同时调用不同 guest 函数；每个线程有独立 guest TLS/栈；全局 engine 状态无锁竞争 |
| guest 创建线程 | x86 `pthread_create` 映射到宿主 pthread；线程退出清理与引擎/宿主兼容 |
| 回调线程 | JS/宿主回调可能从 guest 线程调用；提供可选 `uv_async`/事件循环泵或由上层处理（库本身只负责调用 host 函数） |
| 重入 | guest→host→guest 嵌套调用需保持上下文；明确栈深度/递归上限，错误可诊断 |
| 信号 | 默认不抢装 handler；`host_dispatch_signal` 模式由宿主转发到 `tr_signalhandler`；提供 `sigaction` 保存/恢复与 SIGSEGV/BUS/ILL/FPE 调试信息；不影响 Electron crashpad |
| fork/zygote | `pthread_atfork` 处理：子进程不释放父进程锁/不执行父进程资源清理；CLOEXEC fd；shutdown 只由创建者进程执行 |
| `dlclose` | 引用计数；不卸载仍被 JIT 代码缓存引用的库；清理顺序与 C++ 析构；`RTLD_NODELETE` 支持 |
| 退出 | guest `exit/_exit/_Exit` 默认直接 `exit_group(status)`（不再多线程销毁 box64 内部）；可选 park 调试；`atexit`/C++ 析构在 guest 中按原语顺序执行 |
| 崩溃诊断 | `dladdr` 推导路径、`WEFT_LOG`、`weft_engine_resolve_pc` 输出 guest ELF+偏移+符号 |

---

## 6. 实施路线图（分阶段）

### 阶段 0：仓库与基线（1–2 周）

- 建立 `weft` 仓库结构、构建系统（CMake/Make）、CI shell；
- 引入 box64 上游源码（固定 commit，MIT LICENSE）；
- 验证原生 box64 可运行 x86_64 hello；
- 产出 `libweft-engine.so` 骨架：能 `weft_engine_init` + `weft_engine_cleanup`。

**验收**：宿主 LoongArch 程序 `dlopen(libweft-engine.so)`、初始化/卸载不崩。

### 阶段 1：embedded box64 最小可用（3–5 周）

- 实现 `weft_dlopen / weft_dlsym_with_signature / weft_dlclose` 及 engine 的 dlopen 接口，加载 `libhello.so`；
- 实现 `weft_engine_call` 标量参数（int/long/pointer）及返回；
- 实现 guest 地址空间隔离、基本内存区、库搜索路径；
- 修复全局状态/冲突符号，验证无宿主 libc 冲突。

**验收**：宿主调用 x86 `int add(int,int)`、`const char *hello(void)` 正确。

### 阶段 2：通用签名解析与调用桩（3–5 周）

- 完成 `weft signature` 解析器、类型布局、ABI 分类器（标量/浮点/指针/结构体/联合体/嵌套）；
- 集成 libffi closure（或实现 LoongArch64 trampoline emitter）；
- 支持 64 位整型、`float/double/long double`、struct 按值/按指针、返回值；
- 实现 `weft_method_stub(name, sig)` 缓存与线程安全。

**验收**：自编译 x86 测试库覆盖 30+ 函数签名，宿主调用结果与原生 x86 基准逐值一致。

### 阶段 3：回调、hostfunc/hostdata 注册表（3–5 周）

- guest callback trampoline + trap hook；
- 用 libffi `ffi_call` 调用宿主任意函数指针；
- `weft_register_hostfunc*`/`unregister`/`hostdata`、名字解析回退；
- 回调重入、多线程并发、字符串/结构体返回；
- 变参（NULL 结束 + 运行时签名回调）。

**验收**：x86 库回调宿主函数（int/string/struct/float/回调中再调 guest）全部通过；多线程 10k 次无竞争崩溃。

### 阶段 4：生命周期、线程、信号、fork（4–6 周）

- guest pthread/TLS 完整映射；宿主线程任意时刻调用 guest；
- 信号转发、宿主 handler 链、crashpad 共存测试；
- `fork/zygote`、`dlclose`、`atexit`、guest `exit` 策略；
- 错误码、日志、崩溃诊断工具。

**验收**：模拟 Electron 多进程/多线程/fork/信号测试全部通过；guest `exit(0)` 行为可控且无崩溃。

### 阶段 5：真实库接入与 box64 修复（4–6 周）

- 用本运行时替换 `nbl-bridge` 的 `libnbl.so`（保留生成式 shim 接口）；
- 接入 `libbrowserengine-x86_64.so`，真实 HOME 自动登录 soak；
- 定位并修复 dynarec crash、退出清理竞争；
- wrapped/emulated 库策略完善（gtkmm/gtk/gio/resolv）；
- 与现有 `+rpc1` / NBL dev 包对比启动、功能、CPU/RSS/延迟。

**验收**：真实百度网盘在 Xorg 下启动登录页、自动登录态 60s+ 稳定、无 SIGSEGV、正常关闭/退出。

### 阶段 6：SDK 化与发布（2–4 周）

- 完善 `weft.h` 文档、ABI 版本、示例、压测；
- 构建 Loongnix 25 glibc 2.43 可复现包；不依赖系统补丁/预加载；
- 许可证与第三方声明；安全审计（guest 内存边界、信号安全）；
- 发布 SDK 与 `.deb`，并保留 `+rpc1` 回滚路径。

**验收**：干净系统安装后，独立程序 + Electron 示例均可运行；无本地二进制修补。

---

## 7. 测试与验证矩阵

| 类别 | 用例 |
| --- | --- |
| 签名解析 | 全部基本类型、无参 `Fv`、嵌套 struct、数组、union、位域、非法签名报错 |
| ABI | 整数/浮点混合、>6 整型/ >8 浮点溢出栈、>16B struct MEMORY、返回值 rax/rdx/xmm0/xmm1、隐藏 sret |
| 回调 | 42 种签名、重入、线程并发、返回 struct/string、宿主侧异常 |
| 变参 | printf 风格 `%d %s %f`、CPython 风格、NULL 终止、参数多到溢出寄存器区 |
| 加载器 | RPATH/RUNPATH `$ORIGIN`、TLS 四种模型、IFUNC、weak、symbol version、DT_NEEDED 递归、dlclose 引用计数 |
| 进程/线程 | 宿主多线程并发调用、guest pthread 创建/退出、fork zygote、SIGSEGV 捕获、SIGTERM 退出、atexit |
| 负向 | 未知符号、错签名、空回调、非法地址、重复注册冲突、越界内存（不得静默成功） |
| 真实库 | `get_version/get_param_by_id/FreeStr/global_init`、88+ 回调、自动登录 soak |
| 性能 | 单次调用延迟（预热后）、启动时间、RSS、dynarec vs 解释器 |

基准 oracle：同一测试源分别编译为 LoongArch64 原生库和 x86_64 guest 库，跑同一套
输入并比较返回值、内存副作用、回调顺序、errno；并做负向自检（故意篡改一个参数
编码必须失败）。

### 7.1 初始 Testcase 套件（阶段 0/1 起持续扩充）

目标：从最小链路开始，逐步覆盖 **加载器 / ABI / x86 指令 / 双向回调 / 线程 /
信号 / 生命周期 / 负向路径**。所有 x86_64 guest 测试库统一用 **zig** 交叉编译，
不依赖 x86_64 原生机器：

```sh
# 本机验证过 zig 0.17.1
zig cc -target x86_64-linux-gnu -shared -fPIC -O2 \
  -o tests/initial/libguest.so tests/initial/guest_*.c
file tests/initial/libguest.so     # 必须是 x86-64
```

> 约定：guest 测试库与宿主测试程序分开编译；纯算法可移植测试再用 gcc 编译一份
> LoongArch64 原生版作为 oracle，x86 专有指令/内联汇编/SSE intrinsics 用固定
> 期望值或 Python/参考值 oracle 比对。所有测试输出必须确定性、可重复、无时间
> 依赖（时间类只做范围/单调性断言）。

#### 建议目录

```text
weft/tests/initial/
  host.c                LoongArch64 宿主 runner（按 --case 分发）
  common.h              共享声明/断言宏
  guest_basic.c         最小 hello / add / FreeStr / string
  guest_isa.c           整数/标志位/转换/SSE/SSE2/SSSE3/SSE4/x87/原子/字符串/TLS
  guest_cb.c            guest → host 回调（标量/字符串/多回调/线程/重入）
  guest_abi.c           struct/union/位域/数组/浮点寄存器溢出/vaargs
  guest_dep.c           依赖库/RPATH/TLS/IFUNC/constructor/dlclose 测试
  guest_lifecycle.c     线程/fork/exit/信号
  runner.sh             编译 + 全部用例 + 负向自检 + 重复运行/资源检查
```

#### 7.1.1 基础加载与调用（阶段 0/1 冒烟）

`guest_basic.c`：

```c
const char *hello(void) { return "hello from x86_64"; }
int add(int a, int b) { return a + b; }
int host_cb_test(int x, const char *s, int (*cb)(int, const char *)) {
    return cb ? cb(x, s) : -1;
}
```

`host.c` 使用 Weft API：

```c
weft_ctx *w = weft_load(NULL);
void *h = weft_dlopen(w, "./libguest.so", RTLD_NOW);
const char *(*hello)(void) =
    (void *)weft_dlsym_with_signature(w, h, "hello", "pFv");
int (*add)(int, int) =
    (void *)weft_dlsym_with_signature(w, h, "add", "iFii");
printf("hello=%s\n", hello());
printf("add(2,3)=%d\n", add(2, 3));
weft_dlclose(w, h);
weft_unload(w);
```

期望：

```text
hello=hello from x86_64
add(2,3)=5
```

同时覆盖：

- 未知符号 `weft_dlsym_with_signature(..., "does_not_exist", "vFv") == NULL`
  且 `weft_dlerror` 非空；
- 不存在的 `.so` 路径 `weft_dlopen` 失败且不崩溃；
- 重复 `dlopen` 计数、`dlclose` 后重新加载；
- `weft_register_hostfunc` 回调（见 7.1.3）。

#### 7.1.2 x86 指令覆盖（全部用 zig 编译 guest 库）

`guest_isa.c` 使用 **zig cc -target x86_64-linux-gnu -msse4.2** 编译；关键指令
用 `volatile`/`__asm__` 防止优化消除，函数返回结果供宿主与 golden 对比。

| 类别 | 覆盖指令/行为 | 边界输入 |
| --- | --- | --- |
| 整数算术 | `add/sub/imul/mul/div/idiv/neg/inc/dec` | 0、±1、INT_MIN/INT_MAX、UINT_MAX |
| 移位/循环 | `shl/shr/sar/rol/ror/sarx/shlx` | 0、1、31、32、63、>63（x86 mask 语义） |
| 逻辑/位操作 | `and/or/xor/not/test/bt/bts/btr/btc/bsf/bsr/bswap/popcnt/lzcnt/tzcnt` | 全 0、全 1、单 bit、交错 bit |
| 符号扩展/宽乘 | `movsx/movzx/cdqe/cwd/cdq/cqo/mul/imul` 64 位 | 负数、溢出 EDX:EAX |
| 标志位与分支 | `cmp/test` + `jo/jno/jb/jae/je/jne/jbe/ja/js/jns/jp/jnp/jl/jge/jle/jg` | 溢出、进位、零、符号、奇偶 |
| 扩展浮点 | SSE/SSE2 `addss/addsd/mulss/mulsd/divss/divsd/sqrtss/sqrtsd`，`cvtsi2ss/sd`、`cvttss2si`、`cvtss2sd`、`ucomiss/ucomisd` | NaN、±Inf、-0、舍入边界 |
| 向量 SIMD | `movups/movaps`、`addps/pd`、`mulps/pd`、`pshufd/pshufb`、`punpcklbw`、`pmaddwd`、`pmin/psmax`、`packssdw/us`、`pmovzx*`、`blendv*` | 全 0/全 0xff、负数、混合 lane |
| SSE4.1/4.2 | `ptest`、`pcmpistri`、`roundss/sd`、`crc32`（若 CPU/box64 支持） | 可选子项，不支持时标记 SKIP 并记录 |
| AVX（可选） | `vaddps/vmulps/vfmadd` | 仅当 box64 支持且未崩溃时启用，结果与 scalar 一致 |
| x87/long double | `fld/fadd/fstp`、`long double` 算术/比较（volatile） | 精度/舍入模式 |
| 内存/字符串 | 非对齐 1/2/4/8 字节读写、`memcpy/memmove/memset/memcmp`、`rep movsb/stosb/cmpsb`（asm）、`strlen/strcmp` | 页边界、重叠区间、长度 0/1/4095 |
| 原子/多线程 | `lock xadd/cmpxchg`、`__atomic_fetch_add/compare_exchange`、spinlock、pthread mutex | 8 线程 × 100k 计数精确 |
| TLS | `__thread` 变量（initial-exec / local-dynamic / global-dynamic） | 多线程各自独立值 |
| 控制流 | switch 跳转表、间接函数指针、递归、`setjmp/longjmp`（guest 内） | 深度递归/错误分支 |
| 系统/库调用 | guest glibc `malloc/free/calloc/realloc`、`fopen/tmpfile`、`getpid`、`pthread_create` | 分配 100k 次；线程 join |

示例（标志位 + 原子）：

```c
#include <stdint.h>
#include <stdatomic.h>

int isa_flags(int64_t a, int64_t b) {
    /* 故意用多处比较/分支覆盖条件码 */
    if (a == 0) return 10;
    if (a < b) return 20;
    if ((uint64_t)a > (uint64_t)b) return 30;
    return 40;
}

int64_t isa_atomic_add(volatile int64_t *p, int64_t v) {
    return __atomic_fetch_add(p, v, __ATOMIC_SEQ_CST);
}
```

宿主对每个函数输入多组边界值，结果与 golden（x86 原生参考/LoongArch 参考/
预计算表）逐项比对；失败时输出 case id、输入、期望、实际，便于缩小到指令级。

#### 7.1.3 Callback 覆盖（guest → host 双向转接）

`guest_cb.c` 用 zig 编译；宿主实现多个回调并注册。必须覆盖：

| 场景 | 说明/断言 |
| --- | --- |
| 标量回调 | `int/uint32/int64/uint64/bool/float/double` 参数与返回，含 NaN/负数 |
| 字符串/指针 | `const char*` 参数、返回 `const char*`（guest 立即复制/比对）、`void*` 透传 |
| 多回调参数 | 单函数同时接收 4/8 个回调指针，按顺序调用 |
| NULL 回调 | 传 NULL 不崩溃；库内部按约定返回错误/默认值 |
| 回调重入 | host callback 内再调 guest 函数；guest 再调 host callback（嵌套 2–3 层） |
| 多线程回调 | guest 创建 8 个线程并发触发回调，总计 10k 次；host 侧计数/返回值正确 |
| 后台线程回调 | guest 后台线程延迟回调后安全返回；host 主线程继续运行 |
| 回调生命周期 | `register_hostfunc` 同指针同签名复用、不同签名冲突报错；unregister 后不再被调用 |
| 返回值/内存 | 回调返回堆/静态字符串、`inout` 指针由回调修改、struct 返回值 |
| 错误路径 | host 回调返回错误码/NULL、上层检测；不得 SIGSEGV |
| 符号名回退 | guest 通过未解析符号/PLT 触发 `weft_register_hostfunc` 按名字注册的宿主函数 |
| 变参回调 | printf 风格回调（`vFpV` 或 `weft_register_hostfunc_with_callback`） |

示例：

```c
typedef int (*cb_i_t)(int, const char *);
typedef const char *(*cb_str_t)(int32_t);
int cb_call_int(cb_i_t cb, int x, const char *s) { return cb ? cb(x, s) : -1; }
const char *cb_call_str(cb_str_t cb, int32_t code) { return cb ? cb(code) : 0; }
```

宿主验证：

```c
static int host_i(int x, const char *s) { return x * 10 + (int)strlen(s); }
static const char *host_str(int32_t code) { return code == 7 ? "seven" : "other"; }
weft_register_hostfunc(w, host_i, "test_host_i", "iFip");
weft_register_hostfunc(w, host_str, "test_host_str", "pFi");
assert(cb_call_int(host_i, 7, "ab") == 72);
assert(strcmp(cb_call_str(host_str, 7), "seven") == 0);
```

#### 7.1.4 结构体 / ABI / 变参

`guest_abi.c` 覆盖：

- 0 参数、1–8 个整数参数（第 7 个起走栈）、1–10 个浮点参数（第 9 个起走栈）；
- 整数/浮点混合参数，寄存器与栈混排；
- struct：8B、12B、16B、24B、32B、64B；嵌套 struct、数组、union、位域；
- struct 按值传参/返回（rax/rdx、xmm0/xmm1、MEMORY/sret）；
- `bool` 1 字节、`enum`、`unsigned`/`signed` 扩展；
- `inout int32/int64/bool/double*` 原地回写；
- `string`/`FreeStr` 返回与释放；
- 变参：printf 风格 `%d %s %.2f %lld`、参数溢出寄存器区、NULL 结束；
- 非法签名（如 `F`、未知字符、错误括号）返回错误且不 abort 宿主。

#### 7.1.5 加载器 / 生命周期 / 线程 / 信号 / 退出

| 场景 | 断言 |
| --- | --- |
| `DT_NEEDED` 依赖链 | `liba.so` → `libb.so` 递归加载，`$ORIGIN` RPATH/RUNPATH 正确 |
| constructor/destructor | 加载/卸载顺序和次数正确 |
| `RTLD_NOW/LAZY/LOCAL/GLOBAL/NODELETE` | 符号可见性/重定位时机符合预期 |
| TLS / IFUNC / weak | TLS 四模型、IFUNC 解析、未定义 weak 符号为 0 不崩 |
| `dlclose` 引用计数 | 重复 dlopen/dlclose 不提前卸载，再次加载可用 |
| 多线程并发 | 8 宿主线程并发调用 guest 同一/不同函数，结果正确无锁死 |
| guest pthread | guest 创建/join 100 个线程；线程退出清理无崩溃 |
| 重入/递归 | guest→host→guest 嵌套调用保持状态 |
| `fork` | 子进程不执行父进程清理/不破坏父进程；父进程继续调用正常 |
| 信号 | 宿主 SIGUSR1/SIGTERM handler 不被覆盖；guest 内 `raise(SIGUSR1)` 行为可控 |
| guest `exit/_exit/_Exit` | 在子进程 fork 后调用，退出状态正确、无 SIGSEGV（回归 `my_exit` 清理竞态） |
| 崩溃诊断 | guest 故意空指针/非法地址（子进程）产生可读 guest PC/ELF 偏移日志，宿主不受影响 |

#### 7.1.6 负向与稳定性

- 未知符号、缺失库、非法签名、NULL 指针、错误回调指针、重复注册冲突、unload 后调用；
- 以上用例必须返回明确错误或安全退出，不得返回野指针/静默成功；
- 每个 case 由 `runner.sh` 检查：
  - 退出码/输出匹配 golden；
  - 进程症状：无 core/SIGSEGV/SIGBUS/SIGILL/SIGPIPE；
  - 无多余子进程/无新增 socket/fd（对比 before/after `/proc/self/fd`）；
  - 重复运行 100 次无崩溃、无泄漏趋势（RSS 不持续增长）；
  - `BOX64_DYNAREC=0` 与 `BOX64_DYNAREC=1`（dynarec 修复后）两种模式都跑；
  - 负向自检：runner 故意篡改一个期望值/一个参数编码，必须能报 FAIL（证明
    oracle 不是永远通过）。

#### 运行示例

```sh
cd weft
# 编译 x86 guest 测试库（全部用 zig）
zig cc -target x86_64-linux-gnu -shared -fPIC -O2 -msse4.2 \
  -o tests/initial/libguest.so \
  tests/initial/guest_basic.c \
  tests/initial/guest_isa.c \
  tests/initial/guest_cb.c \
  tests/initial/guest_abi.c \
  tests/initial/guest_lifecycle.c

# 编译宿主 runner（LoongArch gcc）
gcc -std=c11 -O2 -Iweft/include \
  tests/initial/host.c -Lweft/build -lweft \
  -Wl,-rpath,'$ORIGIN/../../build' -o tests/initial/host

# 运行全部 case（runner 内部逐 case fork 隔离，便于捕获崩溃）
./tests/initial/host --all tests/initial/libguest.so

# 分项调试
./tests/initial/host --case basic tests/initial/libguest.so
./tests/initial/host --case isa tests/initial/libguest.so
./tests/initial/host --case callbacks tests/initial/libguest.so
./tests/initial/host --case abi tests/initial/libguest.so
./tests/initial/host --case lifecycle tests/initial/libguest.so
./tests/initial/host --case negative tests/initial/libguest.so
```

期望输出格式固定（便于机器比对）：

```text
[PASS] basic.hello = hello from x86_64
[PASS] basic.add(2,3) = 5
[PASS] isa.flags = 20
[PASS] isa.simd_pmul = ...
[PASS] cb.int = 72
[PASS] cb.str = seven
[PASS] cb.threads = 10000
[PASS] abi.struct32 = ...
[PASS] lifecycle.dlclose_reload = ok
[PASS] negative.unknown_symbol = NULL
SUMMARY: 128 passed, 0 failed, 0 skipped
```

#### 验收标准

- 宿主是 LoongArch64；所有 guest `.so` 为 x86-64 且由 `zig` 构建；
- 同进程执行，无 `latx-x86_64` 子进程/无 helper 进程；
- 基础调用、指令/ISA、回调（含线程/重入/多回调）、结构体/变参、加载器、
  fork/信号/退出、负向路径全部通过；
- `exit` 回归用例在子进程/线程下均无 SIGSEGV；
- 每种模式重复 100 次无崩溃、无 fd/socket/子进程泄漏；
- runner 负向自检能正确报 FAIL（防止测试永远通过）。

---

## 8. 人力与风险估算

### 8.1 估算

- 1 名熟悉 box64/ELF/ABI 的工程师：
  - 最小可运行 PoC（hello + 标量调用）：约 **4–6 周**；
  - 覆盖结构体/回调/多线程/信号的可交付通用 NBL：约 **5–8 个月**；
  - 加上真实百度网盘验证与 dynarec 修复：约 **8–12 个月**。
- 2 名工程师（1 人 box64/加载器/线程，1 人 ABI/stub/测试）：可压到约 **5–7 个月**。

### 8.2 风险与缓解

| 风险 | 级别 | 缓解 |
| --- | --- | --- |
| box64 shared 化引起宿主符号/TLS/libc 冲突 | 高 | 隐藏符号、版本脚本、独立命名空间；先做非 Electron 小宿主验证 |
| guest 内存与宿主 Chromium 地址空间冲突 | 高 | 固定 guest 保留区 + mmap 包装边界检查；测试 ASLR 多次 |
| 信号与 Electron crashpad 冲突 | 高 | 默认不安装 handler；显式转发；独立 signal 测试矩阵 |
| dynarec 生成代码 bug | 高 | 保留解释器回退 `BOX64_DYNAREC=0`；带符号构建 + guest PC 映射；先修真实 case |
| 结构体/变参 ABI 边界错误 | 中高 | 差异化 oracle 测试：构造成千上万个随机签名/值，跑对照；负向自检 |
| libffi 不支持 LoongArch64 closure | 中 | 备选自研 LoongArch64 trampoline emitter；接口层隔离 |
| wrapped 库符号覆盖不全 | 中 | 强制符号清单检查、可切 emulated、启动自检 |
| 性能回归（解释器模式 CPU 280%） | 中 | 修 dynarec 后恢复 JIT；缓存 stub/JIT block；压测 |
| 时间/人力不足 | 中 | 先做方案 B 专用桥保底，方案 A 分阶段推进，复用 `nbl-bridge` 生成器与测试 |

---

## 9. 与现有工程的关系

- 现有 `scripts/baidunetdisk-8.11.2/nbl-bridge/` 的：
  - `tools/gen_shim.py`（385 包装函数生成）可继续使用，只需把 `nbl_runtime.c`
    底层从 NBL 换为 `weft` API；
  - `packaging/repack-nbl.sh`、`tests/smoke.sh` 可复用；
- 自研 NBL 的完成标志：把 `nbl-bridge` 的 `nbl/` 目录从龙芯 NBL SDK 换成我们
  自己的 `libweft.so` + `libweft-engine.so`，现有 shim 不改业务逻辑即可运行；
- 在此之前，现有 `+nbl-dev1`（`my_exit` park + `BOX64_DYNAREC=0`）作为开发验证
  版本继续使用；+rpc1 作为生产回退。
