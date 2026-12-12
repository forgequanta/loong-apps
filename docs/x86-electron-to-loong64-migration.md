# 把 x86 Electron 应用迁移到 loong64：通用方法与实践

> 来源：百度网盘 8.11.2（Electron 22.3.27 + 闭源 x86_64 `libbrowserengine.so`）
> 的完整迁移实践。本文只保留**可复用到其它应用**的方法、代码与踩坑结论。
>
> 配套真实工程：
> `scripts/baidunetdisk-8.11.2/rpc-bridge/`、
> `docs/baidunetdisk-8.11.2-libbrowserengine-rpc-bridge.md`、
> `docs/rpc-bridge/ACCEPTANCE.md`。

---

## 0. 先做判断：能不能直接换 Electron？

迁移的核心问题不是“Electron 有没有 loong64 版本”，而是：

> **应用进程里有没有“只有 x86_64 二进制”的东西？**

按这个顺序排查：

| # | 检查项 | 方法 | 结论 |
| --- | --- | --- | --- |
| 1 | Electron 运行时 | `file` 主程序 | 换成 loong64 构建即可 |
| 2 | `.node` 原生插件 | 解包 `app.asar`，`find -name '*.node'` | 换预编译 / 重编 / 写兼容 addon |
| 3 | `koffi`/`ffi-napi` 直接加载的 `.so` | 运行时 mock 抓取（首选，见 2.4） | 有 loong64 替换最好，否则 RPC 桥 |
| 4 | 打包里的 x86 helper / 服务 | `file` 所有 ELF | 保留 x86，放 LATX 子进程 |
| 5 | 业务闭源库 | `file` + `readelf -d` | 无源码 → 进程隔离 + RPC |

**经验结论**：

- 纯 JS + 开源原生插件的应用：换运行时 + 重编插件即可，属于标准移植。
- 有闭源 x86 `.so`、且它被**进程内** `dlopen`：x86 代码无法进入 loong64 进程，
  必须**进程隔离**。此时有两条路：
  1. **整包 LATX 兜底**（最快，性能损失大，但可用）；
  2. **原生 Electron + x86 helper 子进程 + RPC 桥**（本文，性能最好）。
- 判断 RPC 桥是否值得做：闭源库的 API 规模、回调数量、是否有跨进程不可传的东西
  （窗口句柄、共享内存指针、文件描述符语义、`fork()` 语义）。

### 0.1 情况 A：进程里没有 x86-only 二进制（最省事）

如果排查结果满足：

- 没有需要 `dlopen` 的 x86 `.so`；
- 所有 `.node` 都有源码或 loong64 预编译；
- 没有随包分发的 x86 helper / CLI（自带的 ffmpeg、更新器、后台服务等）。

那么**不需要 RPC 桥**，迁移退化成普通的“换运行时 + 重编插件”：

```text
1. 换 loong64 Electron 及其自带媒体库（libffmpeg/libEGL/...）
2. 原生插件：预编译替换 / node-gyp 重编到原路径
3. 重打包 app.asar（默认零 JS 改动，逐文件 hash 校验）
4. 跑起来，修系统依赖与加载路径
5. 打包
```

改动范围小，性能是纯原生（没有 IPC 与协议开销），
也不需要本文第 6 章的任何机制（协议、codegen、回调桥、生命周期、退出拦截）。

仍有 4 类问题需要处理：

| 类别 | 说明 |
| --- | --- |
| Electron 版本/API 差异 | loong64 构建可能落后几个版本，注意 `contextIsolation`、`webContents` API 变化 |
| 插件 ABI | NAN 插件要按 Electron 头文件重编；N-API 插件跨版本更稳；注意 ABI 0x43（新世界） |
| 隐藏的 x86 可执行文件 | `spawn` 的 ffmpeg、更新器、扫描服务、`node_modules/.bin` 里的预编译文件 |
| 系统依赖 | GTK/NSS/ALSA 等包名在目标发行版可能带 `t64` 后缀 |

**别漏查隐藏的 x86**：

```bash
# 所有随包分发的 ELF，而不仅是 .so
find app-src -type f -perm -u+x -exec sh -c '
  file -b "$1" | grep -q ELF && printf "%-60s %s\n" "$1" "$(file -b "$1" | cut -d, -f1-2)"
' _ {} \;

# node_modules 里的预编译二进制（.node / .exe / 无扩展名）
find app-src/node_modules -type f \( -name '*.node' -o -name '*.exe' -o -name '*.bin' \) -print
```

只要上面输出里出现 `x86-64` 且没有源码/替代品，就回到本文的 RPC 桥路线。

---

## 1. 迁移路线图

```text
阶段 A  盘点              asar 解包、ELF 架构、动态依赖、API 表
阶段 B  运行时替换        loong64 Electron + 资源文件
阶段 C  原生插件          koffi / uiohook / panel-window / 自定义 addon
阶段 D  app.asar 重打包   零 JS 改动 + 逐文件 hash 校验
阶段 E  闭源库 RPC 桥     协议、codegen、回调、生命周期
阶段 F  验证             等价性工具 + E2E + soak + 性能
阶段 G  打包              deb、依赖、RPATH、回滚
```

每个阶段都可以独立验证，不要等全部做完才第一次启动。

---

## 2. 阶段 A：盘点

### 2.1 解包 asar

```bash
npx @electron/asar list resources/app.asar  > app.list
npx @electron/asar extract resources/app.asar app-src
npx @electron/asar extract resources/core.asar core-src
```

### 2.2 找所有原生模块

```bash
find app-src -name '*.node' | while read f; do
  printf '%-70s ' "$f"; file -b "$f" | cut -d, -f1-2
done
```

Linux 实际会加载的才算数（Windows/macOS 的 `.node` 不用管）。

### 2.3 找闭源库和依赖

```bash
for f in *.so*; do
  echo "== $f"
  file -b "$f" | cut -d, -f1-2
  readelf -d "$f" | grep -E 'NEEDED|RPATH|RUNPATH'
done
```

重点看：

- `NEEDED` 里有没有系统库（gtkmm、gtk-x11、libffi…）→ 决定是否要自带兼容库；
- 有没有 `RPATH` → 决定 `LD_LIBRARY_PATH` / `$ORIGIN` 策略；
- `libplayer` 类媒体库通常只依赖 X11 → 跨进程窗口可行性高。

### 2.4 抓 API 表（关键）

如果闭源库通过 koffi/ffi 声明接口，**不要手抄**，用 mock 运行时抓：

```js
// tools/mock-koffi.js —— 记录所有 func/proto 声明，其它成员返回安全桩
const calls = [];

function plain(v) {                       // 类型对象 -> 可序列化名字
  if (typeof v === 'string') return v;
  return (v && v.name) || String(v);
}

function record(kind, name, ret, args) {
  calls.push({ kind, name, ret: plain(ret), args: normalize(args) });
  return { name };                       // proto 对象的最小替身
}

function makeProxy() {
  return new Proxy(function () {}, {
    get(_t, prop) {
      if (prop === '__calls') return calls;      /* 注意：必须显式返回，别被通用桩吞掉 */
      if (prop === 'func') return (name, ret, args) => {
        record('func', name, ret, args);
        return function () { return 0; };   // 调用直接返回 0
      };
      if (prop === 'proto') return (name, ret, args) => record('proto', name, ret, args);
      if (prop === 'pointer') return (x) => x;
      if (prop === 'register') return () => ({});
      if (prop === 'load') return () => makeProxy();
      if (prop === 'sizeof') return () => 8;
      if (prop === 'decode' || prop === 'encode') return () => undefined;
      if (prop === 'address') return () => 0;
      if (prop === 'out' || prop === 'inout') return (x) => x;
      // 未知成员：返回一个“万能函数”，避免业务代码在加载期就抛错
      return () => 0;
    },
    apply() { return 0; },
  });
}

// normalize(): 把 koffi 的类型对象变成可序列化的名字，避免 JSON 循环引用
function normalize(args) {
  if (args == null) return [];
  try {
    return JSON.parse(JSON.stringify(args, (k, v) =>
      (v && typeof v === 'object' && v.name) ? v.name : v));
  } catch {
    return [String(args)];               // 实在序列化不了就退化成字符串
  }
}

module.exports = makeProxy();
module.exports.__calls = calls;
```

```js
// tools/mock-hook.js —— 只替换 koffi，其余模块照常加载
const Module = require('module');
const orig = Module._load;
const mock = require('./mock-koffi');
Module._load = function (request, parent, isMain) {
  if (request === 'koffi') return mock;
  return orig.apply(this, arguments);
};
process.on('exit', () => {
  require('fs').writeFileSync('api-capture.json',
    JSON.stringify(mock.__calls, null, 1));
});
```

```bash
node -r ./tools/mock-hook.js ./dist/electron/entry.js
# 仍可能因为 electron API 缺失而中断：再 mock electron（app/dialog/...）
# 或用 Module._load 只放行目标 bundle，逐个文件抓取
```

> 压缩后的 bundle 常常是单行几百 KB 到几 MB。**不要**在上面做宽泛正则
> （慢且容易误匹配）；运行时 mock 是主方法。目标 bundle 需要 DOM/app 状态时，
> 可只 require 定义绑定的那个模块（webpack module id）。

得到 `funcs` / `protos` 后生成稳定 ID（如 FNV-1a），作为协议和 codegen 的输入。
本项目最终是 **385 函数 / 143 回调原型**。

> 如果业务用 `koffi.pointer()` / `koffi.out()` / `koffi.inout()` 包装类型，
> mock 里要**保留这层信息**（例如返回 `{ kind:'ptr', of:... }`），
> 否则生成的参数会丢 `*`，codegen 出来的签名就不对。上面的桩为了简洁
> 直接返回了原值，只适合“先抓名字和原型”的第一步。

> 注意：同名函数在不同 bundle 里签名可能不同。必须**报错并人工确认**，
> 不能静默覆盖。

---

## 3. 阶段 B：替换 Electron 运行时

### 3.1 文件替换清单

保留 x86 侧的原生库，替换 Electron 自己的文件：

```text
主程序（改名为应用名）
chrome_100_percent.pak  chrome_200_percent.pak  resources.pak
icudtl.dat  snapshot_blob.bin  v8_context_snapshot.bin
chrome-sandbox  chrome_crashpad_handler  locales/  version
libffmpeg.so  libEGL.so  libGLESv2.so  libvulkan.so.1  libvk_swiftshader.so
vk_swiftshader_icd.json
```

**必须替换** `libffmpeg.so` 等媒体库：如果根目录留着 x86 版本，loong64
Electron 会报 `libffmpeg.so: cannot open shared object file`（实际是架构不匹配）。

**同名冲突**：`libplayer` 之类的 x86 媒体库可能 `dlopen("libEGL.so")`，
所以把 x86 版 Electron 媒体库放进 `x86_64/` 子目录，只给 helper 用：

```text
APP_DIR/
  baidunetdisk            # loong64 Electron
  libffmpeg.so            # loong64
  libEGL.so               # loong64
  x86_64/
    libEGL.so             # x86，helper 的 LD_LIBRARY_PATH 优先
    libGLESv2.so
    libvulkan.so.1
```

### 3.2 路径不能写死

运行时不要假设 `/opt/xxx`。用 `dladdr` / `app.getPath('exe')` 推导：

```c
#define _GNU_SOURCE 1
#include <dlfcn.h>
#include <limits.h>
#include <libgen.h>
#include <stdio.h>
#include <string.h>

/* 用一个导出函数取地址，避免被优化/内联；APP_DIR = 当前 .so 所在目录 */
__attribute__((visibility("default"))) int be_app_dir_probe(void) { return 0; }

static int app_dir(char *out, size_t cap) {
    Dl_info info;
    char tmp[PATH_MAX];
    char *dir;

    if (!dladdr((void *)&be_app_dir_probe, &info) || !info.dli_fname) return -1;
    if (snprintf(tmp, sizeof tmp, "%s", info.dli_fname) >= (int)sizeof tmp) return -1;

    dir = dirname(tmp);                 /* 可能返回 "/" 或 "." */
    if (!dir) return -1;
    if (snprintf(out, cap, "%s", dir) >= (int)cap) return -1;
    return 0;
}
```

环境变量覆盖（便于测试/特殊安装）：

```text
APP_DIR / BE_SERVER_PATH / BE_LIB_PATH / BE_X86_LIB_DIR / BE_SOCKET_DIR
```

优先级：**显式环境变量 > dladdr 推导 > 当前目录（仅测试）**。

---

## 4. 阶段 C：原生 Node 插件

按“改动最小、最可维护”排序：

| 情况 | 做法 |
| --- | --- |
| 已有 loong64 预编译（如 koffi） | 只放二进制到它期望的路径 |
| 开源、构建简单（uiohook、panel-window） | 用 Electron 头文件重编到原路径 |
| 小而闭源、导出函数少 | 写等价 N-API addon |
| 实在不行 | JS stub（必须记录降级） |

### 4.1 koffi：只加二进制，不改 JS

koffi 的 `index.js` 通常已有 `linux_loong64` 分支；把预编译的
`koffi.node` 放到：

```text
node_modules/koffi/build/koffi/linux_loong64/koffi.node
```

重打包时 `--unpack '*.node'` 即可，`index.js` 一个字都不改。

### 4.2 重编开源插件

```bash
npm_config_runtime=electron \
npm_config_target=22.3.27 \
npm_config_disturl=https://electronjs.org/headers \
npm_config_arch=loong64 \
node-gyp rebuild
```

在插件源码目录执行（确保有 `binding.gyp`/`package.json`）。
编完放回原来的 `build/Release/*.node` 路径。

### 4.3 闭源小插件：写兼容 addon

例如只导出 `BetterCompare` 的排序插件：

```c
#define _GNU_SOURCE 1
#include <node_api.h>
#include <string.h>

#define STR_CAP 4096

static napi_value BetterCompare(napi_env env, napi_callback_info info) {
    size_t argc = 2;
    napi_value argv[2], out;
    char a[STR_CAP], b[STR_CAP];
    size_t la = 0, lb = 0;

    if (napi_get_cb_info(env, info, &argc, argv, NULL, NULL) != napi_ok || argc < 2)
        return NULL;

    /* 第 4 个参数是缓冲区大小，最后一个是“实际写入长度”的输出参数 */
    if (napi_get_value_string_utf8(env, argv[0], a, sizeof a, &la) != napi_ok)
        return NULL;
    if (napi_get_value_string_utf8(env, argv[1], b, sizeof b, &lb) != napi_ok)
        return NULL;

    /* 注意：超过 STR_CAP-1 会被截断；需要完整语义就用两遍法先取长度再分配 */
    int r = strverscmp(a, b);          /* 先确认原实现的比较语义 */
    if (napi_create_int32(env, r, &out) != napi_ok) return NULL;
    return out;
}

static napi_value Init(napi_env env, napi_value exports) {
    napi_value fn;
    napi_create_function(env, "BetterCompare", NAPI_AUTO_LENGTH,
                         BetterCompare, NULL, &fn);
    napi_set_named_property(env, exports, "BetterCompare", fn);
    return exports;
}
NAPI_MODULE(NODE_GYP_MODULE_NAME, Init)
```

```python
# binding.gyp
{
  "targets": [{
    "target_name": "native-util",
    "sources": ["native-util.c"]
  }]
}
```

```bash
# 产出 build/Release/native-util.node，放回 bindings 能找到的原路径
npm_config_runtime=electron npm_config_target=22.3.27 npm_config_disturl=https://electronjs.org/headers npx node-gyp rebuild
```

**验证方式**：用 LATX 跑一个 x86_64 Node，加载原始 addon 生成 fixture，
再让新 addon 跑同一批输入逐值比较（错误信息也要比）。

---

## 5. 阶段 D：重打包 app.asar（默认操作）

原则：**默认零 JS 改动**。只有确有必要时才改，且必须记录。

```bash
# 1) 复制解包树，替换 .node
cp -a app-src app-stage
# ... 放入 loong64 的 .node ...
# 2) 重打包，原生模块解包
npx @electron/asar pack app-stage resources/app.asar \
  --unpack '*.node' --unpack-dir node_modules/windows-quiet-hours
```

### 5.1 逐文件 hash 校验（必做）

不要只比较 asar 的 hash。写脚本对**每个 `.js`** 比对：

```python
# verify_js_hashes.py <original-tree> <repacked-tree>
import hashlib, os, sys

def js_hashes(root):
    out = {}
    for dp, _, fs in os.walk(root):
        for f in fs:
            if f.endswith('.js'):
                p = os.path.join(dp, f)
                out[os.path.relpath(p, root)] = hashlib.sha256(
                    open(p, 'rb').read()).hexdigest()
    return out

old, new = js_hashes(sys.argv[1]), js_hashes(sys.argv[2])
changed = [k for k in old if k in new and old[k] != new[k]]
missing = [k for k in old if k not in new]
added   = [k for k in new if k not in old]
print(f"js files: {len(old)} changed: {len(changed)} "
      f"missing: {len(missing)} added: {len(added)}")
sys.exit(1 if changed or missing else 0)
```

用法：分别解包原包与新包（或直接对解包目录和新 asar 的解包结果），
`python3 verify_js_hashes.py old-tree new-tree`。

本项目实测 31,367 个 `.js`，0 变化；只替换 3 个 `.node`、新增 1 个 koffi 二进制。

### 5.2 更新/完整性检查

Electron 应用常有“asar 完整性/自动更新”逻辑。要确认：

- 启动时不会因为 asar 被重打包而拒绝启动；
- 自动更新不会把重打包的 asar 覆盖回 x86 版本（必要时禁用更新）。

---

## 6. 阶段 E：闭源 x86 库的 RPC 桥

这是本方法的核心。目标：

```text
loong64 进程
  └── 代理 libfoo.so（导出与原库同名同签名的函数）
        └── Unix socket（0600，长度前缀帧）
              └── x86_64 helper（LATX 运行）
                    └── dlopen 真正的 libfoo.so
```

### 6.1 为什么不能“同进程加载”

x86_64 共享库不能映射进 loong64 进程；`dlopen` 会直接失败。
所以必须至少两个进程，且 API 边界要完整重建。

### 6.2 协议设计（可直接复用）

固定 28 字节头 + 定长/变长值编码：

```c
#pragma pack(1)
typedef struct {
    uint32_t magic;        /* 0x42454E31 = "BEN1" */
    uint16_t version;
    uint16_t type;         /* REQUEST/RESPONSE/CALLBACK/CALLBACK_RESULT/ERROR */
    uint32_t flags;        /* NO_REPLY 等 */
    uint64_t request_id;
    uint32_t fn_id;        /* 函数 ID；CALLBACK 时是 token 低 32 位 */
    uint32_t payload_len;  /* 最大 16 MiB */
} be_msg_header;
```

payload：

```text
REQUEST          u32 argc + values
RESPONSE         i32 status + ret value + inout values
CALLBACK         u64 token + u32 proto_id + u32 argc + values
CALLBACK_RESULT  u64 token + i32 status + value
ERROR            i32 status + detail
```

值类型至少覆盖：

```text
i32 u32 i64 u64 bool f32 f64 string bytes ptr string_array free_str
```

要点：

- 字符串**按长度传输**（二进制安全），不要只靠 NUL；
- `f32/f64` 按 IEEE 位模式比较，NaN/Inf/-0 要一致；
- `inout` 参数要带“请求初值 + 响应回写值”；
- `free_str` 与普通 `string` 的所有权必须显式区分（见 6.6）。

### 6.3 代码生成：不要手写 385 个 wrapper

从 `api.json` 生成两侧代码。**必须导出全部函数**：koffi 按名字绑定，
少一个符号就会在 `koffi.load()` 时直接失败。生成后自检：

```bash
# 换成你自己的符号前缀；数量必须等于 API 表的函数数
nm -D libfoo.so | grep -c ' browser_engine_'
```

下面是**伪代码**（省略了 status/inout/FreeStr 的解码细节）：

```python
# gen_exports.py（核心思路，非完整实现）
for fn in api["funcs"]:
    ret = ctype(fn["ret"])
    args = ", ".join(f"{ctype(a)} a{i}" for i, a in enumerate(fn["args"]))
    print(f"{ret} {fn['name']}({args}) {{")
    print(f"    be_value argv[{len(fn['args'])}];")
    for i, a in enumerate(fn["args"]):
        if a["kind"] == "callback":
            print(f"    void *fp = (void*)a{i};")
            print(f"    argv[{i}] = be_value_u64(be_callbacks_token_for(fp, {a['proto']}));")
        elif a["kind"] == "inout":
            print(f"    argv[{i}] = be_value_inout_{a['type']}(a{i});")
        else:
            print(f"    argv[{i}] = {encode_expr(a)};")
    print(f"    return decode_ret(be_client_call({fn['fn_id']}, argv, {len(fn['args'])}));")
    print("}")
```

生成器要求：

- 输出**确定性**（按 ID 排序、无时间戳）；
- **原子写**（临时文件 + rename + flock），避免并行编译读到半个文件；
- `check_symbols.py` 校验导出数量与 API 表一致；
- 未知类型生成“返回错误码”的 stub，不丢函数、不返回野指针；
- 返回值为 `free_str` 时要把库指针复制后释放，`string` 用线程局部缓存；
- `inout` 要把初值放进请求，并在响应里回写同一个变量；
- 非 0 status 时不要解码返回值（服务端可能根本没写）。

### 6.4 回调：token + 闭包 + 主线程

- 代理侧把函数指针注册为 **u64 token**，请求里只传 token；
- helper 侧用 **libffi closure**（或生成的 trampoline）把 token 变回真实函数指针；
- 回调触发时发 `CALLBACK`；代理 **reader 线程只负责收帧和排队**，
  真正调用原函数指针要在 JS 线程执行（下一段）。

**koffi/Node 回调必须回到 JS 线程**。不要直接在 reader 线程调 koffi，
用 libuv 把任务投递到主循环：

```c
/* proxy 侧：用 libuv async 把回调泵到 JS 线程 */
#define _GNU_SOURCE 1
#include <dlfcn.h>
#include <stddef.h>   /* max_align_t */
#include <string.h>   /* memset */

typedef void  uv_loop_t;
typedef void (*uv_async_cb)(void *);
typedef uv_loop_t *(*uv_default_loop_fn)(void);
typedef int  (*uv_async_init_fn)(uv_loop_t *, void *, uv_async_cb);
typedef int  (*uv_async_send_fn)(void *);

/* uv_async_t 对本 .so 不透明；libuv 只要求调用方提供一块足够大的存储。
 * 用 max_align_t 对齐的字节块，比任何 64 位目标上的 uv_async_t 都大。 */
static union {
    max_align_t align;
    unsigned char bytes[1024];
} g_uv_storage;
static int (*g_uv_send)(void *);
static int g_uv_ok;

/* 在 JS 线程（dlopen 我们的那个线程）里执行 */
static int uv_bootstrap(void) {
    uv_default_loop_fn loop_fn =
        (uv_default_loop_fn)dlsym(RTLD_DEFAULT, "uv_default_loop");
    uv_async_init_fn init_fn =
        (uv_async_init_fn)dlsym(RTLD_DEFAULT, "uv_async_init");
    g_uv_send = (uv_async_send_fn)dlsym(RTLD_DEFAULT, "uv_async_send");
    if (!loop_fn || !init_fn || !g_uv_send) return -1;
    uv_loop_t *loop = loop_fn();
    if (!loop) return -1;
    memset(&g_uv_storage, 0, sizeof g_uv_storage);
    if (init_fn(loop, (void *)&g_uv_storage, on_uv_async) != 0) return -1;
    g_uv_ok = 1;
    return 0;
}

/* reader 线程 */
if (g_uv_ok) {
    queue_push(cb);
    g_uv_send((void *)&g_uv_storage);
} else {
    /* 纯 C 测试环境：直接内联调用 */
    invoke(cb);
}
```

`on_uv_async` 在 JS 线程运行，负责把队列里的回调逐个 `invoke()`；
它必须非阻塞，且不能递归调用 `uv_async_send`。`uv_bootstrap()` 放在
`.so` 的 constructor 里即可（constructor 在 `dlopen` 的线程执行）。

> 两种实现都可以：
> 1. 能加 libuv 头文件时，直接 `#include <uv.h>` 并链接（Electron/Node 导出符号）；
> 2. 不能加时，用上面的 `dlsym + 调用方存储块`。第 2 种不依赖构建期头文件，
>    但存储块要足够大且对齐——这属于“已知的务实折中”，不是标准做法。

Electron 与 Node 都导出 `uv_async_init`/`uv_async_send`/`uv_default_loop`，
`nm -D` 可直接确认。

**重入**：JS 回调里可能同步再调用库函数。要允许“回调等待期间继续处理
嵌套请求”，或者明确返回 `BE_ERR_REENTRANT`，绝不允许死锁。

### 6.5 生命周期：比想象中坑多

1. **socket 路径**：`$XDG_RUNTIME_DIR/be-<pid>-<rand>.sock`，0600，
   注意 `sun_path` 108 字节限制。
2. **spawn**：`fork/exec` helper，传 socket、`LD_LIBRARY_PATH`、
   `BE_CLIENT_CMDLINE`（从 `/proc/self/cmdline` 拼），关闭无关 fd。
3. **PDEATHSIG 不可靠**：它绑定的是 **fork 的那个线程**，不是进程。
   helper 侧要加 **父进程看门狗**（每秒 `getppid()`）。
4. **SIGCHLD**：闭源库可能自己 spawn helper（如 `netdisk_service`），
   必须 `waitpid` 回收，否则僵尸。
5. **连接 fd 要 `FD_CLOEXEC`**：否则库 spawn 的 helper 继承连接，
   EOF 永远等不到。
6. **SIGPIPE 必须忽略**：对端关闭时默认动作是静默杀进程，极难排查。
7. **崩溃恢复**：失败先返回错误，下一次调用只重启一次（带 1 秒冷却），
   避免 spawn 风暴。

**Chromium 的 zygote/renderer 是 `fork()` 不 `exec`**。它们会继承代理 `.so`
的 `atexit` 和全局状态：

```c
/* 只允许创建者进程关停 server */
#include <pthread.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/types.h>

static pid_t g_owner_pid;
static int g_fork_child;

static void atfork_child(void) { g_fork_child = 1; }      /* 只写标记 */
static void atexit_handler(void) {
    if (g_fork_child || (g_owner_pid && getpid() != g_owner_pid))
        return;                                          /* 子进程：什么都不做 */
    shutdown_all();
}

__attribute__((constructor)) static void init(void) {
    g_owner_pid = getpid();
    pthread_atfork(NULL, NULL, atfork_child);
    atexit(atexit_handler);
}
```

同理，`be_client_call/connect/close` 在 fork 子进程里要**立即失败**，
不要碰父进程的 socket。fork 子进程里也**不要加锁**：父进程可能正好持有
某把锁，子进程继承到的是“永远锁住”的副本。

### 6.6 FreeStr 与字符串所有权

跨进程后，“谁分配、谁释放”必须重定义：

- helper 调用库拿到 `FreeStr` → 复制到线上 → **立即 free 原始指针**
  （前提是确认库不会异步回收它；若可能异步回收，就只复制、不 free）；
- 代理收到后 `malloc` 一份交给上层，并**登记指针**；
- 应用调用 `browser_engine_free(p)` 时，代理在本进程 free 并返回 0，
  **绝不转发**（否则 helper 会对一个副本指针调用 `free` → 崩溃）；
- 普通 `string` 返回用线程局部缓存，不能让上层 free。

本项目遇到过的真实崩溃：应用对 `FreeStr` 调 `free`，server 执行
`free(): invalid pointer` 后整个引擎进程退出。

### 6.7 初始化顺序：不要“好心”自动初始化

原始应用通常自己调用 `global_init(callbacks, ...)`。如果 helper 启动时
抢先初始化，闭源库往往**不允许替换回调**，应用的 UI 事件就全部丢失。

做法：**默认不自动初始化**。只有显式 opt-in 时才用 trampoline 兜底。
实测很多“未初始化也能用”的函数（`get_version`、`get_param`、
`get_setting`、`encrypt/decrypt`）不需要 init。

### 6.8 闭源库会自己 `exit()`：必须拦截

本项目最隐蔽的问题：库的 `ExitManager` 工作线程在初始化后几秒直接
`exit(0)`。原始应用里它就是宿主进程，退出等于关应用；桥接里会把
engine 进程带走，表现为“几秒后 server 消失、之后所有调用报错”。

```c
/* helper 导出 exit/_exit/_Exit，接管库的退出 */
#define _GNU_SOURCE 1
#include <pthread.h>
#include <stdio.h>      /* snprintf；若只用 write 可去掉 */
#include <time.h>
#include <unistd.h>
#include <execinfo.h>
#include <sys/syscall.h>

static __thread int g_is_main_thread = -1;
static int is_main_thread(void) {
    if (g_is_main_thread < 0)
        g_is_main_thread = (gettid() == getpid());
    return g_is_main_thread;
}

static void park_forever(void) {
    struct timespec ts = { 3600, 0 };
    for (;;) nanosleep(&ts, NULL);
}

__attribute__((noreturn)) void exit(int status) {
    void *bt[32];
    int n = backtrace(bt, 32);
    char line[128];
    int len = snprintf(line, sizeof line,
                       "[helper] exit intercepted status=%d tid=%d\n",
                       status, (int)gettid());
    if (len > 0) (void)!write(2, line, (size_t)len);   /* 不用 stdio */
    backtrace_symbols_fd(bt, n, 2);
    if (!is_main_thread()) park_forever();     /* 只停这个线程 */
    syscall(SYS_exit_group, status);           /* 主线程仍退出 */
    __builtin_unreachable();                   /* 否则 noreturn 会告警 */
}
/* _exit / _Exit 用同样的包装（不要只拦 exit） */
```

注意：

- 若这些函数可能从**信号处理器**里被调用，`snprintf`/`backtrace` 都不是
  异步信号安全的；只用 `write()` + 固定字符串。
- 重新定义 `exit` 与 `<stdlib.h>` 的 `noreturn` 声明可能冲突；在包含
  `stdlib.h` 之后定义，并用 `__attribute__((noreturn))` 保持一致。
- 只拦 `exit` 不够：库常用 `_exit`/`_Exit`，三个都要拦。

**不要用 `pthread_exit`**：在库的 C++ 线程里展开栈会触发 SIGBUS
（本项目实测 `fatal signal 7`）。park 是安全的折中。

编译时要让 `dlopen` 的库能解析到这些符号：
`-Wl,--export-dynamic`（`nm -D helper | grep ' T exit$'` 验证）。

### 6.9 值/ABI 细节

- `bool` 是 1 字节，别用 `uint64_t` 传；
- `float/double` 走浮点寄存器，不能按整数传；
- `void*`（hwnd 等）跨进程没有意义：传 0 或做句柄映射；
- 字符串数组 `char** + count` 要带计数，不能只靠 NULL 结尾；
- 回调指针大小 = `void*` 大小，生成代码里要 `_Static_assert`。

---

## 7. 阶段 F：验证

### 7.1 等价性工具（最有价值的一件）

做一个 **direct vs bridge** 的三层 trace 对比工具：

```text
direct   : 原生 x86 进程 dlopen 库，直接调用，记录参数/返回/inout/回调
server-c : helper 实际传给库的 C 参数
bridge   : 代理线上解码后的值
```

用 mock 库当 oracle（输入确定 → 输出确定），对每个函数/回调生成 case。
本项目覆盖 **385/385 函数、143/143 proto、0 差异**。

必须做**负向自检**：故意改坏一个参数/编码，工具必须报错并给出最小复现，
否则无法证明“工具不是永远返回 ok”。

可复用入口：

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge
tools/rpcprobe/rpcprobe selftest
tools/rpcprobe/rpcprobe suite --cases tests/cases/T18 --lib mock --out build/T18
tools/rpcprobe/rpcprobe suite --cases tests/cases/T18 --lib real --out build/T18/real
```

### 7.2 真实应用 E2E

- 启动到窗口时间、窗口标题/尺寸；
- 进程模型：主进程架构、helper 架构、每进程一个 server；
- 引擎调用计数、错误码分布（重点看 `-1019` 这种“连接没了”）；
- UI 交互（xdotool 点 Tab，截图对比）；
- **kill -9 server**：应用不退出，下一次调用恢复；
- 正常退出：server 随之退出、socket 清理、0 残留；
- soak（≥3 分钟）：server 数量恒定、RSS 稳定、无 SIGBUS/SIGPIPE。

### 7.3 性能基线

同一台机器、同一显示环境、全新 HOME、冷启动，至少对比：

| 指标 | LATX 整包 | 原生桥接 |
| --- | --- | --- |
| 启动到窗口 | 9.3–10 s | **2.7–4.7 s**（随翻译缓存冷热） |
| 合计 RSS | 625–638 MB | **370–385 MB** |
| 单次桥接调用（预热后） | — | **78–109 µs**（p95 < 0.15 ms） |

延迟必须**先预热**再统计：首次调用包含 spawn + LATX 翻译（约 0.8 s），
把它平均进 1000 次会得到“0.3–0.9 ms”的假象。

---

## 8. 阶段 G：打包

### 8.1 关键点

- 安装目录用变量：`APP_DIR=${APP_DIR:-/opt/xxx}`，代码不写死；
- `be-server` **动态链接**（静态 glibc 会在闭源库初始化时崩）；
- RPATH 只用 `$ORIGIN` / `$ORIGIN/x86_64`；
- x86 媒体库放 `x86_64/`，避免与 loong64 同名库冲突；
- `chrome-sandbox` 保持 4755（或用 `--no-sandbox`）；
- desktop `Exec` 指向 `APP_DIR/主程序 --no-sandbox`；
- 依赖名以目标发行版为准（Debian trixie 的 `libgtk-3-0t64` 等）；
- 按架构做断言：代理 LoongArch + ABI `0x43`，helper x86-64，
  `nm -D` 有 `T exit` 守卫；
- 保留 LATX 旧包版本，写清回滚命令。

### 8.2 最小验证

```bash
dpkg-deb -I pkg.deb
dpkg-deb -c pkg.deb | grep -E 'be-server|libbrowserengine|app.asar'
dpkg-deb -x pkg.deb /tmp/pkgcheck
file /tmp/pkgcheck/opt/app/libbrowserengine.so   # LoongArch
file /tmp/pkgcheck/opt/app/be-server             # x86-64
apt-get -s install ./pkg.deb                     # 模拟
# 再直接运行解包目录，确认不依赖 stage 脚本
```

实测：解包目录直接运行即可出现登录窗口并通过桥接调用。

---

## 9. 坑位速查表

| 症状 | 根因 | 处理 |
| --- | --- | --- |
| `libffmpeg.so: cannot open shared object file` | 根目录还是 x86 媒体库 | 换成 loong64 版本 |
| `invalid ELF header` / 加载 `.node` 失败 | 原生插件还是 x86 | 换/重编/写兼容 addon |
| 静态链接 helper 初始化崩溃 | 静态 glibc 与闭源库混用 | helper 必须动态链接 |
| server 几秒后静默消失 | 库内部 `exit(0)` | 拦截 `exit`，非主线程 park |
| 拦截后 SIGBUS | 用 `pthread_exit` 展开库的栈 | 改为 park（不展开） |
| 子进程退出把 server 杀了 | zygote `fork` 继承了 `atexit` | owner pid + `pthread_atfork` |
| 父进程死后 helper 不退出 | `PDEATHSIG` 绑定线程而非进程 | helper 加 `getppid()` 看门狗 |
| 对端关闭导致 server 被杀 | SIGPIPE 默认终止 | 忽略 SIGPIPE / `MSG_NOSIGNAL` |
| helper 出现 `<defunct>` | 库自己 spawn 子进程 | 安装 SIGCHLD reaper |
| 应用调用 `browser_engine_free` 后崩溃 | 跨进程指针 owner 不对 | 代理本地登记 + 本地 free，不转发 |
| 回调永远不到 JS | koffi 回调在 reader 线程调用 | `uv_async` 泵到 JS 线程 |
| 回调里再调库导致卡死 | 重入未处理 | 嵌套 request 或返回 `REENTRANT` |
| `global_init` 回调装不上 | helper 提前自动初始化 | 默认不自动 init |
| 字符串截断 | 按 NUL 处理二进制数据 | 带长度传输 |
| `bool`/`float` 参数错乱 | 用整数/`uint64` 一把梭 | 严格按 C 类型生成 |
| Xvfb 下 Electron 段错误 | LoongArch Xvfb 的 GLX 问题 | 启动 Xvfb 时 `-extension GLX`（禁用 GLX）+ `--disable-gpu` |
| 旧 socket 越积越多 | 异常退出未清理 | ensure 时探测 stale 并 unlink |
| 崩溃后永不恢复 | 惰性连接标志只置位不清零 | 断线重置 + 1 秒重连冷却 |

---

## 10. 可直接复用的代码/脚本索引

| 用途 | 路径 |
| --- | --- |
| 协议/值编码头文件 | `scripts/baidunetdisk-8.11.2/rpc-bridge/common/{protocol,values}.h` |
| x86 helper 运行时（加载库、socket、信号、退出拦截、看门狗） | `.../rpc-bridge/server/{main,rpc_server,library,values}.c` |
| loong64 代理（连接、reader、重连、fork 保护） | `.../rpc-bridge/proxy/{runtime,rpc_client,reader,lifecycle,spawn,adapters,callbacks}.c` |
| libffi 回调闭包 + uv_async 主线程泵 | `.../rpc-bridge/{server/ffi_closure.c,proxy/callbacks.c}` |
| 代码生成器（385 导出 + dispatch） | `.../rpc-bridge/tools/gen_api.py` |
| 等价性工具（三层 trace + 负向自检） | `.../rpc-bridge/tools/rpcprobe/` |
| app.asar 重打包 + 零 JS 改动校验 | `.../rpc-bridge/native-addons/{repack-app-asar.sh,verify-asar-js-hashes.mjs}` |
| 原生插件重编/兼容 addon | `.../rpc-bridge/native-addons/` |
| 集成/E2E/性能脚本 | `.../rpc-bridge/tests/{integration,e2e,perf}/` |
| deb 打包（断言架构/守卫/RPATH） | `.../rpc-bridge/packaging/repack-native.sh` |
| 踩坑与降级记录 | `docs/rpc-bridge/{ACCEPTANCE,DEGRADATIONS}.md`、`notes/T*.md` |

---

## 11. 迁移 checklist

- [ ] 列出所有 `.node`、`dlopen` 的 `.so`、x86 helper，确认架构
- [ ] 抓到完整 API 表（函数 + 回调原型），同名冲突已人工确认
- [ ] loong64 Electron 运行时替换完成，媒体库无架构混用
- [ ] 原生插件全部 loong64（或已记录降级）
- [ ] app.asar 重打包，逐文件 `.js` hash 未变
- [ ] 协议/值编码覆盖所有类型，含 inout/回调/FreeStr
- [ ] codegen 确定性、原子写、符号数校验
- [ ] 回调走 JS 主线程；重入有明确策略
- [ ] helper 动态链接、$ORIGIN RPATH、无硬编码安装路径
- [ ] SIGPIPE 忽略、SIGCHLD 回收、父进程看门狗、fork 隔离
- [ ] 库主动 `exit` 已拦截并记录
- [ ] FreeStr 本地所有权处理正确
- [ ] 等价性工具全量通过 + 负向自检
- [ ] 真实应用：启动、稳定、崩溃恢复、干净退出
- [ ] deb 可安装、可回滚、架构断言通过
- [ ] 未验证项（登录/云功能等）在文档中明确标注，不写“通过”
