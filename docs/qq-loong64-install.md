# Loongnix 25 安装 QQ loongarch64 deb（修正架构名）

本文记录在 **Loongnix GNU/Linux 25（loong64）** 上从腾讯提供的 `loongarch64` deb 安装 QQ 的完整过程。

关键点：这个包**不是系统缺依赖**，而是 `DEBIAN/control` 里的架构名写成了内核名 `loongarch64`。Debian 系打包应使用 dpkg 架构名 `loong64`。只修正这一处元数据即可正常安装，程序文件不需要改动。

转换使用 AOSC 的 `loong64-it` 脚本，只用它修改 deb 元数据。

---

## 1. 结论

本次实测结果：

| 项目 | 结果 |
| --- | --- |
| 安装包 | `QQ_3.2.35_261103_loongarch64_01.deb` |
| 包内版本 | `linuxqq 3.2.35-54395` |
| 原始架构字段 | `Architecture: loongarch64` |
| 修正后架构字段 | `Architecture: loong64` |
| 转换工具 | `loong64-it`（仅转换元数据） |
| 安装方式 | 转换后交给 `apt` 安装 |
| 系统升级 | 0 个 |
| 软件卸载 | 0 个 |
| 启动验证 | 通过，出现 QQ 窗口 |

需要注意：

1. **不要直接 `dpkg -i` 原始包。**
   - 直接安装会因为架构名不受 dpkg 识别而失败或产生不一致状态。

2. **不要给系统添加 `loongarch64` 作为 foreign architecture。**
   - `loongarch64` 是 CPU/内核名，不是 Debian 包架构名。
   - 正确名称是 `loong64`。

3. **不要使用 `--force-architecture`、`--force-depends` 等强制参数。**
   - 正确做法是只改包元数据。

4. `libgtk-3-0`、`libatspi2.0-0` 等旧名字不是问题。
   - 本机的 `t64` 包已经通过 `Provides` 提供了这些名字。

5. **不需要额外兼容组件。**
   - 本机没有安装额外兼容包，QQ 已实际启动出窗口。
   - `/lib64/ld.so.1` 由 Loongnix 自带兼容层提供，不需要为 QQ 再引入别的运行时。

---

## 2. 环境信息

实测环境：

| 项目 | 值 |
| --- | --- |
| 系统 | Loongnix GNU/Linux 25 |
| 架构 | `loongarch64` / dpkg `loong64` |
| 内核 | `6.6.52-loong64` |
| glibc | `2.41-13.lnd.1` |
| 桌面 | KDE / X11，`DISPLAY=:0` |
| 原始 deb 大小 | `181810658` 字节（约 174 MiB） |
| 安装后占用 | 约 `690 MiB` |
| SHA256 | `e41dcfcf6729610e5db9a5090964fb01f4487f85f27858301f0c9d3eee747d58` |

检查命令：

```bash
uname -m
dpkg --print-architecture
ldd --version | head -1
uname -r

SRC='/home/<user>/下载/QQ_3.2.35_261103_loongarch64_01.deb'
sha256sum "$SRC"
```

预期：

```text
loongarch64
loong64
... 2.41 ...
6.6.52-loong64
e41dcfcf6729610e5db9a5090964fb01f4487f85f27858301f0c9d3eee747d58  /home/<user>/下载/QQ_3.2.35_261103_loongarch64_01.deb
```

如果文件名或版本不同，后面命令中的路径和版本号要相应调整。

---

## 3. 问题分析

### 3.1 直接安装会报依赖错误

模拟安装：

```bash
SRC='/home/<user>/下载/QQ_3.2.35_261103_loongarch64_01.deb'
apt-get -s install "$SRC"
```

典型输出：

```text
下列软件包有未满足的依赖关系：
 linuxqq:loongarch64 : 依赖: libgtk-3-0:loongarch64 但无法安装它
                       依赖: libnotify4:loongarch64 但无法安装它
                       依赖: libnss3:loongarch64 但无法安装它
                       依赖: libxss1:loongarch64 但无法安装它
                       依赖: libxtst6:loongarch64 但无法安装它
                       依赖: libatspi2.0-0:loongarch64 但无法安装它
                       依赖: libuuid1:loongarch64 但无法安装它
                       依赖: libsecret-1-0:loongarch64 但无法安装它
```

这看起来像缺库，但实际上是 apt 按包声明的架构去查找依赖，变成了：

```text
libgtk-3-0:loongarch64
libnotify4:loongarch64
...
```

本机 dpkg 架构是 `loong64`，没有 `loongarch64` 这个包架构，所以全部“无候选”。

### 3.2 查看原始 control

不能直接只看 `dpkg-deb -f`，它可能经过架构映射。要读包里的 control 原文：

```bash
SRC='/home/<user>/下载/QQ_3.2.35_261103_loongarch64_01.deb'
dpkg-deb --ctrl-tarfile "$SRC" | tar -xO ./control
```

关键内容：

```text
Package: linuxqq
Version: 3.2.35-54395
Architecture: loongarch64
Depends: libgtk-3-0, libnotify4, libnss3, libxss1, libxtst6, xdg-utils, libatspi2.0-0, libuuid1, libsecret-1-0
Recommends: libappindicator3-1
```

其中：

```text
Architecture: loongarch64
```

就是根因。

> 注意：`dpkg-deb -f "$SRC" Architecture` 在本机可能显示为 `loong64`，这是 dpkg 的架构映射结果，不代表包内原文就是 `loong64`。排错时务必直接读 control 原文。

### 3.3 依赖其实已经满足

检查旧名字是否由 t64 包提供：

```bash
dpkg-query -W -f='${Package}: ${Provides}\n' \
  libgtk-3-0t64 libatspi2.0-0t64 libayatana-appindicator3-1
```

预期：

```text
libgtk-3-0t64: gtk3-binver-3.0.0, libgtk-3-0 (= 3.24.49-3)
libatspi2.0-0t64: libatspi2.0-0 (= 2.56.2-1)
libayatana-appindicator3-1: libappindicator3-1 (= 12.10)
```

其他依赖也已安装：

```bash
dpkg-query -W -f='${Package} ${Version} ${Status}\n' \
  libnotify4 libnss3 libxss1 libxtst6 xdg-utils libuuid1 libsecret-1-0
```

所以真正需要修的只有架构字段。

---

## 4. 用 loong64-it 一步转换包架构

`loong64-it` 只做包元数据转换，不安装任何组件，也不修改程序文件：

- 把 `Architecture: loongarch64` 改成 `Architecture: loong64`
- 重建 `control.tar`
- 把输出文件名中的 `loongarch64` 替换为 `loong64`
- `data.tar` 保持不变
- 不改 `Depends` / `Recommends`

### 4.1 下载脚本并转换

以下命令在普通用户下执行即可，转换完成后再用 `sudo` 安装。

```bash
SRC='/home/<user>/下载/QQ_3.2.35_261103_loongarch64_01.deb'
WORK='/tmp/qq-loong64-it'
OUT="$WORK/QQ_3.2.35_261103_loong64_01.deb"

mkdir -p "$WORK"
cd "$WORK"

curl -fsSLO \
  https://raw.githubusercontent.com/AOSC-Dev/loong64-it/refs/heads/master/loong64-it.bash

bash loong64-it.bash "$SRC"

ls -lh "$OUT"
```

> 脚本会把转换后的包写到当前目录，因此先 `cd` 到 `$WORK`。脚本对含空格的路径处理不严谨，建议保持路径无空格。

检查转换结果：

```bash
dpkg-deb --ctrl-tarfile "$OUT" | tar -xO control | \
  grep -E '^(Package|Version|Architecture|Depends|Recommends):'
```

预期：

```text
Package: linuxqq
Version: 3.2.35-54395
Architecture: loong64
Depends: libgtk-3-0, libnotify4, libnss3, libxss1, libxtst6, xdg-utils, libatspi2.0-0, libuuid1, libsecret-1-0
Recommends: libappindicator3-1
```

> 脚本重建的 control 包内条目是 `control`，不是原始包的 `./control`，`dpkg` 可以正常识别。

确认程序数据没有变化：

```bash
for a in "$SRC" "$OUT"; do
  printf '%s: ' "$(basename "$a")"
  ar p "$a" data.tar.xz | sha256sum | cut -d' ' -f1
done
```

预期两个哈希一致：

```text
QQ_3.2.35_261103_loongarch64_01.deb: 240336b6e8d8f0b38237a8b4d446cc8ebe5ccc5986c9e6f491d017026b334cdb
QQ_3.2.35_261103_loong64_01.deb: 240336b6e8d8f0b38237a8b4d446cc8ebe5ccc5986c9e6f491d017026b334cdb
```

### 4.2 备选：手工修改 control

如果无法下载脚本，也可以手工完成同样的元数据修改：

```bash
SRC='/home/<user>/下载/QQ_3.2.35_261103_loongarch64_01.deb'
WORK='/tmp/qq-loong64-fix'
OUT="$WORK/linuxqq_3.2.35-54395_loong64_fixed.deb"

rm -rf "$WORK"
mkdir -p "$WORK/pkg"
dpkg-deb -R "$SRC" "$WORK/pkg"

sed -i -E \
  's/^Architecture:[[:space:]]*loongarch64[[:space:]]*$/Architecture: loong64/' \
  "$WORK/pkg/DEBIAN/control"

grep -E '^(Package|Version|Architecture|Depends|Recommends):' \
  "$WORK/pkg/DEBIAN/control"

dpkg-deb -b --root-owner-group "$WORK/pkg" "$OUT"
```

`--root-owner-group` 用于让重建后的 deb 内文件属主为 `root:root`。

---

## 5. 安装

以下路径按 `loong64-it` 的输出；如果使用 4.2 备选方案，请改成对应路径。

先模拟，确认没有系统升级或卸载：

```bash
OUT='/tmp/qq-loong64-it/QQ_3.2.35_261103_loong64_01.deb'
apt-get -s install "$OUT"
```

预期：

```text
下列【新】软件包将被安装：
  linuxqq
升级了 0 个软件包，新安装了 1 个软件包，要卸载 0 个软件包
Inst linuxqq (3.2.35-54395 local-deb [loong64])
```

确认无误后安装：

```bash
sudo env DEBIAN_FRONTEND=noninteractive \
  apt-get install -y --no-install-recommends \
  /tmp/qq-loong64-it/QQ_3.2.35_261103_loong64_01.deb
```

如果模拟结果出现任何升级、卸载或依赖变更，先停止，不要继续安装。

---

## 6. 安装后检查

```bash
dpkg-query -W -f='${Package} ${Version} ${Architecture} ${Status}\n' linuxqq

ls -l /usr/bin/qq
ls -l /opt/QQ/qq
ls -l /opt/QQ/chrome-sandbox

find /usr/share/applications /usr/share/icons -maxdepth 3 -iname '*qq*'

dpkg --audit
df -h /
```

预期：

```text
linuxqq 3.2.35-54395 loong64 install ok installed
/usr/bin/qq -> /opt/QQ/qq
-rwsr-xr-x ... /opt/QQ/chrome-sandbox
/usr/share/applications/qq.desktop
/usr/share/icons/hicolor/512x512/apps/qq.png
```

`chrome-sandbox` 是 Electron 常见的 setuid sandbox，安装脚本会执行：

```bash
ln -sf '/opt/QQ/qq' '/usr/bin/qq'
chmod 4755 '/opt/QQ/chrome-sandbox'
update-mime-database /usr/share/mime || true
update-desktop-database /usr/share/applications || true
```

---

## 7. 启动验证

### 7.1 正常启动

从桌面菜单点击 **QQ**，或在普通用户会话中直接运行：

```bash
qq
```

不要以 root 直接运行 Electron 应用；root 下会出现：

```text
Running as root without --no-sandbox is not supported.
```

如果需要从 root 会话代跑验证，请用普通用户身份：

```bash
XA="$(runuser -u <user> -- bash -lc 'printf "%s" "${XAUTHORITY:-$HOME/.Xauthority}"')"

runuser -u <user> -- env \
  HOME=/home/<user> DISPLAY=:0 XAUTHORITY="$XA" \
  timeout 25s /usr/bin/qq
```

另一个终端可检查进程和窗口：

```bash
pgrep -x -a qq
xwininfo -root -tree | grep -i QQ
```

预期能看到类似：

```text
/usr/bin/qq
/opt/QQ/qq --type=zygote
0x... "QQ": ("qq" "QQ") 320x460+800+283
```

使用 `timeout 25s` 时退出码 `124` 表示进程一直存活到超时，是正常现象，不是崩溃。

### 7.2 显卡驱动警告

默认启动时可能出现：

```text
libGL error: pci id for fd ...: 0014:7a36, driver (null)
libGL error: No driver found
libGL error: failed to load driver: (null)
```

这与本机 gsgpu / loonggpu 的 EGL/GBM 驱动有关，Clash Verge 也遇到过同类问题。窗口仍能出现时不一定需要处理。

如果出现黑屏或渲染异常，可用软件渲染启动：

```bash
env LIBGL_ALWAYS_SOFTWARE=1 \
  MESA_LOADER_DRIVER_OVERRIDE=swrast \
  GBM_BACKEND=dri \
  qq
```

实测使用该组变量后，`libGL error` 行数为 0。

日志里还可能出现：

```text
ContextResult::kFatalFailure: WebGL1 blocklisted
```

这是 Chromium 的 GPU 黑名单提示，不影响 QQ 主窗口启动。

### 7.3 关于 ldd 的误导性输出

对主程序执行：

```bash
ldd /opt/QQ/qq | grep -E 'GLIBC_2\.27|GLIBC_2\.28' || true
```

可能看到：

```text
version `GLIBC_2.27' not found
version `GLIBC_2.28' not found
```

但 QQ 自带 `liblinux_compat.so`，并且 `/lib64/ld.so.1` 指向 Loongnix 自带的 `/usr/local/app-compat/usr/lib/loongarch64-linux-gnu/ld-2.28.so`，实测可以启动到 GUI。不要为了消除这些提示去安装旧版 glibc 或改动系统库。

---

## 8. 卸载

```bash
sudo apt-get purge linuxqq
```

postrm 会删除 `/usr/bin/qq` 符号链接，包内文件也会由 dpkg 清理。

卸载后可检查：

```bash
dpkg-query -W -f='${Package} ${Status}\n' linuxqq 2>/dev/null || echo 'linuxqq removed'
ls -l /usr/bin/qq 2>/dev/null || echo '/usr/bin/qq removed'
```

---

## 9. 不要做的事

- 不要 `dpkg -i` 原始包。
- 不要 `dpkg --add-architecture loongarch64`。
- 不要使用 `--force-architecture` 或 `--force-depends`。
- 不要为了旧依赖名安装 `libgtk-3-0`、`libatspi2.0-0` 等老包，或降级 `t64` 包。
- 不要提升 Debian sid 源优先级来“解决”这个包的问题。
- 不要只根据 `dpkg-deb -f ... Architecture` 判断包架构，必须读原始 control。
- 不要对已经转换过的包再次运行 `loong64-it`。
- 不要在含空格的目录中运行脚本。
- 不要为 QQ 额外引入兼容运行时；本机现有环境已验证可用。
- 不要以 root 直接运行 QQ。

---

## 10. 清理临时文件

安装完成后可以删除临时目录：

```bash
rm -rf /tmp/qq-loong64-it /tmp/qq-loong64-fix
```

原始 deb 可以保留在下载目录，也可以自行删除；它没有被安装脚本修改。
