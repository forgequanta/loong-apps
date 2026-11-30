# Loongnix 25 安装 VSCodium（AOSC loongarch64 包，解包运行）

本文记录在 **Loongnix GNU/Linux 25（dpkg 架构 `loong64`）** 上，使用 AOSC OS 提供的 `vscodium` loongarch64 二进制包，通过**解包而不注册 dpkg**的方式安装并使用的过程。

关键点：AOSC 的包是 `.deb`，但依赖名是 AOSC 自己的软件集命名（`alsa-lib`、`gtk-3`、`gconf`、`x11-lib` 等），与 Debian 系的 `libasound2`、`libgtk-3-0`、`libnss3` 等不一致。因此**不要直接 `dpkg -i`，也不要把 AOSC 源整段加进 apt**；只解包使用即可。实测解包后的 Electron 主程序在本机可直接启动。

---

## 1. 结论

| 项目 | 结果 |
| --- | --- |
| 系统 | Loongnix GNU/Linux 25 |
| dpkg 架构 | `loong64` |
| 选用的包 | AOSC OS `vscodium` 1.143.17183 |
| 包格式 | `.deb` |
| 包内架构字段 | `loongarch64`（dpkg 会识别为 `loong64`） |
| 安装方式 | 解包到 `/opt/vscodium`，不进 dpkg 数据库 |
| 命令入口 | `$HOME/bin/codium` -> `/opt/vscodium/codium` |
| 桌面入口 | `$HOME/.local/share/applications/vscodium.desktop` |
| 日志 | `/tmp/vscodium.log` |
| 启动验证 | 通过，`codium .` 立即返回，进程后台存活 |

需要注意：

1. **不要直接 `dpkg -i` 原始包。**
   - 会因 AOSC 特有依赖名而失败，或留下不健康的 dpkg 状态。
2. **不要把 AOSC 源加入 apt。**
   - 混用两套源可能顶掉基础库版本。
3. **不要使用 `--force-depends` / `--force-architecture`。**
   - 正确做法是只解包，不注册包管理数据库。
4. **这不是系统级安装。**
   - `dpkg -l` 查不到；升级需要手动重新下载解包。
5. 终端里不再打印日志；日志统一写到 `/tmp/vscodium.log`。

---

## 2. 背景排查

### 2.1 本机已配置的源

本机配置了：

- Loongnix 25 官方源：`loongnix-stable` / `loongnix-security` / `loongnix-thirdparty`
- Loongapps 源
- Debian unstable 源

### 2.2 这些源里都没有编辑器本体

```bash
apt-cache search vscodium     # 空
apt-cache search codium       # 空
apt-cache search code-oss     # 空
apt-cache search vscode       # 只有 node-vscode-* 协议/LSP 库
```

直接检索 Loongnix 的 `Packages` 索引，也只命中这些库：

```text
node-vscode-debugprotocol
node-vscode-jsonrpc
node-vscode-languageserver
node-vscode-languageserver-protocol
...
```

Debian unstable 的 `loong64` 索引里同样没有 `code-oss` / `codium` / `code`。

### 2.3 官方上游也没有 loong64 构建

- 微软 VS Code 下载接口对 `x64`、`arm64` 返回 302，对 `loong64` / `loongarch64` 返回 404。
- VSCodium 官方 apt 源文档写明只支持 `amd64 arm64`；GitHub release 只有 `amd64`、`arm64`、`armhf`、`ppc64el` 的 deb。

因此只能从龙架构社区的移植包里选。

### 2.4 两个可选社区包

| 来源 | 包 | 格式 | 可用性 |
| --- | --- | --- | --- |
| Loong Arch Linux | `code-1.138.0-2-loong64.pkg.tar.zst` | Arch `pkg.tar.zst` | 需要解包运行，依赖 `electron42` 等 |
| AOSC OS | `vscodium_1.143.17183-0_loongarch64.deb` | Debian `.deb` | 解包后本机实测可运行 |

本文选择 AOSC 的包，因为它更接近 Debian 包格式，且实测动态库全部可解析。

---

## 3. 下载

```bash
URL='https://repo.aosc.io/debs/pool/stable/main/v/vscodium_1.143.17183-0_loongarch64.deb'
DEST="$HOME/下载/vscodium_1.143.17183-0_loongarch64.deb"

curl -fL --retry 2 -o "$DEST" "$URL"
sha256sum "$DEST"
```

预期 SHA256：

```text
9fc77ea86ca5c3647b816e14877b01688ee973c79cb87cf130cf8cf119fce0aa
```

包元信息：

```bash
dpkg-deb -I "$DEST" | grep -E '^(Package|Version|Architecture|Installed-Size|Depends|Provides):'
```

输出要点：

```text
Package: vscodium
Version: 1.143.17183
Architecture: loongarch64
Installed-Size: 983304
Provides: codium
Depends: alsa-lib, at-spi2-core, cups, desktop-file-utils, fontconfig, gtk-3, gconf, libnotify, libsecret, nss, x11-lib
```

这里的 `Depends` 是 AOSC 内部包名，不能直接交给 apt 解析。

---

## 4. 安装（解包到 /opt）

### 4.1 解包

```bash
sudo mkdir -p /opt/vscodium
sudo dpkg-deb -x "$HOME/下载/vscodium_1.143.17183-0_loongarch64.deb" /opt/vscodium
```

如果没有 sudo 权限，也可以先解包到用户目录，再整体移动：

```bash
mkdir -p "$HOME/.local/opt"
dpkg-deb -x "$HOME/下载/vscodium_1.143.17183-0_loongarch64.deb" "$HOME/.local/opt/vscodium"
# 之后再迁移到 /opt/vscodium
```

### 4.2 主程序

主程序实际位置：

```text
/opt/vscodium/usr/lib/vscodium/codium
```

自带的动态库（`libffmpeg.so`、`libEGL.so`、`libGLESv2.so` 等）与主程序同目录，主程序的 RPATH 是 `$ORIGIN`，所以从任何位置启动都能找到这些库。

验证系统库是否齐全：

```bash
ldd /opt/vscodium/usr/lib/vscodium/codium 2>&1 | grep 'not found' || echo '全部可解析'
```

预期输出：

```text
全部可解析
```

### 4.3 后台启动脚本

创建 `/opt/vscodium/codium`：

```sh
#!/bin/sh
nohup /opt/vscodium/usr/lib/vscodium/codium "$@" </dev/null >>/tmp/vscodium.log 2>&1 &
```

赋权：

```bash
chmod +x /opt/vscodium/codium
```

作用：

- `nohup` 让程序脱离终端，关闭终端不会退出；
- `</dev/null` 避免等待 stdin；
- `>>/tmp/vscodium.log 2>&1` 把 stdout/stderr 收进日志，不再刷控制台；
- 结尾 `&` 让命令立即返回，不占前台。

### 4.4 桌面入口

创建 `$HOME/.local/share/applications/vscodium.desktop`：

```ini
[Desktop Entry]
Type=Application
Name=VSCodium
GenericName=Code Editor
Comment=Visual Studio Code - Open Source
Exec=/opt/vscodium/codium %F
Icon=/opt/vscodium/usr/share/pixmaps/vscodium.png
Terminal=false
Categories=Development;IDE;TextEditor;
StartupWMClass=VSCodium
```

刷新桌面数据库（若命令存在）：

```bash
command -v update-desktop-database >/dev/null && \
  update-desktop-database "$HOME/.local/share/applications"
```

---

## 5. 让控制台能直接调用 `codium`

如果 `/usr/local/bin` 没有写权限，用用户级 `~/bin` 即可。

```bash
mkdir -p "$HOME/bin"
ln -sfn /opt/vscodium/codium "$HOME/bin/codium"
```

由于图形终端启动的 bash 通常是**非登录 shell**，只读 `~/.bashrc`，不读 `~/.profile`，所以要在 `~/.bashrc` 末尾加入：

```bash
# User-local executables (e.g. codium)
case ":$PATH:" in
    *":$HOME/bin:"*) ;;
    *) PATH="$HOME/bin:$PATH" ;;
esac
```

让当前终端生效：

```bash
source ~/.bashrc
```

验证：

```bash
command -v codium
```

预期：

```text
/home/<user>/bin/codium
```

若有 root 权限，也可以做系统级命令入口：

```bash
sudo ln -s /opt/vscodium/codium /usr/local/bin/codium
```

---

## 6. 使用与验证

启动当前目录：

```bash
codium .
```

预期行为：

- 命令几乎立即返回，不占前台；
- 终端不打印任何日志；
- VSCodium 窗口正常打开。

查看被重定向的日志：

```bash
tail -f /tmp/vscodium.log
```

日志里常见 GPU/ANGLE/VAAPI 报错，例如：

```text
Could not create a backing OpenGL context
vaInitialize failed: unknown libva error
Exiting GPU process due to errors during initialization
```

这些属于当前环境没有可用 GPU/EGL 上下文，不影响编辑器基本使用；日志已被隔离，不会污染终端。

检查进程：

```bash
pgrep -af '/opt/vscodium/usr/lib/vscodium/codium' | head
```

---

## 7. 升级与卸载

### 升级

1. 从 AOSC 仓库下载新版本 deb；
2. 核对 SHA256；
3. 重新解包覆盖 `/opt/vscodium`：

```bash
sudo dpkg-deb -x "$HOME/下载/<新版本>.deb" /opt/vscodium
```

`/opt/vscodium/codium`、桌面入口和 `~/bin/codium` 软链不需要重建。

### 卸载

```bash
rm -f "$HOME/bin/codium"
rm -f "$HOME/.local/share/applications/vscodium.desktop"
sudo rm -rf /opt/vscodium
rm -f /tmp/vscodium.log
```

用户配置和缓存保留在：

```text
$HOME/.config/VSCodium
$HOME/.vscode-oss-shared
```

需要彻底清理时再手动删除。

---

## 8. 经验总结

1. **龙架构生态里，Arch  ports 和 AOSC 往往比 Debian 官方源更快提供桌面应用。**
2. **`.deb` 不等于“可以直接 apt/dpkg 安装”。** AOSC 包名体系与 Debian 不同，直接安装会依赖错乱。
3. **解包运行是跨发行版移植 Desktop/Electron 应用的低成本方案。**
   - 前提是 CPU 架构一致、glibc 兼容、实际需要的 `.so` 都能解析。
4. **RPATH `$ORIGIN` + 自带 `libffmpeg.so`** 让 Electron 应用更容易被整体搬迁。
5. **控制台体验要单独处理：** 后台脚本 + 日志重定向比只加 `&` 更可靠。
6. **非登录 shell 只读 `~/.bashrc`**，用户级 PATH 要写在这里，写 `~/.profile` 可能不生效。
