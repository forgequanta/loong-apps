# Loongnix 25 迁移 AOSC loong64 版 Clash Verge 完整记录

本文记录在 **Loongnix GNU/Linux 25（loong64）** 上运行 AOSC OS 提供的 loongarch64 版 **Clash Verge Rev** 的完整过程，包括兼容性判断、非侵入式安装、白屏修复、验证与卸载。

本次安装**不注册进 dpkg/apt**，所有文件集中在 `/opt/clash-verge`，仅用少量符号链接提供兼容路径。

本方案本身**不依赖** Debian sid 源；Loongnix 25 自带库已经足够。

---

## 1. 结论

可以在 Loongnix 25 上运行 AOSC 的 loong64 版 Clash Verge，但需要注意：

1. **不能简单 `dpkg -i` 强装 AOSC 包。**
   - AOSC 包的依赖名和版本约束属于 AOSC 体系，例如 `glibc (>= 1:2.42-6)`、`gcc-runtime`、`gtk-3`、`webkit2gtk`、`mihomo-rules-dat` 等。
   - Loongnix 25 的 glibc 是 `2.41-13.lnd.1`，plain `dpkg -i` 会被依赖拦住。
   - 虽然二进制实际只需要到 `GLIBC_2.39`，但强行 `--force-depends` 会留下不一致的 dpkg 状态，不建议。

2. **GUI 可以启动，但需要修复 WebKit 渲染。**
   - Loongnix 自带的 `gsgpu/loonggpu` EGL vendor 会让 WebKit 渲染进程崩溃，表现为窗口白屏。
   - 通过强制 `GBM_BACKEND=dri` + Mesa `swrast` + 私有 EGL vendor 目录解决。

3. **需要同时带上配套组件。**
   - `mihomo`：代理内核
   - `clash-verge-service-ipc`：可选 IPC service
   - `mihomo-rules-dat`：`Country.mmdb`、`geoip.dat`、`geosite.dat`

---

## 2. 环境信息

```bash
cat /etc/os-release
uname -m
dpkg --print-architecture
ldd --version | head -1
uname -r
```

实测环境：

| 项目 | 值 |
| --- | --- |
| 系统 | Loongnix GNU/Linux 25 |
| 架构 | `loongarch64` / dpkg `loong64` |
| glibc | `2.41-13.lnd.1` |
| 内核 | `6.6.52-loong64` |
| 图形会话 | KDE Plasma / X11，`DISPLAY=:0` |
| WebKit | `libwebkit2gtk-4.1-0 2.50.6` |
| GTK | `libgtk-3-0t64 3.24.49` |
| AppIndicator | `libayatana-appindicator3-1 0.5.94` |

---

## 3. 兼容性判断

### 3.1 ELF / ABI

检查 AOSC 的 `clash-verge` 二进制：

```bash
file /path/to/clash-verge
readelf -l /path/to/clash-verge | grep -A1 INTERP
readelf -Ws /path/to/clash-verge | grep -oE 'GLIBC_[0-9]+\.[0-9]+' | sort -Vu | tail
ldd /path/to/clash-verge | grep -i 'not found' || echo 'libs ok'
```

结果：

- ELF：`ELF 64-bit LSB pie executable, LoongArch, lp64d`
- 解释器：`/lib64/ld-linux-loongarch-lp64d.so.1`，与本机一致
- 内核要求：`Linux 5.19.0`，本机 `6.6.52` 满足
- 实际最高 GLIBC 符号版本：`GLIBC_2.39`，本机 `2.41` 满足
- 所有动态库都能解析

结论：**ABI 兼容，可以直接运行二进制。**

### 3.2 AOSC 包信息

AOSC 包页面：

- <https://packages.aosc.io/packages/clash-verge-rev>
- <https://packages.aosc.io/packages/mihomo>
- <https://packages.aosc.io/packages/clash-verge-service-ipc>
- <https://packages.aosc.io/packages/mihomo-rules-dat>

实测使用的版本：

| 包 | 版本 | 架构 |
| --- | --- | --- |
| `clash-verge-rev` | `1:2.5.2-2` | `loongarch64` |
| `mihomo` | `1.19.34-2` | `loongarch64` |
| `clash-verge-service-ipc` | `2.3.3-0` | `loongarch64` |
| `mihomo-rules-dat` | `20250403-0` | `all` |

---

## 4. 下载 AOSC 包

直接下载地址：

```text
https://repo.aosc.io/debs/pool/stable/main/c/clash-verge-rev_2.5.2-2_loongarch64.deb
https://repo.aosc.io/debs/pool/stable/main/m/mihomo_1.19.34-2_loongarch64.deb
https://repo.aosc.io/debs/pool/stable/main/c/clash-verge-service-ipc_2.3.3-0_loongarch64.deb
https://repo.aosc.io/debs/pool/stable/main/m/mihomo-rules-dat_20250403-0_noarch.deb
```

版本会随 AOSC 更新变化，包名/版本号需要按实际下载的文件调整。

检查包信息：

```bash
for deb in ./*.deb; do
  echo "=== $deb ==="
  dpkg-deb -f "$deb" Package Version Architecture
done
```

---

## 5. 安装到 `/opt`

### 5.1 解包到临时目录

```bash
STAGE=/tmp/clash-verge-stage
mkdir -p "$STAGE"
for deb in ./*.deb; do
  dpkg-deb -x "$deb" "$STAGE"
done
```

### 5.2 复制到 `/opt/clash-verge`

```bash
install -d -m 0755 /opt/clash-verge/bin
cp -a "$STAGE/usr" /opt/clash-verge/
```

安装后的主要文件：

| 路径 | 说明 |
| --- | --- |
| `/opt/clash-verge/usr/bin/clash-verge` | GUI 主程序 |
| `/opt/clash-verge/usr/bin/mihomo` | 代理内核 |
| `/opt/clash-verge/usr/bin/clash-verge-service` | 可选 IPC service |
| `/opt/clash-verge/usr/lib/Clash Verge/resources` | 前端资源 |
| `/opt/clash-verge/usr/share/mihomo-rules-dat` | GeoIP / GeoSite 数据 |

### 5.3 规则数据兼容链接

AOSC 主包中的资源文件是绝对符号链接：

```text
Country.mmdb -> /usr/share/mihomo-rules-dat/country.mmdb
geoip.dat    -> /usr/share/mihomo-rules-dat/geoip.dat
geosite.dat  -> /usr/share/mihomo-rules-dat/geosite.dat
```

所以要把系统路径指向 `/opt` 里的规则数据：

```bash
if [ ! -e /usr/share/mihomo-rules-dat ] && [ ! -L /usr/share/mihomo-rules-dat ]; then
  ln -s /opt/clash-verge/usr/share/mihomo-rules-dat /usr/share/mihomo-rules-dat
fi

ls -lL '/opt/clash-verge/usr/lib/Clash Verge/resources/Country.mmdb' \
      '/opt/clash-verge/usr/lib/Clash Verge/resources/geoip.dat' \
      '/opt/clash-verge/usr/lib/Clash Verge/resources/geosite.dat'
```

### 5.4 二进制兼容符号链接

`clash-verge-service` 内部硬编码了 `/usr/bin/mihomo`，安装辅助程序也会找 `/usr/bin/clash-verge-service`，因此需要这些链接：

```bash
ln -sfn /opt/clash-verge/usr/bin/mihomo             /usr/bin/mihomo
ln -sfn /opt/clash-verge/usr/bin/clash-verge-service /usr/bin/clash-verge-service
ln -sfn /opt/clash-verge/usr/bin/clash-verge         /usr/bin/clash-verge
ln -sfn /opt/clash-verge/bin/clash-verge            /usr/local/bin/clash-verge
```

---

## 6. 白屏修复：强制软件渲染

### 6.1 问题现象

首次启动后进程长期存在、窗口出现，但内容全白。日志中可见：

```text
libEGL warning: MESA-LOADER: failed to open swrast: /usr/lib/dri/swrast_dri.so
Could not create surfaceless EGL display: EGL_NOT_INITIALIZED. Aborting...
```

补上 `/usr/lib/dri` 后又出现：

```text
loonggpu_device_initialize: loonggpu_query_info(ACCEL_WORKING) failed (-13)
gsgpu_winsys_create: loonggpu_device_initialize failed [-13]
段错误 ... in gsgpu_gbm.so
```

根因：Loongnix 的 `40_loonggpu.json` / `40_gsgpu.json` EGL vendor 优先加载，设备不可用时 WebKit 渲染进程直接崩溃。

### 6.2 修复步骤

创建只含 Mesa 的私有 EGL vendor 目录：

```bash
install -d -m 0755 /opt/clash-verge/egl-vendor
cp /usr/share/glvnd/egl_vendor.d/50_mesa.json /opt/clash-verge/egl-vendor/
```

补 `/usr/lib/dri` 搜索路径（本机驱动实际在 multiarch 路径）：

```bash
if [ ! -e /usr/lib/dri ] && [ ! -L /usr/lib/dri ]; then
  ln -s /usr/lib/loongarch64-linux-gnu/dri /usr/lib/dri
fi
```

创建启动器 `/opt/clash-verge/bin/clash-verge`：

```bash
cat > /opt/clash-verge/bin/clash-verge <<'EOF'
#!/bin/sh
# Wrapper for the AOSC loong64 Clash Verge build on Loongnix 25.
#
# Loongnix ships gsgpu/loonggpu EGL vendors which crash with
# "loonggpu_query_info(ACCEL_WORKING) failed (-13)" in WebKit.
# Force the generic DRI GBM backend and Mesa swrast so the UI renders.
export WEBKIT_DISABLE_DMABUF_RENDERER="${WEBKIT_DISABLE_DMABUF_RENDERER:-1}"
export WEBKIT_DISABLE_COMPOSITING_MODE="${WEBKIT_DISABLE_COMPOSITING_MODE:-1}"
export LIBGL_ALWAYS_SOFTWARE="${LIBGL_ALWAYS_SOFTWARE:-1}"
export MESA_LOADER_DRIVER_OVERRIDE="${MESA_LOADER_DRIVER_OVERRIDE:-swrast}"
export GBM_BACKEND="${GBM_BACKEND:-dri}"
export GBM_BACKENDS_PATH="${GBM_BACKENDS_PATH:-/usr/lib/loongarch64-linux-gnu/gbm}"
export __EGL_VENDOR_LIBRARY_DIRS="${__EGL_VENDOR_LIBRARY_DIRS:-/opt/clash-verge/egl-vendor}"
export GDK_BACKEND="${GDK_BACKEND:-x11}"
exec /opt/clash-verge/usr/bin/clash-verge "$@"
EOF

chmod 0755 /opt/clash-verge/bin/clash-verge
```

关键点：

| 环境变量 | 作用 |
| --- | --- |
| `GBM_BACKEND=dri` | 绕开崩溃的 `gsgpu_gbm.so` |
| `GBM_BACKENDS_PATH=.../gbm` | 只使用通用 `dri_gbm.so` |
| `__EGL_VENDOR_LIBRARY_DIRS=...` | 只加载 Mesa vendor JSON |
| `MESA_LOADER_DRIVER_OVERRIDE=swrast` | 强制软件驱动 |
| `LIBGL_ALWAYS_SOFTWARE=1` | 避免硬件 GL |
| `WEBKIT_DISABLE_COMPOSITING_MODE=1` | 禁用 WebKit 合成加速 |
| `WEBKIT_DISABLE_DMABUF_RENDERER=1` | 禁用 dmabuf 渲染器 |
| `GDK_BACKEND=x11` | 使用 X11 后端 |

### 6.3 开机自启动后仍然白屏

现象：手动从应用菜单启动正常，但登录后自启动的实例窗口白屏。

原因：Clash Verge 的“开机自启”由 Tauri autostart 插件写入
`~/.config/autostart/Clash Verge.desktop`，其 `Exec` 取的是应用自身的
`current_exe`，即原始二进制 `/opt/clash-verge/usr/bin/clash-verge`，
绕过了 6.2 创建的启动器，因此没有修复用的 EGL/GBM 环境变量。

检查：

```bash
cat ~/.config/autostart/Clash\ Verge.desktop
```

若看到 `Exec=/opt/clash-verge/usr/bin/clash-verge` 即可确认。

临时修复：直接改自启动项。

```bash
sed -i 's|^Exec=.*|Exec=/opt/clash-verge/bin/clash-verge|' ~/.config/autostart/Clash\ Verge.desktop

grep '^Exec=' ~/.config/autostart/Clash\ Verge.desktop
# 预期：Exec=/opt/clash-verge/bin/clash-verge
```

但这不是长久之计：应用在 GUI 里切换“开机自启”开关时会重新生成该文件，
`Exec` 会再次变回原始二进制。

彻底修复：让应用自己把启动器路径写进自启动项。Clash Verge 使用的
`tauri-plugin-autostart` 在 Linux 上会优先取 `APPIMAGE` 环境变量作为应用路径，
没有时才回退到 `current_exe`；`tauri-plugin-deep-link` 生成协议处理器时也一样。
因此只要启动器导出 `APPIMAGE`，应用无论何时重写自启动项或深链处理器，
都会写回启动器路径。

在 `/opt/clash-verge/bin/clash-verge` 的 `exec` 行之前加入：

```sh
export APPIMAGE="/opt/clash-verge/bin/clash-verge"
```

或执行：

```bash
grep -q '^export APPIMAGE=' /opt/clash-verge/bin/clash-verge || \
  sudo sed -i '/^exec \/opt\/clash-verge\/usr\/bin\/clash-verge/i export APPIMAGE="/opt/clash-verge/bin/clash-verge"' \
  /opt/clash-verge/bin/clash-verge
```

修改后必须通过启动器重新启动一次应用，使 `APPIMAGE` 生效。之后可以在 GUI 里
反复关闭/开启“开机自启”验证：

```bash
grep '^Exec=' ~/.config/autostart/Clash\ Verge.desktop
# 应始终为：Exec=/opt/clash-verge/bin/clash-verge

grep '^Exec=' ~/.local/share/applications/clash-verge-handler.desktop
# 也应指向启动器
```

注意：

- 应用会在日志里多出一条
  `` `APPDIR` or `APPIMAGE` environment variable found but this application was not detected as an AppImage ``
  警告，这是 Tauri 的常规检查，不影响使用。
- 该方案要求应用通过启动器启动；如果直接执行原始二进制
  `/opt/clash-verge/usr/bin/clash-verge`，仍然会写回原始路径。
- 上述机制依赖当前使用的 Tauri 插件版本（`tauri-plugin-autostart 2.5.1`、
  `tauri-plugin-deep-link 2.4.9`）。升级 Clash Verge 后建议重新检查一次
  `~/.config/autostart/Clash Verge.desktop` 的 `Exec`。

---

## 7. 桌面入口

创建 `/usr/share/applications/io.github.clash-verge-rev.desktop`：

```ini
[Desktop Entry]
Type=Application
Exec=/opt/clash-verge/bin/clash-verge %u
Icon=/opt/clash-verge/usr/share/pixmaps/clash-verge.png
Categories=Network;
StartupNotify=true
StartupWMClass=clash-verge
Keywords=clash;verge;proxy
Keywords[zh_CN]=clash;verge;proxy;小猫咪;代理;xiaomaomi;daili
Name=Clash Verge
GenericName=Rule-based proxy manager
GenericName[zh_CN]=代理服务规则管理器
Comment=A graphical rule-based proxy manager
Comment[zh_CN]=图形化代理服务规则管理器
MimeType=x-scheme-handler/clash;
```

`Exec` 里的 `%u` 用于支持 `x-scheme-handler/clash` 协议，缺少时 KDE 会警告。

---

## 8. 启动与验证

### 8.1 启动

命令行：

```bash
clash-verge
```

或从桌面应用菜单打开 **Clash Verge**。

建议以普通用户运行，不要长期用 root 运行代理工具。

### 8.2 基础验证

```bash
command -v clash-verge
mihomo -v
readlink -f /usr/bin/mihomo
readlink -f /usr/share/mihomo-rules-dat
```

预期：

```text
/usr/local/bin/clash-verge
Mihomo Meta 1.19.34 linux loong64 with go1.27.4 ...
/opt/clash-verge/usr/bin/mihomo
/opt/clash-verge/usr/share/mihomo-rules-dat
```

### 8.3 渲染验证

启动后检查渲染进程是否存在：

```bash
ps -eo user,pid,cmd | grep -E '[c]lash-verge|[W]ebKitWebProcess|[m]ihomo'
```

修复前 `WebKitWebProcess` 不存在；修复后应该能看到它。

检查是否还有致命错误：

```bash
journalctl -b --since '-5 minutes' --no-pager \
  | grep -Ei 'SIGSEGV|gsgpu|surfaceless|EGL_NOT_INITIALIZED' || echo 'no fatal renderer errors'
```

应用自身日志：

```bash
tail -40 ~/.local/share/io.github.clash-verge-rev.clash-verge-rev/logs/latest.log
```

应看到：

```text
[Config] 配置验证成功
[Validate] 验证成功
[Core] Starting core in sidecar mode
[Tray] System tray created successfully
```

### 8.4 可接受的无害警告

以下警告不影响使用：

```text
Couldn't connect to accessibility bus ... 权限不够
libayatana-appindicator is deprecated
Silent updater: cycle error: Unsupported application architecture
Tray: Failed to update tray menu: tray not found   # 启动瞬间一次，随后成功
```

`Unsupported application architecture` 是因为 AOSC 上游 silent updater 不支持 `loong64`，AOSC 本身也禁用了它。

---

## 9. 当前安装的实际状态

- `/opt/clash-verge` 约 166 MB
- 未注册任何 dpkg 包
- `apt` 不知道这个软件的存在，也不会自动升级它
- 系统服务未启用；当前使用 sidecar 模式运行内核
- 系统代理默认未开启，需要在 GUI 中手动启用

实测（2026-11-28）：

| 检查项 | 结果 |
| --- | --- |
| GUI 主窗口 | 创建成功 |
| `WebKitWebProcess` | 修复后正常存活 |
| 系统托盘 | 创建成功 |
| GeoIP / GeoSite 资源 | 全部找到 |
| `mihomo` 配置验证 | 成功 |
| 内核启动方式 | sidecar |
| gsgpu 段错误 | 修复后无 |
| WebKit EGL abort | 修复后无 |

---

## 10. 故障排查表

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| 窗口白屏，`WebKitWebProcess` 不存在 | EGL 初始化失败后渲染进程 abort | 使用 `/opt/clash-verge/bin/clash-verge` 启动器 |
| 手动启动正常，开机自启动后白屏 | 自启动项 `Exec` 指向原始二进制，绕过启动器 | 把 `~/.config/autostart/Clash Verge.desktop` 的 `Exec` 改为 `/opt/clash-verge/bin/clash-verge`（见 6.3） |
| `gsgpu_gbm.so` 段错误 | loonggpu/gsgpu EGL vendor 崩溃 | 确认 `GBM_BACKEND=dri`、`__EGL_VENDOR_LIBRARY_DIRS=...` |
| 提示缺 `Country.mmdb` / `geoip.dat` | `/usr/share/mihomo-rules-dat` 未链接 | 重建 `/usr/share/mihomo-rules-dat` 符号链接 |
| 提示找不到 `mihomo` | 内核不在 PATH 或 `/usr/bin/mihomo` 缺失 | 重建 `/usr/bin/mihomo` 符号链接 |
| AppIndicator 警告 | GTK 托盘库弃用提示 | 忽略 |
| silent updater 架构错误 | 上游不支持 loong64 | 忽略，手动更新即可 |
| KDE 报桌面文件缺少 `%u` | `Exec` 没有协议参数 | 在 `Exec` 末尾加 `%u` |

---

## 11. 升级

AOSC 发布新版后：

1. 下载新版 `.deb`
2. 解包到新的临时目录
3. 用新内容覆盖 `/opt/clash-verge/usr`
4. 保留 `/opt/clash-verge/bin/clash-verge` 启动器和 `/opt/clash-verge/egl-vendor`
5. 不要删除 `/usr/share/mihomo-rules-dat`、`/usr/bin/mihomo` 等兼容链接

示例：

```bash
STAGE=/tmp/clash-verge-upgrade
mkdir -p "$STAGE"
for deb in /path/to/new/*.deb; do
  dpkg-deb -x "$deb" "$STAGE"
done
cp -a "$STAGE/usr/." /opt/clash-verge/usr/
```

用户数据默认保留在：

```text
~/.local/share/io.github.clash-verge-rev.clash-verge-rev
```

---

## 12. 卸载

安装目录内提供卸载脚本：

```bash
/opt/clash-verge/uninstall.sh
```

它会删除：

- `/opt/clash-verge`
- `/usr/bin/clash-verge`
- `/usr/bin/clash-verge-service`
- `/usr/bin/mihomo`
- `/usr/local/bin/clash-verge`
- `/usr/share/mihomo-rules-dat`
- `/usr/lib/dri`（仅当它是本方案创建的符号链接）
- `/usr/share/applications/io.github.clash-verge-rev.desktop`

**不会删除用户配置和订阅数据。**

如需彻底清理用户数据：

```bash
rm -rf ~/.local/share/io.github.clash-verge-rev.clash-verge-rev
rm -rf ~/.cache/io.github.clash-verge-rev.clash-verge-rev
```

---

## 13. 安全与限制说明

- Clash Verge 是代理工具，配置文件和订阅链接可能包含敏感信息，注意文件权限。
- 不建议以 root 长期运行；本方案的桌面入口会以当前登录用户启动。
- 当前未安装 systemd service，因此 TUN 模式/开机自启需要额外配置；sidecar 模式已满足普通 HTTP/SOCKS 代理使用。
- AOSC 包来自第三方发行版，本方案绕过了 dpkg 依赖检查，升级时要自行确认新包 ABI/渲染兼容。
- 本方案与 Debian 源配置相互独立；不需要为了 Clash Verge 添加 Debian sid 源。
