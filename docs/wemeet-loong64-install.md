# Loongnix 25 安装腾讯会议 loongarch64 deb（修正架构名）

本文记录在 **Loongnix GNU/Linux 25（loong64）** 上安装腾讯会议
`TencentMeeting_0300000000_3.26.10.401_loongarch64_*.deb` 的过程。

和 [QQ 的安装记录](qq-loong64-install.md) 一样，这个包**不缺依赖**，问题在于
`DEBIAN/control` 里的架构名写成了内核名 `loongarch64`，而 Debian 系 dpkg 使用的
架构名是 `loong64`。只修正这一处元数据即可正常安装，包内程序文件不需要改动。

---

## 1. 结论

| 项目 | 结果 |
| --- | --- |
| 安装包 | `TencentMeeting_0300000000_3.26.10.401_loongarch64_default.publish.officialwebsite.deb` |
| 包内版本 | `wemeet 3.26.10.401` |
| 原始架构字段 | `Architecture: loongarch64` |
| 修正后架构字段 | `Architecture: loong64` |
| 转换工具 | `loong64-it`（仅转换元数据） |
| 安装方式 | 转换后交给 `apt` 安装 |
| 系统升级 | 0 个 |
| 软件卸载 | 0 个 |
| 启动验证 | 通过，出现“腾讯会议”登录窗口 |

需要注意：

1. **不要直接 `dpkg -i` 原始包。**
2. **不要给系统添加 `loongarch64` 作为 foreign architecture。**
3. **不要使用 `--force-architecture`、`--force-depends`。**
4. 包依赖的库本机都已安装，`t64` 包也通过 `Provides` 提供了旧包名。
5. 包内自带 Qt 5.15、WebEngine 和大部分运行库，不需要额外兼容组件。
6. 程序通过 Loongnix 自带的 `/lib64/ld.so.1`（兼容 glibc 2.28）启动，
   不要为了 `ldd` 的 `GLIBC_2.27 not found` 提示去替换系统 glibc。

---

## 2. 环境信息

| 项目 | 值 |
| --- | --- |
| 系统 | Loongnix GNU/Linux 25 |
| 架构 | `loongarch64` / dpkg `loong64` |
| 内核 | `6.6.52-loong64` |
| glibc | `2.41-13.lnd.1` |
| 桌面 | KDE / X11，`DISPLAY=:0` |
| 原始 deb 大小 | `174854572` 字节（约 167 MiB） |
| 原始 deb SHA256 | `2746b5f411500de9d95a3f3db565d251c27b924388b254e788f840398fffe00e` |

检查命令：

```bash
uname -m
dpkg --print-architecture
ldd --version | head -1
uname -r

SRC='/home/<user>/下载/TencentMeeting_0300000000_3.26.10.401_loongarch64_default.publish.officialwebsite.deb'
sha256sum "$SRC"
```

预期：

```text
loongarch64
loong64
... 2.41 ...
6.6.52-loong64
2746b5f411500de9d95a3f3db565d251c27b924388b254e788f840398fffe00e  .../TencentMeeting_...deb
```

---

## 3. 问题分析

### 3.1 直接安装会报依赖错误

```bash
SRC='/home/<user>/下载/TencentMeeting_0300000000_3.26.10.401_loongarch64_default.publish.officialwebsite.deb'
apt-get -s install "$SRC"
```

典型输出：

```text
下列软件包有未满足的依赖关系：
 wemeet:loongarch64 : 依赖: libnss3:loongarch64 但无法安装它
                      依赖: libx11-6:loongarch64 但无法安装它
                      依赖: libpulse0:loongarch64 但无法安装它
                      依赖: libgcrypt20:loongarch64 但无法安装它
                      依赖: libdbus-1-3:loongarch64 但无法安装它
                      依赖: libsystemd0:loongarch64 但无法安装它
                      依赖: libudev1:loongarch64 但无法安装它
```

这不是缺库，而是 apt 按 `loongarch64` 这个不存在的包架构去找依赖，全部“无候选”。

### 3.2 查看原始 control

```bash
SRC='/home/<user>/下载/TencentMeeting_0300000000_3.26.10.401_loongarch64_default.publish.officialwebsite.deb'
dpkg-deb --ctrl-tarfile "$SRC" | tar -xO ./control
```

关键内容：

```text
Package: wemeet
Version: 3.26.10.401
Architecture: loongarch64
Depends: libnss3,libx11-6,desktop-file-utils,libpulse0,libgcrypt20,libdbus-1-3,libsystemd0,libudev1
```

### 3.3 依赖已经满足

```bash
dpkg-query -W -f='${Package} ${Version} ${Status}\n' \
  libnss3 libx11-6 desktop-file-utils libpulse0 libgcrypt20 \
  libdbus-1-3 libsystemd0 libudev1
```

本机这些库均为 `install ok installed`，所以真正需要修的只有架构字段。

---

## 4. 用 loong64-it 转换包架构

```bash
SRC='/home/<user>/下载/TencentMeeting_0300000000_3.26.10.401_loongarch64_default.publish.officialwebsite.deb'
WORK='/tmp/wemeet-loong64-it'

mkdir -p "$WORK"
cd "$WORK"

curl -fsSLO \
  https://raw.githubusercontent.com/AOSC-Dev/loong64-it/refs/heads/master/loong64-it.bash

bash loong64-it.bash "$SRC"
ls -lh
```

输出文件为：

```text
/tmp/wemeet-loong64-it/TencentMeeting_0300000000_3.26.10.401_loong64_default.publish.officialwebsite.deb
```

检查转换结果：

```bash
OUT="$WORK/TencentMeeting_0300000000_3.26.10.401_loong64_default.publish.officialwebsite.deb"

dpkg-deb --ctrl-tarfile "$OUT" | tar -xO control | \
  grep -E '^(Package|Version|Architecture|Depends):'
```

预期：

```text
Package: wemeet
Version: 3.26.10.401
Architecture: loong64
Depends: libnss3,libx11-6,desktop-file-utils,libpulse0,libgcrypt20,libdbus-1-3,libsystemd0,libudev1
```

确认程序数据没有变化：

```bash
for a in "$SRC" "$OUT"; do
  printf '%s: ' "$(basename "$a")"
  ar p "$a" data.tar.xz | sha256sum | cut -d' ' -f1
done
```

本次实测两个哈希一致：

```text
TencentMeeting_..._loongarch64_...deb: 4193f1b4e306595974a9a21bde3fa79c502c2968f1dc9ee0ca50e79378c70862
TencentMeeting_..._loong64_...deb:     4193f1b4e306595974a9a21bde3fa79c502c2968f1dc9ee0ca50e79378c70862
```

### 4.1 备选：手工修改 control

```bash
SRC='/home/<user>/下载/TencentMeeting_0300000000_3.26.10.401_loongarch64_default.publish.officialwebsite.deb'
WORK='/tmp/wemeet-loong64-fix'
OUT="$WORK/wemeet_3.26.10.401_loong64_fixed.deb"

rm -rf "$WORK"
mkdir -p "$WORK/pkg"
dpkg-deb -R "$SRC" "$WORK/pkg"

sed -i -E \
  's/^Architecture:[[:space:]]*loongarch64[[:space:]]*$/Architecture: loong64/' \
  "$WORK/pkg/DEBIAN/control"

dpkg-deb -b --root-owner-group "$WORK/pkg" "$OUT"
```

---

## 5. 安装

```bash
OUT='/tmp/wemeet-loong64-it/TencentMeeting_0300000000_3.26.10.401_loong64_default.publish.officialwebsite.deb'

apt-get -s install "$OUT"
```

预期：

```text
下列【新】软件包将被安装：
  wemeet
升级了 0 个软件包，新安装了 1 个软件包，要卸载 0 个软件包
Inst wemeet (3.26.10.401 local-deb [loong64])
```

确认无误后安装：

```bash
sudo env DEBIAN_FRONTEND=noninteractive \
  apt-get install -y --no-install-recommends \
  "$OUT"
```

> 当前会话没有可用的免密 sudo 时，也可以用 `pkexec` 触发桌面授权窗口：
>
> ```bash
> pkexec env DEBIAN_FRONTEND=noninteractive \
>   apt-get install -y --no-install-recommends "$OUT"
> ```
>
> 注意 `pkexec` 会切换工作目录，包路径要用绝对路径。

如果模拟结果出现任何升级、卸载或依赖变更，先停止，不要继续安装。

---

## 6. 安装后检查

```bash
dpkg-query -W -f='${Package} ${Version} ${Architecture} ${Status}\n' wemeet
dpkg --audit

ls -l /opt/wemeet/wemeetapp.sh
ls -l /opt/wemeet/bin/wemeetapp
ls -l /usr/share/applications/wemeetapp.desktop

df -h /
```

预期：

```text
wemeet 3.26.10.401 loong64 install ok installed
-rwxr-xr-x ... /opt/wemeet/wemeetapp.sh
-rwxr-xr-x ... /opt/wemeet/bin/wemeetapp
-rwxr-xr-x ... /usr/share/applications/wemeetapp.desktop
```

`dpkg --audit` 应无输出。

腾讯会议的 deb **不会创建 `/usr/bin/wemeet` 符号链接**，启动入口是：

- 桌面菜单里的“腾讯会议”，对应 `wemeetapp.desktop`
- 命令：`/opt/wemeet/wemeetapp.sh`

`wemeetapp.sh` 会设置 `LD_LIBRARY_PATH=/opt/wemeet/lib`、`QT_PLUGIN_PATH=/opt/wemeet/plugins`，
并检查 Wayland 会话。

---

## 7. 启动验证

在普通用户会话中执行：

```bash
/opt/wemeet/wemeetapp.sh
```

或从桌面菜单点击“腾讯会议”。不要以 root 运行。

本次实测 15 秒后可见窗口：

```text
wemeetapp
/opt/wemeet/bin/QtWebEngineProcess --type=zygote ...
0x... "腾讯会议": ("wemeetapp" "wemeetapp") 377x669+771+178
```

日志中的显卡警告与 QQ 相同，窗口仍能正常出现：

```text
libGL error: pci id for fd 10: 0014:7a36, driver (null)
libGL error: No driver found
libGL error: failed to load driver: (null)
/usr/share/libldrm/gsgpu.ids: 没有那个文件或目录
```

如果出现黑屏或渲染异常，可改用软件渲染：

```bash
env LIBGL_ALWAYS_SOFTWARE=1 \
  MESA_LOADER_DRIVER_OVERRIDE=swrast \
  GBM_BACKEND=dri \
  /opt/wemeet/wemeetapp.sh
```

### 7.1 关于 ldd 的误导性输出

直接对主程序执行 `ldd` 可能看到：

```text
version `GLIBC_2.27' not found
```

这是因为本机系统 glibc 2.41 的版本节点从 `GLIBC_2.36` 起，而程序链接的是旧版
`GLIBC_2.27`。包内主程序的 interpreter 是 `/lib64/ld.so.1`，该路径由 Loongnix
指向自带的 `app-compat` 兼容加载器（glibc 2.28），实际启动时会使用兼容运行时。
实测可以正常启动到登录窗口，**不要**为消除这个提示去替换系统 glibc 或添加旧库。

---

## 8. 卸载

```bash
sudo apt-get purge wemeet
```

检查：

```bash
dpkg-query -W -f='${Package} ${Status}\n' wemeet 2>/dev/null || echo 'wemeet removed'
```

---

## 9. 不要做的事

- 不要 `dpkg -i` 原始包。
- 不要 `dpkg --add-architecture loongarch64`。
- 不要使用 `--force-architecture` 或 `--force-depends`。
- 不要只根据 `dpkg-deb -f ... Architecture` 判断包架构，必须读原始 control。
- 不要对已经转换过的包再次运行 `loong64-it`。
- 不要在含空格的目录中运行转换脚本。
- 不要为了 `ldd` 的旧 glibc 版本提示去替换系统 glibc。
- 不要以 root 直接运行腾讯会议。

---

## 10. 清理临时文件

```bash
rm -rf /tmp/wemeet-loong64-it /tmp/wemeet-loong64-fix /tmp/wemeet-inspect
```

原始 deb 可以保留在下载目录，它没有被安装脚本修改。
