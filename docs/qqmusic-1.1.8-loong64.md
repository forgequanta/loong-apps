# QQ 音乐 1.1.8（loong64）原生移植

本文记录把官方 `qqmusic_1.1.8_amd64.deb` 迁移为 **loong64 原生 Electron 应用** 的
完整过程。结论先行：**已成功**。不依赖 LATX 运行主程序，界面、在线内容加载、
登录与歌曲播放均已验证通过。

## 下载

- [qqmusic_1.1.8+loong64.2_loong64.deb](https://github.com/forgequanta/loong-apps/releases/download/qqmusic-1.1.8-loong64/qqmusic_1.1.8%2Bloong64.2_loong64.deb)
- [SHA256 校验文件](https://github.com/forgequanta/loong-apps/releases/download/qqmusic-1.1.8-loong64/qq-deb.sha256)
- [GitHub Release 页面](https://github.com/forgequanta/loong-apps/releases/tag/qqmusic-1.1.8-loong64)

安装方法见第 8 节。

---

## 1. 结论

| 项目 | 值 |
| --- | --- |
| 应用 | 腾讯 QQ 音乐 Linux 版 1.1.8 |
| 源包 | `qqmusic_1.1.8_amd64.deb`，75,662,164 字节 |
| 源包 SHA256 | `42d18d6a8c3c17414e5b6dbc0c3ac893bb2540c1c5c09ce90d241843cc593788` |
| 源运行时 | Electron **8.2.1** / Chrome 80.0.3987.163（腾讯定制构建 `8.0.426.30-electron.0`） |
| 目标运行时 | Electron **22.3.27** / Chrome 108（loong64 社区构建） |
| 产物 | `qqmusic_1.1.8+loong64.2_loong64.deb`，约 73 MiB |
| 安装后体积 | 约 355 MiB |
| 架构 | 包内 8 个 ELF 全部为 LoongArch |
| 本机验证 | 主窗口、在线页面、登录、歌曲播放、`@electron/remote` 均通过 |

与百度网盘不同，这个应用**没有**需要进程隔离的闭源 x86 `.so`，也没有 `.node`
插件。真正的问题只有一个：

> **`main.js` / `index.js` 等 7 个 JS 文件被腾讯的 Electron 加固方案加密了。**

加密在原始 x86 Electron 进程内由定制加载器透明解密。只要把这 7 个文件恢复成
明文，迁移就退化为普通的“换 Electron 运行时 + 重打包 asar”。

---

## 2. 应用盘点

### 2.1 包结构

```text
/opt/qqmusic/
  qqmusic                 x86-64 Electron 8.2.1（腾讯定制，含 JS 解密加载器）
  resources/app.asar      41.7 MB，10053 个条目
  resources/app.asar.unpacked/node_modules/font-list
  libffmpeg.so / libEGL.so / libGLESv2.so / libvk_swiftshader.so / libvulkan.so.1
  chrome-sandbox / crashpad_handler / *.pak / icudtl.dat / snapshot_blob.bin ...
```

### 2.2 有没有原生模块 / x86 helper？

没有。这是本次迁移最简单的部分：

```bash
find app-src -name '*.node' -o -name '*.so*'     # 空
```

`package.json` 里虽然声明了 `ffi-napi`，但并没有打进 asar，实际代码也未使用。
`node_modules` 里只有纯 JS（`font-list`、`nedb`、React 等）。因此：

- 不需要重编原生插件；
- 不需要 RPC 桥；
- 不需要 LATX helper。

### 2.3 加密的 JS 文件

对 `app.asar` 解包后，以下文件是二进制的（`file` 显示 `data`），
前 4 字节统一为 `e7 a3 d2 86`（LE `0x86D2A3E7`）：

```text
main.js  index.js  common.js  login.js  lyric.js  preload.js  common_dialog.js
```

其余 `vendor.js`、`runtime.js`、`733.js`、`349.js`、`*.html` 等都是明文。
加密文件熵约 8.0 bit/byte，长度与明文基本一致（明文 = UTF-8 字节数，
密文 = 明文 + 4 字节魔数），属于流式加密/自定义封装，不是标准 ASAR 加密。

直接用普通 Electron 打开会看到：

```text
ReferenceError: global is not defined
ReferenceError: require is not defined
```

这不是 webPreferences 配置问题，而是脚本根本没有被解密，页面里执行的是密文。

---

## 3. 恢复明文 JS（本方案的关键）

### 3.1 思路：借原程序的解密器

腾讯的 Electron 在 **Node 的 fs 层** 做了透明解密：对该魔数文件调用
`fs.readFileSync()` 时，返回的是**解密后的字符串**，而不是 Buffer。
这一点可以用 Node inspector 直接验证：

```js
const fs = process.mainModule.require('fs');
const s = fs.readFileSync('/opt/qqmusic/resources/app.asar/main.js');
// typeof s === 'string'，长度 990887（JS UTF-16 code units），
// 写成 UTF-8 文件为 1130614 字节，开头是 "/*! For license information ..."
```

因此不需要逆出密钥，也不需要写解密算法：**启动一次原始 x86 程序，通过
inspector 让它自己把明文读出来**。

### 3.2 快速验证

```bash
cd /opt/qqmusic
./qqmusic --no-sandbox --inspect=9330 &
node -e '
fetch("http://127.0.0.1:9330/json/list").then(r=>r.json()).then(async l=>{
  const ws=new WebSocket(l[0].webSocketDebuggerUrl);
  ws.onopen=()=>ws.send(JSON.stringify({id:1,method:"Runtime.evaluate",params:{
    expression:`(()=>{const fs=process.mainModule.require("fs");
      const s=fs.readFileSync("/opt/qqmusic/resources/app.asar/main.js");
      return typeof s+":"+s.length+":"+s.slice(0,20)})()`,
    returnByValue:true}}));
  ws.onmessage=e=>{console.log(JSON.parse(e.data).result.result.value);ws.close()};
});'
# string:990887:/*! For license info
```

> 注意：inspector 在 Electron 主模块加载完成前就可用，
> 必须等 `process.mainModule.require` 存在再读取，否则报
> `Cannot read property 'require' of undefined`。

### 3.3 需要解密哪些文件

不要手写清单。对解包树扫描魔数即可：

```bash
python3 - <<'PY'
import os
for dp,_,fs in os.walk('app-src'):
    for n in fs:
        p=os.path.join(dp,n)
        if open(p,'rb').read(4)==bytes.fromhex('e7a3d286'):
            print(os.path.relpath(p,'app-src'))
PY
```

本版本固定为 7 个文件，但这样写对后续小版本更稳。

### 3.4 另一种办法（不推荐但可用）

页面/主进程都开着 inspector 时，也可以从 CDP `Debugger.getScriptSource`
拿到源码。缺点是主进程脚本会被 Node 模块包装、renderer 需要逐个页面打开，
不如 fs 方式干净。

---

## 4. 换运行时

使用本机已有的 loong64 Electron 22.3.27：

```text
~/.cache/loong-apps/baidu-research/electron-v22.3.27-linux-loong64.zip
```

替换清单（与百度网盘一致）：

```text
主程序 electron -> qqmusic
chrome_100_percent.pak  chrome_200_percent.pak  resources.pak
icudtl.dat  snapshot_blob.bin  v8_context_snapshot.bin
chrome-sandbox  chrome_crashpad_handler  locales/  version
libffmpeg.so  libEGL.so  libGLESv2.so  libvulkan.so.1
libvk_swiftshader.so  vk_swiftshader_icd.json
```

必须删掉根目录的 x86 `libffmpeg.so` 等媒体库，否则会报
`libffmpeg.so: cannot open shared object file`（架构不匹配）。

为什么选 22 而不是 43：

- 22.3.27 是本机百度网盘已在用的运行时，兼容性与依赖经过验证；
- 它比 Electron 8 新，但仍保留 `webviewTag` 等旧能力；
- 43 也可行（AUR 的 `qqmusic-electron` 甚至用 Electron 44 跑解密后的 asar），
  后续可以再升级，本文不展开。

---

## 5. 兼容性补丁（四处）

### 5.1 恢复 Electron 8 的 webPreferences 默认值

原应用创建窗口时使用：

```js
webPreferences:{
  webviewTag:true, webSecurity:false, enableRemoteModule:true,
  nodeIntegration:true, ...
}
```

Electron 12+ 的 `contextIsolation` 默认变成 `true`，20+ 的渲染进程默认沙箱化；
同时 `enableRemoteModule` 在 14 已被移除。结果是 `nodeIntegration:true` 形同虚设：
页面里 `global`、`require`、`process` 全部不存在，界面白屏。

补丁：

```js
// 原字符串
enableRemoteModule:!0,nodeIntegration:!0
// 改为
sandbox:!1,contextIsolation:!1,nodeIntegration:!0,
preload:__dirname+"/remote-preload.js"
```

共 2 处（主窗口默认配置、登录窗口）。

### 5.2 恢复 `remote` 模块

应用（主进程和 renderer）都使用了 Electron 8 的 `require('electron').remote`。
Electron 14 起该模块被移除，官方替代是 `@electron/remote`。

- 主进程启动时：

```js
const rm = require('@electron/remote/main');
rm.initialize();
require('electron').app.on('web-contents-created', (e, wc) => rm.enable(wc));
```

- 每个窗口的 preload：

```js
// remote-preload.js
const electron = require('electron');
if (!electron.remote) electron.remote = require('@electron/remote');
```

- 主进程里原有的 `r.remote.getGlobal/BrowserWindow/session` 改成直接调用，
  避免主进程侧再绕一层 IPC。

补丁后实测：

```js
require('electron').remote.getCurrentWindow().id   // 1
require('electron').remote.getGlobal('mainWinId')  // 1
require('electron').remote.require                 // function
```

### 5.3 webview 的 preload：`window.ipcRenderer` 必须用 contextBridge 暴露

音乐页面（`i.y.qq.com` / `y.qq.com`）运行在 `<webview>` 里，播放按钮通过
preload 注入的 `window.ipcRenderer.sendToHost(...)` 把“播放/暂停/切歌”事件
发给宿主窗口。

原 `preload.js` 是 Electron 8 写法：

```js
const { ipcRenderer } = require('electron');
window.ipcRenderer = ipcRenderer;   // Electron 22 下页面看不到
```

Electron 22 的 webview preload 默认 `contextIsolation: true`，preload 的
`window` 与页面隔离，页面里 `typeof window.ipcRenderer` 是 `undefined`。
点击播放不会报错，但宿主收不到事件 —— 表现为“点了没反应/无声”。

补丁（`preload-template.js`）：

```js
const { contextBridge, ipcRenderer } = require('electron');
const bridge = {
  sendToHost: (...a) => ipcRenderer.sendToHost(...a),
  send: (...a) => ipcRenderer.send(...a),
  invoke: (...a) => ipcRenderer.invoke(...a),
  on: (ch, fn) => ipcRenderer.on(ch, (e, ...args) => fn(...args)),
  // ...
};
if (process.contextIsolated) {
  contextBridge.exposeInMainWorld('ipcRenderer', bridge);
} else {
  window.ipcRenderer = ipcRenderer;
}
```

验证：在 webview 页面里执行 `typeof window.ipcRenderer` 应为 `object`；
点击播放后宿主控制台会出现 `playSong` 相关事件，播放器时间开始走。

### 5.4 登录 Cookie 必须 `SameSite=None`

这是“歌曲信息异常，正在尝试重新获取”和 vkey 返回 `code 1000` 的直接原因。

宿主播放器是一个 `file://` 页面，它向 `https://u.y.qq.com/cgi-bin/musicu.fcg`
请求歌曲 vkey。登录 Cookie（`qqmusic_key`、`qqmusic_uin` 等）由主进程写入
`qq.com` 域。Chromium 108 默认给 Cookie 加 `SameSite=Lax`，从 `file://`
发起的是跨站 XHR，**Cookie 不会被带上**：

```text
GET musicu.fcg  ->  code 1000  ->  无cookies，不执行切歌操作
```

旧客户端没有触发这个限制（Electron 8 的 Cookie 默认值与请求路径不同），所以原版正常。

补丁分两部分：

1. 新登录写 Cookie 时显式 `sameSite: 'no_restriction'`（即 SameSite=None）；
2. 已有用户配置启动时迁移一次，把登录 Cookie（QQ/微信最多 9 个）从 Lax 改成 None：

```js
app.whenReady().then(async () => {
  const ses = session.defaultSession;
  const names = ['uin','qqmusic_uin','qqmusic_key','qqmusic_version',
                 'qqmusic_miniversion','psrf_qqopenid','psrf_qqaccess_token',
                 'wxopenid','wxrefresh_token'];
  const list = await ses.cookies.get({ domain: 'qq.com' });
  for (const c of list) {
    if (names.includes(c.name) && c.sameSite !== 'no_restriction') {
      await ses.cookies.set({
        url: 'https://u.y.qq.com/', name: c.name, value: c.value,
        domain: '.qq.com', path: '/', secure: true,
        sameSite: 'no_restriction',
      });
    }
  }
});
```

验证：

```js
// 宿主页面 console
const { remote } = require('electron');
remote.session.defaultSession.cookies.get({domain:'qq.com'})
  .then(l => l.filter(c=>c.name==='qqmusic_key'))
// sameSite 应为 no_restriction
```

> 推荐页 `61_*.js` 仍会报一个上游的
> `TypeError: Object(...) is not a function`（腾讯当前部署里
> `doRemindViewPopup` 导出缺失）。这个错误只影响提醒弹窗，**不影响播放**；
> 官方 x86 客户端在同一时间也一样报错，属于服务端版本问题。

---

## 6. 重打包 app.asar

原则：只替换 7 个解密后的 JS，其余文件原样保留。

```bash
npx @electron/asar pack app-src resources/app.asar \
  --unpack-dir node_modules/font-list
```

`font-list` 在原包里就是 unpacked 的，必须保持同样的 unpack 规则；
`resources/app.asar.unpacked/` 从原包直接沿用。

验证：

```bash
# 解密后的文件都能通过语法检查
for f in main.js index.js common.js login.js lyric.js preload.js common_dialog.js; do
  node --check "$f"
done

# 解包树里不再有魔数文件
# （build.sh 内置了这项断言）
```

主进程的 `main.js` 是 webpack bundle，但可以直接 `node --check`；
renderer 的 chunk 同理。

---

## 7. 验证结果

| 项目 | 结果 |
| --- | --- |
| 原生启动 | ✅ `/proc/<pid>/exe` 指向 loong64 `qqmusic`，无 LATX |
| 主窗口 | ✅ 1000×750，截图 8 万+ 颜色，UI 完整 |
| 在线内容 | ✅ 页面导航到 `https://i.y.qq.com/n2/wk_v17/#/musicroom/recommend` |
| 歌词窗口 | ✅ 900×120 窗口创建 |
| renderer Node 环境 | ✅ `global` / `require` / `process` 存在 |
| `remote` API | ✅ `getCurrentWindow` / `getGlobal` / `require` 可用 |
| 包内 ELF 架构 | ✅ 8/8 LoongArch，无 x86 残留 |
| 从解包目录直接运行 | ✅ 不依赖安装脚本 |
| 登录 | ✅ QQ/微信登录后正常（Cookie 已迁移为 SameSite=None） |
| 歌曲播放 | ✅ 播放器时间正常走动，有声输出 |
| webview → 宿主 IPC | ✅ `window.ipcRenderer.sendToHost` 可用 |
| 系统托盘 / 自动更新 | ⚠️ 未单独验证 |

启动日志里可能看到 `login refresh fail`（登录态刷新接口失败时的提示，离线时也会出现）；
`FQM is not defined` 是因为页面引用了 `//y.qq.com/...` 的统计脚本，
在离线/被拦截时出现，不影响主界面。

---

## 8. 打包

产物 `qqmusic_1.1.8+loong64.2_loong64.deb`：

- `Depends` 按 Loongnix 25（Debian trixie）改名：
  `libgtk-3-0t64`、`libatspi2.0-0t64`、`libasound2t64`、`libcups2t64`、
  `libayatana-appindicator3-1`（替代已消失的 `libappindicator3-1`）等；
- `chrome-sandbox` 保持 4755；
- desktop `Exec` 加 `--no-sandbox`（user namespace 在部分目标机上不可用，
  与百度网盘包一致）；
- `postinst` 建立 `/usr/bin/qqmusic` 链接并修正 sandbox 权限。

最小检查：

```bash
dpkg-deb -I qqmusic_1.1.8+loong64.2_loong64.deb
dpkg-deb -x qqmusic_1.1.8+loong64.2_loong64.deb /tmp/pkgcheck
file /tmp/pkgcheck/opt/qqmusic/qqmusic            # LoongArch
find /tmp/pkgcheck -type f -exec sh -c \
  'file -b "$1" | grep -q x86-64 && echo "X86: $1"' _ {} \;   # 空
cd /tmp/pkgcheck/opt/qqmusic && ./qqmusic --no-sandbox
```

---

## 9. 坑位记录

| 症状 | 根因 | 处理 |
| --- | --- | --- |
| `global/require is not defined`，白屏 | 加密 JS 未解密；或 `contextIsolation`/`sandbox` 新默认值 | 先解密；再显式 `sandbox:false, contextIsolation:false` |
| `Cannot read properties of undefined (reading 'app')` | `electron.remote` 不存在 | `@electron/remote` + preload |
| `@electron/remote is disabled for this WebContents` | 只 `initialize()`，没有对每个 wc `enable()` | `web-contents-created` 里逐个 enable |
| inspector 读取报 `Cannot read property 'require' of undefined` | inspector 早于主模块就绪 | 轮询 `process.mainModule.require` |
| `unzip` 卡在覆盖提示 | Electron zip 与原包有同名 LICENSE/locales | `unzip -o` |
| `libffmpeg.so: cannot open shared object file` | 根目录残留 x86 媒体库 | 删除并用 loong64 版本替换 |
| 端口被旧的 dbus-monitor/sh 占用 | 前一次 Electron 异常退出 | 换端口或清理占用进程 |
| 截图全白 | 渲染进程脚本未执行 | 先看 CDP 的 `Runtime.exceptionThrown` |
| 点击播放无反应/无声 | webview preload 被 contextIsolation 隔离，页面拿不到 `window.ipcRenderer` | `contextBridge.exposeInMainWorld('ipcRenderer', bridge)` |
| `歌曲信息异常，正在尝试重新获取` / vkey `code 1000` | 登录 Cookie 默认 `SameSite=Lax`，`file://` 发起的跨站 XHR 不带 Cookie | Cookie 改 `SameSite=None` 并迁移旧配置 |
| 推荐页 `Object(...) is not a function` | 腾讯当前部署的 `doRemindViewPopup` 导出缺失 | 上游问题，官方 x86 客户端同样报错，不影响播放 |

---

## 10. 复现

脚本在 `scripts/qqmusic-1.1.8/`：

```text
build.sh           # 一键：解包 -> 解密 -> 打补丁 -> 换运行时 -> 重打包 -> 出 deb
decrypt-app.js     # 通过运行中的原程序 fs 层导出明文
patch-app.js       # webPreferences + remote + Cookie + preload 补丁
remote-preload.js  # 把 @electron/remote 挂回 electron.remote
preload-template.js # webview preload：contextBridge 暴露 ipcRenderer
package-deb.sh     # 组装 loong64 deb 并断言架构
vendor/@electron/remote/  # 预置 2.1.2，离线可用
```

依赖：

- Loongnix 25 loong64，已启用 LATX x86_64 binfmt（解密阶段只跑一次原程序）；
- 一个可用 X display（原程序要启动才能暴露解密加载器）；
- `node/npm`、`unzip`、`dpkg-deb`、`curl`、`python3`；
- loong64 Electron 22.3.27 zip（默认取自百度网盘构建缓存）。

```bash
cd scripts/qqmusic-1.1.8
./build.sh ~/下载/qqmusic_1.1.8_amd64.deb
# 产物：build/out/qqmusic_1.1.8+loong64.2_loong64.deb
```

可覆盖的环境变量：

```bash
ELECTRON_ZIP=/path/electron-v22.3.27-linux-loong64.zip
WORK=/path/to/build
INSPECT_PORT=9330
```

---

## 11. 未做/后续

- 下载、MV、评论、云盘等需要版权/账号的功能未做完整验证；
- 推荐页有一个上游 `doRemindViewPopup` 导出缺失错误（官方客户端同样报错），
  只影响提醒弹窗，不影响播放；
- 未禁用自动更新。若腾讯发布新版本，应用可能提示下载官方 x86 deb，
  不会自动覆盖当前 loong64 安装，但需要人工忽略；
- 未测试系统托盘、全局快捷键、桌面歌词的完整交互；
- 若将来 22.x 出现兼容问题，可直接用 `electron-v43.7.7-linux-loong64.zip`
  重跑同一套流程（AUR 已证明 Electron 44 可运行解密后的 asar）。
