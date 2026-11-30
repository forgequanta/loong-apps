# LX Music 桌面版 2.12.7（loong64）原生打包

本文记录在 **Loongnix GNU/Linux 25（loongarch64 / dpkg 架构 `loong64`）** 上，从源码构建 LX Music 桌面版 loong64 原生包的过程与结果。

上游 LX Music 官方不提供 loong64 的 Electron 二进制；这里不是改写 x86 产物，而是在本机**完整原生编译、原生打包**。最终已产出 `.deb`、`.tar.xz` 和 `.AppImage`，并在 GUI 里验证搜索、播放、出声正常。

源码分支：<https://github.com/forgequanta/lx-music-desktop>

---

## 1. 结论

| 项目 | 值 |
| --- | --- |
| 应用版本 | LX Music 2.12.7 |
| 架构 | `loongarch64`（dpkg `loong64`） |
| Electron | 43.7.7（社区移植版 `darkyzhou/electron-loong64`） |
| electron-builder | `@loongdotjs/electron-builder` 26.15.6 |
| 系统 | Loongnix GNU/Linux 25，内核 `6.6.52-loong64` |
| glibc | 2.41（要求 >= 2.38，即新世界 LoongArch） |
| Node / npm | v22.16.0 / 10.9.2 |
| 已发布 deb | `lx-music-desktop_2.12.7_loong64.deb`，103,562,632 字节 |
| deb SHA256 | `1246b91dfb9d5bf5ac43661ac028c20e28b77adea08ca6078205bd38437c23ce` |

Release 页面：<https://github.com/forgequanta/lx-music-desktop/releases/tag/v2.12.7-loong64>

deb 直链：<https://github.com/forgequanta/lx-music-desktop/releases/download/v2.12.7-loong64/lx-music-desktop_2.12.7_loong64.deb>

安装：

```bash
sudo dpkg -i lx-music-desktop_2.12.7_loong64.deb
```

---

## 2. 为什么要改打包流程

上游项目的几个环节都没有 loong64 支持：

1. **Electron**：官方 release 没有 `linux-loong64` 二进制，选用社区移植版 `darkyzhou/electron-loong64`，版本锁定在 `43.7.7`。
2. **electron-builder**：官方包不认识 `loong64` 目标，改用 `@loongdotjs/electron-builder` 26.15.6，并在 `build-config/electron-builder.js` 中按架构自动选择。
3. **better-sqlite3**：没有可用的 loong64 预编译文件。本项目在机器上用 Electron 43 的头文件原生编译，产物放在 `build-config/lib/better_sqlite3_linux-loong64.node`，打包时自动替换。
4. **deb**：electron-builder 的原生 deb 目标依赖 `fpm`，Loongnix 上没有现成环境，所以直接用 `dpkg-deb` 组装。
5. **AppImage**：官方 `appimage-tools-runtime` 不含 `runtime-loong64`，改用 `loong64/appimagetool` 的 loongarch64 版工具。

---

## 3. 一键构建

在 loong64 机器上准备好 Node.js >= 22、git、`curl`、`unzip`、`dpkg-deb` 后：

```bash
git clone https://github.com/forgequanta/lx-music-desktop.git
cd lx-music-desktop
./build-loong64.sh
# 或：npm run build:loong64
```

脚本依次完成：

1. 检查架构与必需命令；
2. `npm run install:loong64`：首次安装 npm 依赖，下载并解压 loong64 Electron，复制原生 `better-sqlite3`；
3. `npm run build`：webpack 生产编译；
4. 生成 `tar.xz` → `deb` → `AppImage`；
5. 校验主程序与 deb 的架构信息，打印产物列表。

重复打包且依赖未变时可跳过安装：

```bash
./build-loong64.sh --skip-install
```

如需自行编译 `better-sqlite3`（要 Python 3 / make / g++）：

```bash
cd node_modules/better-sqlite3
../.bin/node-gyp rebuild --release --target=43.7.7 --dist-url=https://electronjs.org/headers
cp build/Release/better_sqlite3.node ../../build-config/lib/better_sqlite3_linux-loong64.node
```

---

## 4. 产物与验证

成功构建后 `build/` 下有：

```text
lx-music-desktop-2.12.7-loong64.tar.xz     96M
lx-music-desktop_2.12.7_loong64.deb        99M
lx-music-desktop_2.12.7_loong64.AppImage  140M
```

可直接检查架构：

```bash
file build/linux-loong64-unpacked/lx-music-desktop
dpkg-deb -I build/lx-music-desktop_*_loong64.deb | grep Architecture
```

预期分别包含 `LoongArch` 与 `Architecture: loong64`。

验证情况：

- 主程序、原生模块均为 LoongArch ELF；
- 打包后的 `better-sqlite3` 从 `app.asar` 中加载正常；
- 本地音频链路（Web Audio）事件与进度正常，`ctxState: running`、`sampleRate: 48000`；
- GUI 中搜索歌曲并播放，已确认出声、进度条走动。

---

## 5. 备注

- Electron 版本被固定为 `43.7.7`，因为这是 `darkyzhou/electron-loong64` 提供的版本；升级 Electron 时需同步重新编译 `better-sqlite3`。
- AppImage 运行时会出现 `APPIMAGE env is not defined, current application is not an AppImage` 警告，来自 `electron-updater` 的自动更新检测，不影响播放。
- 启动时出现 `Failed to initialize cpuinfo`、GPU/OpenGL 初始化失败等日志，是本机图形环境限制，不影响应用启动和音频播放。
- `~/.config/lx-music-desktop/LxDatas/` 是应用数据目录，升级或重装 deb 不会清除。
