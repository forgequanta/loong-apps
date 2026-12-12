# 百度网盘 8.11.2：能否把 Electron 换成 loong64 原生版

本文研究 `docs/baidunetdisk-8.11.2-loong64.md` 中的百度网盘 8.11.2
（当前通过 LATX 运行 x86_64 版本）能否只替换 Electron 框架，改为
loong64 原生 Electron，从而消除翻译开销、加快启动和交互。

结论先说：**Electron 框架本身可以换，但直接替换后仍然跑不起来。**
这个应用不是普通的 Electron 应用，它的业务核心是一个闭源的 x86_64
原生库，由 JS 通过 koffi 直接加载，无法在 loong64 进程里使用。

不过，如果给这个原生库加一层跨架构 RPC 代理（x86_64 server +
loong64 代理 .so），就可以绕过这个限制。该方案已经做过 PoC 验证，
详见 [libbrowserengine RPC 桥接研究](baidunetdisk-8.11.2-libbrowserengine-rpc-bridge.md)。

---

## 1. 结论

| 项目 | 结论 |
| --- | --- |
| Electron 22.3.27 的 loong64 构建 | **存在**，且有新世界（ABI2.0）版本 |
| 只替换 Electron 二进制 | **直接替换不可行**，会卡在 koffi / libbrowserengine |
| 加 RPC 桥接后的原生 Electron | **可行**，PoC 已验证核心链路 |
| koffi 是否有 loong64 版 | **有**，2.16.3 自带 `linux_loong64` |
| 原生 Node 插件 | 部分可重编，部分闭源 |
| 核心库 `libbrowserengine.so` | **只有 x86_64 版本，闭源** |
| 是否有可用的原生 8.11.2 | **没有**；官方源只有旧版 4.3.0 |
| 最终建议 | 短期继续用 LATX；追求原生速度可走 RPC 桥接，或等官方原生库 |

真正的瓶颈不在 Electron，而在 `/opt/baidunetdisk/libbrowserengine.so`。
它承担了登录、文件列表、上传下载、同步、媒体播放、OCR、打印等几乎
全部业务逻辑。库中共导出 421 个 `browser_engine_*` 函数，8.11.2 的
JS 代码里出现了 **411 个**不同的调用名。

> 注：这里的 411 是 `core/main.js` + `core/renderer.js` 的范围。
> `video_player/main.js` 另外还有 34 个函数，完整应用合计 **385 个**
> 不同函数、143 个回调 proto。完整统计见 RPC 桥接文档。

---

## 2. 应用结构

### 2.1 Electron 部分

从主程序二进制中可以读出：

```text
Electron/22.3.27
Chrome/108.0.5359.215
node.js/v16.17.1
```

也就是说，它和官方 Electron 22.3.27 完全同版本。这一点很关键：
如果能换，**不需要跨大版本迁移 API**，理论上最省事。

| 文件 | 大小 | 作用 |
| --- | --- | --- |
| `baidunetdisk` | 约 156 MiB | Electron 主程序（x86_64） |
| `resources/app.asar` | 233 MiB | JS 壳、依赖、页面资源 |
| `resources/core.asar` | 97 MiB | 主进程/渲染进程业务 JS |
| `resources/video_player.asar` | 13 MiB | 播放器页面 |
| `resources/app.asar.unpacked` | 很小 | 只有 Windows 用的 `quiethours.node` |

### 2.2 不是普通 Electron 应用

`core/main.js` 和 `core/renderer.js` 里有：

```js
const koffi = require('koffi')
// ...
const lib = koffi.load('/opt/baidunetdisk/libbrowserengine.so')
```

`libbrowserengine.so` 是 x86_64 ELF：

```text
libbrowserengine.so: ELF 64-bit LSB shared object, x86-64
```

它的 `DT_NEEDED` 包括：

```text
libgtkmm-2.4.so.1  libatkmm-1.6.so.1  libgdkmm-2.4.so.1
libgiomm-2.4.so.1  libpangomm-1.4.so.1  libgtk-x11-2.0.so.0
```

运行时还会加载 `libkernel.so`、`libminosagent.so`、`libplayer.so`，
并可能启动 `netdisk_service`。这些文件以及 `baidunetdiskhost` 也都是
x86_64。

另外还有一些原生 Node 插件：

| 模块 | 情况 |
| --- | --- |
| `koffi` | 开源，2.16.3 自带 `linux_loong64` |
| `uiohook-napi` | 开源，可重编 |
| `@baidu/electron-panel-window` | 上游开源，可重编 |
| `@baidu/pc-electron-native-util` | 闭源，但只导出 `BetterCompare`，可用 JS 代替 |
| `windows-*` / `mac-*` / `round-corners` | Linux 上不需要 |

所以“换 Electron”本身不是难点，难点是闭源原生核心库。

---

## 3. loong64 Electron 资源

社区移植仓库 `msojocs/electron-loongarch` 正好提供了
**v22.3.27**，与百度网盘 8.11.2 完全同版本：

```text
https://github.com/msojocs/electron-loongarch/releases/tag/v22.3.27
```

注意要选对 ABI：

| 资源名 | ABI | 适用 |
| --- | --- | --- |
| `electron-v22.3.27-linux-loong64.zip` | 新世界 ABI2.0（`Flags: 0x43`） | Loongnix 25 |
| `electron-v22.3.27-linux-loongarch64.zip` | 旧世界 ABI1.0（`Flags: 0x3`） | 旧世界系统 |

本机检查：

```bash
readelf -h /bin/bash | grep Flags
# Flags: 0x43, DOUBLE-FLOAT, OBJ-v1
```

因此应使用 `linux-loong64` 包。Loongnix 的 npm 源里也有对应版本：

```text
https://registry.loongnix.cn:5873/electron/-/electron-22.3.27.tgz
```

（`5873` 是 ABI2.0 源，`4873` 是 ABI1.0 源。）

---

## 4. 实测：换 Electron 后卡在哪

在临时目录里做了完整替换实验（不改动已安装的 `/opt/baidunetdisk`）：

1. 复制 `/opt/baidunetdisk`；
2. 用 loong64 Electron 22.3.27 替换 `baidunetdisk` 主程序及 Chromium 资源；
3. 保留原来的 `app.asar`、`core.asar`、`video_player.asar` 和 x86 原生库；
4. 用隔离的 `HOME` 启动。

### 4.1 第一次启动

```text
[INFO] [Check skipped] No asar update found
[ERROR] Failed to load main.js at .../resources/core.asar:
Error: Cannot find the native Koffi module; did you bundle it correctly?
    at init (.../node_modules/koffi/index.js:499:15)
```

说明：**loong64 Electron 本身启动正常**，`main.js` 在约 0.17 秒内
就加载到了 koffi。对比 LATX 版首次启动 40～60 秒白屏，Electron 这层
的差距非常明显。

### 4.2 换上 loong64 koffi

用 Loongnix npm 源里的 koffi 2.16.3 替换应用自带版本，它包含：

```text
build/koffi/linux_loong64/koffi.node
```

同时把几个无法加载的闭源/平台插件临时打桩：

- `uiohook-napi`：去掉原生库加载；
- `@baidu/electron-panel-window`：空实现；
- `@baidu/pc-electron-native-util`：用 `localeCompare` 实现 `BetterCompare`。

再次启动：

```text
[ERROR] Failed to load main.js at .../resources/core.asar:
Error: Failed to load shared library: 无法打开共享目标文件: 没有那个文件或目录
    at obj.load (.../koffi/index.js:513:27)
    at 2337 (.../core.asar/main.js:2:217038)
```

对应代码正是：

```js
const Ne = getBrowserEnginePath(app)
const xe = koffi.load(Ne)   // Ne = <程序目录>/libbrowserengine.so
```

`strace` 显示文件本身能被打开：

```text
openat(AT_FDCWD, ".../run811/libbrowserengine.so", O_RDONLY|O_CLOEXEC) = 136
```

但它是 x86_64 ELF，loong64 进程无法 `dlopen`，于是加载失败。
**到这里就是硬阻塞点**，再往下不是改 JS 能解决的。

### 4.3 能不能借用 4.3.0 的 loong64 核心库

官方 loongapps 源里确实有一个原生 loong64 版百度网盘：

```text
Package: baidunetdisk
Version: 4.3.0
Architecture: loong64
Filename: pool/main/b/baidunetdisk/baidunetdisk_4.3.0_loong64.deb
```

它包含 LoongArch 版的 `libbrowserengine.so`、`libkernel.so`、
`libminosagent.so`、`libplayer.so`，而且能原生启动（实测窗口能正常
显示，渲染很快）。

但它是 **旧世界 ABI（`Flags: 0x3`）**，通过
`/lib64/ld.so.1`（app-compat）运行；更关键的是 API 完全不兼容：

| 项目 | 8.11.2 的 x86 库 | 4.3.0 的 loong64 库 |
| --- | --- | --- |
| `browser_engine_*` 导出 | 421 | 77 |
| 两者共有 | 75 | 75 |
| 8.11.2 需要但 4.3.0 没有 | **346** | — |

所以不能把 4.3.0 的核心库拿来配 8.11.2 的 JS。
实测 4.3.0 客户端本身虽然能开窗，但界面显示“网络错误，请联网后
重试”，旧版本协议/接口已经不可用，不适合作为日常替代。

---

## 5. 要真正原生，需要什么

按重要性排序：

1. **百度提供 8.11.2 对应 ABI 的 LoongArch `libbrowserengine.so`**
   （以及 `libkernel.so`、`libminosagent.so`、`libplayer.so`）。
   这是唯一的关键条件；没有它，其他工作都没有意义。
2. `netdisk_service`、`baidunetdiskhost` 也需要 LoongArch 版。
   这两个是独立进程，理论上可以暂时用 LATX 跑 x86 版，但会保留
   一部分翻译开销。
3. 重编/替换 Node 插件：
   - koffi 直接用 `linux_loong64`；
   - uiohook-napi 用 Electron 22.3.27 头文件重编；
   - electron-panel-window 用上游源码重编；
   - pc-electron-native-util 的 `BetterCompare` 用 JS 实现。
4. 用同版本 Electron 22.3.27 的 loong64 二进制替换主程序，
   保留 `app.asar` / `core.asar` / `video_player.asar`。
5. 回归测试：登录、文件列表、上传下载、同步、播放器、截图/OCR、
   面板窗口、托盘、开机自启等。

如果第 1 条满足，其余部分工作量不大，因为 Electron 版本完全一致，
不需要把应用从 Electron 22 迁到 43。

### 5.1 混合架构（RPC 桥接）可行，但工程量大

可以让 loong64 Electron 只做 UI，把 x86 的 `libbrowserengine.so`
放到 LATX 子进程里，通过 Unix socket 暴露接口。实测 API 比预想的
干净：351 个函数，参数主要是字符串/整数/`inout` 标量/回调，顶层
没有结构体和二进制大缓冲区；窗口和播放器用 X11 window id 传递。

PoC 已经验证：x86_64 server 能在 LATX 里加载并初始化真实库，
loong64 代理 .so 能通过 socket 调用它，200 次调用约 0.078 秒。
主要工作量在回调、X11/GTK/播放器边界和全量函数生成，
取决于 API 覆盖范围与回调复杂度。

完整设计、API 统计、风险清单和 PoC 代码见：

```text
docs/baidunetdisk-8.11.2-libbrowserengine-rpc-bridge.md
scripts/baidunetdisk-8.11.2/rpc-poc/
```

---

## 6. 可选方案

| 方案 | 速度 | 功能 | 建议 |
| --- | --- | --- | --- |
| 保持 LATX 重打包版 | 慢（首次 40～60 秒） | 完整 | 当前最稳妥 |
| 只换 loong64 Electron | 快 | **无法启动** | 不要做 |
| **loong64 Electron + RPC 桥接** | **快** | **可做到完整** | **推荐的自研路线** |
| 原生 4.3.0 | 快 | 旧版，网络不可用 | 不推荐 |
| 原生浏览器壳 + 网页版 | 快 | 只有网页功能，无同步/本地能力 | 适合临时使用 |
| 等官方 LoongArch 核心库 | 快 | 完整 | 最省事，但不可控 |

### 6.1 如果只是想要“快”

可以做一个最小化的原生启动器，用系统里的龙芯浏览器/Chromium 以
应用模式打开：

```bash
chromium --app=https://pan.baidu.com/disk/main
```

它没有本地同步、托盘、上传文件夹等能力，但浏览、在线播放、网页
下载会明显快于 LATX 版，也不依赖百度网盘的闭源库。

---

## 7. 建议

- **不要只替换 Electron**。单独换框架只会得到一个启动更快的
  报错窗口，业务完全不可用。
- 继续使用 `scripts/baidunetdisk-8.11.2/repack.sh` 的 LATX 方案。
- 如果愿意投入开发，**RPC 桥接是可行的自研路线**：先做阶段 1
  （全量代理 stub + 启动到登录窗口），再逐步补文件、传输和播放器。
- 如果不想自己维护，向百度网盘/Loongson 反馈，要求提供 8.11.2
  对应的 LoongArch `libbrowserengine` 及相关库，这是最省事的方案。
- 在原生方案完成之前，可以用网页版壳作为轻量替代。

---

## 附录：复现实验

### A.1 准备 loong64 Electron 22.3.27

```bash
mkdir -p /tmp/bd-native && cd /tmp/bd-native
curl -fLO https://github.com/msojocs/electron-loongarch/releases/download/v22.3.27/electron-v22.3.27-linux-loong64.zip
unzip -q electron-v22.3.27-linux-loong64.zip -d electron22
```

### A.2 组装

```bash
cp -a /opt/baidunetdisk run811
cp -a electron22/. run811/
mv run811/electron run811/baidunetdisk
rm -rf run811/resources
cp -a /opt/baidunetdisk/resources run811/resources
```

### A.3 启动

```bash
cd run811
HOME=/tmp/bd-native/home \
XDG_CONFIG_HOME=/tmp/bd-native/home/.config \
XDG_CACHE_HOME=/tmp/bd-native/home/.cache \
./baidunetdisk --no-sandbox
```

预期在 koffi 处报错（如果没替换 koffi），或加载
`libbrowserengine.so` 失败（如果已替换 koffi）。

### A.4 获取 loong64 koffi

```bash
curl -fLO https://registry.loongnix.cn:5873/koffi/-/koffi-2.16.3.tgz
tar xzf koffi-2.16.3.tgz
ls package/build/koffi/linux_loong64/koffi.node
```

### A.5 对比两个 libbrowserengine 的 ABI

```bash
nm -D --defined-only /opt/baidunetdisk/libbrowserengine.so \
  | awk '$2=="T"{print $3}' | sort -u > /tmp/be811.txt
nm -D --defined-only baidunetdisk_4.3.0/opt/baidunetdisk/libbrowserengine.so \
  | awk '$2=="T"{print $3}' | sort -u > /tmp/be430.txt

comm -23 /tmp/be811.txt /tmp/be430.txt | wc -l   # 355
grep -c '^browser_engine_' /tmp/be811.txt        # 421
grep -c '^browser_engine_' /tmp/be430.txt        # 77
comm -12 <(grep '^browser_engine_' /tmp/be811.txt) \
         <(grep '^browser_engine_' /tmp/be430.txt) | wc -l   # 75
```
