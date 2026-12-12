# T07 - 百度网盘 8.11.2 原生 Node 插件与 app.asar 重打包

目标：在 **loong64 原生 Electron 22.3.27** 上加载百度网盘 8.11.2 的
`app.asar`，**不修改任何打包后的 JavaScript**，只替换/新增 `.node`
原生插件，然后重新打包 `app.asar`。

`libbrowserengine.so` 的跨架构 RPC 桥接由其他任务负责，本目录不依赖它。

---

## 1. 模块清单（实测）

| 模块 | 版本 | 入口 | 加载的 `.node`（相对 `app.asar`） | 原二进制 ABI | 处理方式 |
| --- | --- | --- | --- | --- | --- |
| `koffi` | 2.16.3 | `index.js` | `node_modules/koffi/build/koffi/linux_loong64/koffi.node` | N-API（x86_64 版在 `build/koffi/linux_x64/`） | 直接加入 loong64 预编译二进制；`index.js` 本身已有 `linux_loong64` 分支，未改 JS |
| `uiohook-napi` | 1.5.4 | `dist/index.js` | `node_modules/uiohook-napi/build/Release/uiohook_napi.node` | N-API（`napi_register_module_v1`） | 用 1.5.4 源码 + Electron 22.3.27 头文件重编，保留原路径 |
| `@baidu/electron-panel-window` | 1.0.6 | `index.js` | `node_modules/@baidu/electron-panel-window/build/Release/NativeExtension.node` | NAN（V8，`node_module_register`） | 基于上游源码重编，补 Linux X11 实现，保留原导出 `MakeKeyWindow/MakePanel/MakeWindow` |
| `@baidu/pc-electron-native-util` | 1.0.4 | `index.js` | `node_modules/@baidu/pc-electron-native-util/build/Release/native-util.node` | N-API（`napi_register_module_v1`） | 重写等价 N-API addon，导出 `BetterCompare`（原始实现 = glibc `strverscmp`）和 `SortByKey` |

### 1.1 各模块的绑定查找逻辑（实测）

- **koffi**：`detect()` 计算 `${process.platform}_${arch}`，loong64 上是
  `linux_loong64`；`switch` 分支直接
  `require("./build/koffi/linux_loong64/koffi.node")`。应用里只有
  `build/koffi/linux_x64/koffi.node`，所以只要补上 loong64 文件即可。
  若该分支失败，`init()` 还会按
  `koffi/build/koffi/<triplet>/koffi.node`、`build/koffi/...`、
  `node_modules/koffi/...` 等顺序再找一遍。
- **uiohook-napi**：`dist/index.js` 调用
  `require('node-gyp-build')(path.join(__dirname, '..'))`；
  `node-gyp-build` 先看 `<pkg>/build/Release/*.node`，因此命中
  `build/Release/uiohook_napi.node`。应用内没有 `prebuilds/` 目录。
- **electron-panel-window**：`index.js` 直接
  `require('./build/Release/NativeExtension.node')`，Linux 上传入
  `window.getNativeWindowHandle().readUInt32LE(0)`（X11 XID）。
- **pc-electron-native-util**：`index.js` 调用
  `require('bindings')('native-util.node')`；`bindings` 依次尝试
  `build/native-util.node`、`build/Debug/`、`build/Release/native-util.node`
  等，最终命中 `build/Release/native-util.node`。

### 1.2 Windows / macOS 模块

`@baidu/round-corners`、`macos-notification-state`、
`windows-notification-state`、`windows-quiet-hours`、
`@baidu/mac-screen-capture-permissions` 在 Linux 上不会被
`require`（已检查 `dist/` 与 `node_modules`）。`windows-quiet-hours`
在原始 `app.asar.unpacked` 中；重打包时仍保持 unpacked，仅为了与原包
文件布局一致。

---

## 2. 行为等价性证据

### 2.1 pc-electron-native-util

原始 x86_64 二进制的未定义符号只有 `strverscmp`（无 `strcoll` /
locale API），`native::better_str_compare` 直接就是 glibc
`strverscmp`。用 LATX 跑 x86_64 Node 16.17.1 加载原 addon，得到：

```
BetterCompare('a1','a10')  = -1
BetterCompare('1.10','1.9') = 1
BetterCompare('A','a')      = -32
BetterCompare('中文','阿')  = -5
错误信息：function needs 2 arguments!
          1st argument should be a string!
          2nd argument should be a string!
```

`tests/unit/native_addons/fixtures/bettercompare_cases.json` 由
`tools/gen-bettercompare-fixture.js` 用**原始 x86_64 addon** 生成，
含 1711 组输入 + 28 个文件名的排序结果。loong64 兼容 addon 与
`test-app/reference-strverscmp.js`（glibc 状态机 JS 移植）都必须
逐字节一致地匹配该 fixture。`SortByKey` 的升/降序与错误信息也按
原实现复刻。

### 2.2 electron-panel-window

上游仓库的 `functions_linux.cc` 是空的；Baidu 1.0.6 的 Linux 实现
只用到这些 libX11 符号和 EWMH atom（从原二进制符号/字符串得到）：

```
XOpenDisplay XCloseDisplay XInternAtom XSendEvent XSetInputFocus XFlush
_NET_ACTIVE_WINDOW  _NET_WM_STATE  _NET_WM_STATE_ABOVE
```

`electron-panel-window/functions_linux.cc` 按同样的 EWMH
ClientMessage 协议实现：`MakeKeyWindow` 激活并聚焦窗口，
`MakePanel` = `_NET_WM_STATE_ADD _NET_WM_STATE_ABOVE`，
`MakeWindow` = `_NET_WM_STATE_REMOVE _NET_WM_STATE_ABOVE`。
是真实 X11 实现，不是 no-op stub。

### 2.3 koffi / uiohook-napi

- koffi 用 Loongnix 官方 2.16.3 的 `linux_loong64/koffi.node`，
  版本号与 `index.js` 校验一致（`native.version == pkg.version`）。
- uiohook-napi 1.5.4 是纯 N-API addon，用 Electron 22.3.27 头文件
  重编，链接 `libX11/libXrandr/libXtst/libXt`；test-app 里真实
  `start()/stop()/keyTap()`。

---

## 3. 用法

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge

# 构建 + 重打包（首次会下载/解包依赖，之后离线可用）
bash native-addons/build.sh

# 验证（会自动触发 build.sh，如果产物缺失）
bash tests/unit/native_addons/test_native_addons.sh
```

只重编单个模块：

```bash
BE_T07_ONLY=uiohook bash native-addons/build.sh     # 或 native-addons/rebuild-uiohook.sh
BE_T07_ONLY=panel   bash native-addons/build.sh
BE_T07_ONLY=native-util bash native-addons/build.sh
BE_T07_ONLY=koffi   bash native-addons/build.sh
```

### 3.1 产物

```text
native-addons/build/
  addons/                                  # 单独编译出的 4 个 .node
  stage-app/                               # 原始 app.asar 解包树 + 替换后的 .node
  test-app/                                # 最小 Electron 测试应用 + libt07_trivial.so
  resources/
    app.asar                               # 重打包结果
    app.asar.unpacked/                     # 所有 *.node + windows-quiet-hours
    app.asar.sha256
    reports/
      verify.json                          # 机器可读校验结果
      verify-summary.txt                   # 人读摘要
      js-hashes-before.txt / js-hashes-after.txt
      js-changed.txt                       # 必须为空
      node-changed.txt                     # 被替换的 3 个 .node
      files-added.txt                      # 只新增 koffi loong64
      asar-filelist.txt                    # 39743 个条目 + sha256
  reports/addons.json                      # 每个模块的方法/前后 hash
```

当前产物（可复现，确定性打包）：

```
app.asar sha256 = 793c915848fb20002aa1565643fe11966f1f93f09413e9c2571e014124c0491a
app.asar size   = 222260145 bytes
*.js             = 31367 个，changed = 0
*.node           = 3 个替换 + 1 个新增（koffi linux_loong64）
```

### 3.2 T20 集成

把 `build/resources/app.asar` 和 `build/resources/app.asar.unpacked`
复制到 staging 的 `<APP_DIR>/resources/`，保留 `core.asar`、
`video_player.asar` 和 x86 原生库不变即可。`app.asar.unpacked` 必须
与 `app.asar` 同目录，否则 Electron 找不到 `.node`。

---

## 4. 依赖缓存

大文件不进入仓库，统一在
`${BE_T07_CACHE:-~/.cache/baidunetdisk-rpc}/t07/`：

| 文件 | 来源 |
| --- | --- |
| `koffi-2.16.3.tgz` | `https://registry.loongnix.cn:5873/koffi/-/koffi-2.16.3.tgz` |
| `uiohook-napi-1.5.4.tgz` | `https://registry.npmjs.org/uiohook-napi/-/uiohook-napi-1.5.4.tgz` |
| `electron-headers-22.3.27.tgz` | `https://artifacts.electronjs.org/headers/dist/v22.3.27/node-v22.3.27-headers.tar.gz` |
| `asar-tool/` | `npm install @electron/asar@4.3.4` |
| `../app-asar/` | 从 `/opt/baidunetdisk/resources/app.asar` 解包（只读源） |

`nan` 头文件直接使用原 `app.asar` 解包树里的 2.18.0 版本，避免额外依赖。

---

## 5. 无头测试说明

Xvfb 在 LoongArch + loonggpu 环境下初始化 GLX/gsgpu 会段错误，
test 脚本使用：

```bash
xvfb-run -a -s "-screen 0 1280x1024x24 -extension GLX"
```

Electron 用 `--no-sandbox --disable-gpu --disable-dev-shm-usage`，
`HOME`/`XDG_*` 都指向 `mktemp -d` 临时目录，并遵守 2.6.4 的 GUI 锁
（`$XDG_RUNTIME_DIR/be-gui.lock`，有 `flock` 时串行）。

---

## 6. 约束

- 不修改 `/opt/baidunetdisk`；只读取 `app.asar`。
- 不修改任何打包 JS；`verify-asar-js-hashes.mjs` 对 31367 个 `.js`
  逐个比较 SHA256，任何变化都会让构建/测试失败。
- 不写真实 `$HOME` 配置。
