# 重打包百度网盘 8.11.2（loong64 + LATX）

本文记录在 **Loongnix GNU/Linux 25（loong64）** 上，把百度网盘官方
x86_64（amd64）deb 重打包为可安装、可运行 deb 的过程。

重打包脚本：

```text
scripts/baidunetdisk-8.11.2/repack.sh
```

---

## 1. 结论

| 项目 | 结果 |
| --- | --- |
| 原始安装包 | `baidunetdisk_8.11.2_amd64.deb` |
| 原始架构字段 | `Architecture: amd64` |
| 目标架构字段 | `Architecture: loong64` |
| 包版本 | `8.11.2+latx1` |
| 运行方式 | LATX（binfmt_misc 调用 `/usr/bin/latx-x86_64`） |
| x86_64 运行库 | `/usr/gnemul/lat-x86_64`，由 `i386-runtime-extra` 提供 |
| 输出文件 | `baidunetdisk_8.11.2+latx1_loong64.deb` |
| 安装验证 | `apt-get -s install` 通过，只安装 1 个包 |
| 启动验证 | 窗口正常显示；首次启动约 40～60 秒 |

关键点：

1. 只把架构字段改成 `loong64` 还不够，原包依赖的 `libgtkmm-2.4-1v5`
   在 loong64 源里没有候选包。
2. LATX 的 x86_64 运行环境里有 GTK3，但没有 gtkmm。百度网盘启动时会
   通过 `koffi` 加载 `libgtkmm-2.4.so.1`，缺失时会直接抛 JavaScript 异常。
3. 因此需要把一套 x86_64 gtkmm 运行库一起打包进 `/opt/baidunetdisk`。
   主程序带 `RPATH=$ORIGIN`，会优先从自身目录加载。

---

## 2. 环境信息

实测环境：

| 项目 | 值 |
| --- | --- |
| 系统 | Loongnix GNU/Linux 25 |
| 架构 | `loongarch64` / dpkg `loong64` |
| LATX | `lat 1.6.6-1.lnd.1` |
| x86_64 运行库 | `i386-runtime-extra 1.3.1~20230714.lnd.1` |
| LATX 根目录 | `/usr/gnemul/lat-x86_64` |
| binfmt | `/proc/sys/fs/binfmt_misc/x86_64` → `/usr/bin/latx-x86_64` |

检查命令：

```bash
uname -m
dpkg --print-architecture
dpkg-query -W -f='${Package} ${Version}\n' lat i386-runtime-extra
cat /proc/sys/fs/binfmt_misc/x86_64
```

LATX 的 x86_64 环境基于 glibc 2.28 / glib 2.58，因此脚本内置的是
Debian 10（buster）版本的 gtkmm 库。

---

## 3. 原包的问题

### 3.1 架构不被 dpkg 接受

原包是 amd64，loong64 系统上不能直接安装：

```bash
apt-get -s install baidunetdisk_8.11.2_amd64.deb
```

需要把 `Architecture` 改为 `loong64`。

### 3.2 依赖没有候选

原包依赖：

```text
Depends: libgtkmm-2.4-1v5
Recommends: libappindicator3-1
```

在 loong64 上：

```bash
apt-cache policy libgtkmm-2.4-1v5
```

没有候选版本。`libgtkmm-2.4-1t64` 虽然 `Provides` 了旧名字，但这里
直接改成 LATX 运行所需的本机依赖更简单：

```text
Depends: lat, i386-runtime-extra, desktop-file-utils, xdg-utils
```

### 3.3 LATX 缺少 x86_64 gtkmm

只改架构后启动，主进程能加载 `main.js`，但随后报错：

```text
Error: Failed to load shared library: libgtkmm-2.4.so.1
```

`/usr/gnemul/lat-x86_64` 中有 GTK2/GTK3，但没有 gtkmm 及其配套库。
缺的库包括：

```text
libgtkmm-2.4.so.1
libgdkmm-2.4.so.1
libglibmm-2.4.so.1
libgiomm-2.4.so.1
libglibmm_generate_extra_defs-2.4.so.1
libatkmm-1.6.so.1
libpangomm-1.4.so.1
libcairomm-1.0.so.1
```

脚本会把这些库放到 `/opt/baidunetdisk`，由主程序的
`RPATH=$ORIGIN` 加载。

---

## 4. 使用重打包脚本

脚本位置：

```text
scripts/baidunetdisk-8.11.2/repack.sh
```

自动查找 `~/下载` 或 `~/Downloads` 中最新的
`baidunetdisk_*_amd64.deb`：

```bash
./scripts/baidunetdisk-8.11.2/repack.sh
```

指定原始 deb：

```bash
./scripts/baidunetdisk-8.11.2/repack.sh ~/下载/baidunetdisk_8.11.2_amd64.deb
```

指定输出目录：

```bash
./scripts/baidunetdisk-8.11.2/repack.sh \
  -o /tmp ~/下载/baidunetdisk_8.11.2_amd64.deb
```

脚本不需要 root，会输出最终 deb 的路径、SHA256 和安装命令。

---

## 5. 脚本做了什么

1. 用 `dpkg-deb -R` 解包原始 deb；
2. 把 `Architecture: amd64` 改为 `loong64`；
3. 把版本追加为 `8.11.2+latx1`；
4. 依赖改为 `lat, i386-runtime-extra, desktop-file-utils, xdg-utils`；
5. 下载并内置 LATX 缺少的 x86_64 gtkmm 库：
   - 固定 Debian 10（buster）版本；
   - 每个 deb 都用 SHA256 校验；
   - 缓存目录：`~/.cache/loong-apps/baidunetdisk-gtkmm`；
6. 把兼容库的 copyright 放到
   `/usr/share/doc/baidunetdisk/x86_64-compat/`；
7. 重新生成 `DEBIAN/md5sums`；
8. 用 `dpkg-deb -Zxz -z3` 重新压缩；
9. 自动检查关键库是否打包成功，并执行 `apt-get -s install` 模拟安装。

原始 deb 不会被修改。

---

## 6. 安装

先模拟：

```bash
OUT='/home/<user>/下载/baidunetdisk_8.11.2+latx1_loong64.deb'
apt-get -s install "$OUT"
```

预期：

```text
Inst baidunetdisk (8.11.2+latx1 local-deb [loong64])
升级了 0 个软件包，新安装了 1 个软件包，要卸载 0 个软件包
```

确认后安装：

```bash
sudo apt-get install -y '/home/<user>/下载/baidunetdisk_8.11.2+latx1_loong64.deb'
```

---

## 7. 启动验证

从桌面菜单点击“百度网盘”，或直接运行：

```bash
/opt/baidunetdisk/baidunetdisk --no-sandbox
```

首次启动可能先白屏 40～60 秒，等待资源加载完成即可。

检查进程和窗口：

```bash
pgrep -a -f '/opt/baidunetdisk/baidunetdisk' | head
xwininfo -root -tree | grep -i '百度网盘'
```

预期能看到：

```text
0x... "百度网盘": ("baidunetdisk" "baidunetdisk")  1200x800+360+113
```

日志中可能出现：

```text
libGL error: No driver found
Gtk-Message: Failed to load module "xapp-gtk3-module"
Gtk-WARNING: Theme parsing error ...
```

这些通常不影响主窗口显示。

---

## 8. 卸载

```bash
sudo apt-get purge baidunetdisk
```

---

## 9. 注意事项

- 需要本机已安装 `lat` 和 `i386-runtime-extra`，并且 x86_64 binfmt
  指向 `/usr/bin/latx-x86_64`。如果未注册：

  ```bash
  sudo systemctl restart systemd-binfmt
  ```

- 不要把系统架构改成 `amd64`，也不要 `dpkg --add-architecture amd64`。
- 不要直接安装原始 amd64 包。
- 首次启动白屏是资源加载过程，不等于崩溃。
- 解包和重新压缩会占用约 1.5～2 GB 临时空间。
- 重新打包脚本只修改临时目录，不会改动原始 deb。
