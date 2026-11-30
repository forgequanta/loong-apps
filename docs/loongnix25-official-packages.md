# Loongnix 25 与 Debian 官方源桌面软件汇总

本文汇总 **Loongnix GNU/Linux 25（loong64）** 上可以从官方源直接安装的常用**图形界面软件**，包括：

- Loongnix 25 官方源
- Debian 官方源（unstable / sid）

只收录桌面应用。命令行工具、编译器、语言运行时等不在此列，需要时直接 `apt install` 即可。

这不是全量清单，版本会随源更新，安装前应以 `apt-cache madison` / `apt-cache policy` 的实时结果为准。

Eclipse 已使用 Loongnix 官方源中的 `eclipse 4.38.251011`，并实际启动验证通过。

---

## 1. 两个官方源

### 1.1 Loongnix 25 官方源

实测系统中的 Loongnix 源：

```text
deb https://pkg.loongnix.cn/loongnix/25/ loongnix-stable main contrib non-free non-free-firmware
deb https://pkg.loongnix.cn/loongnix/25/ loongnix-security main contrib non-free non-free-firmware
deb https://pkg.loongnix.cn/loongnix/25/ loongnix-thirdparty main contrib non-free non-free-firemware
```

Loongnix 源优先级为 `500`。

### 1.2 Debian 官方源

当前配置的 Debian 官方源：

```text
deb https://deb.debian.org/debian unstable main
```

Debian `unstable`（sid）是滚动开发版，当前 Pin-Priority 为 `50`，只作为补充源，不参与常规系统升级。

### 1.3 优先级原则

| 来源 | 优先级 | 默认行为 |
| --- | --- | --- |
| Loongnix 25 官方源 | `500` | 同一软件包默认优先安装 Loongnix 版本 |
| Debian unstable | `50` | 不会覆盖 Loongnix 同版本包 |

如果同一个包在两个源里都有，直接执行 `apt install <包名>` 通常会选中 Loongnix 的 `500` 版本。

如果某个包只存在于 Debian sid，apt 仍可能选中 sid 版本。安装前必须先模拟：

```bash
apt-get -s install <包名>
```

不要使用 `apt install -t unstable <包名>`，也不要用 `--force-*` 参数强行安装。

---

## 2. 来源确认与安装

确认某个包来自哪个官方源：

```bash
apt-cache madison <包名>
apt-cache policy <包名>
```

例如 Eclipse：

```bash
apt-cache madison eclipse | grep pkg.loongnix.cn
```

预期：

```text
eclipse | 4.38.251011 | https://pkg.loongnix.cn/loongnix/25 loongnix-stable/main loong64 Packages
```

安装：

```bash
sudo apt install <包名>
```

安装后可以从桌面菜单启动，也可以直接运行对应的命令，例如：

```bash
eclipse
gimp
vlc
```

---

## 3. 本机已安装的桌面软件

下表是当前机器上已安装、且版本来自 Loongnix 官方源的图形软件示例。

| 软件 | 包名 | 官方源版本 | 说明 |
| --- | --- | --- | --- |
| Eclipse | `eclipse` | `4.38.251011` | 已实际启动验证 |
| mpv | `mpv` | `0.40.0-3.lnd.2` | 视频播放器 |
| GIMP | `gimp` | `3.0.4-3.lnd.2+deb13u7` | 图像编辑 |
| Thunderbird | `thunderbird` | `1:140.8.0esr-1~deb13u1.lnd.1` | 邮件客户端 |
| Remmina | `remmina` | `1.4.39+dfsg-1.lnd.1` | 远程桌面 |
| Timeshift | `timeshift` | `24.06.6-2.lnd.1` | 系统快照 |

---

## 4. Loongnix 官方源桌面软件

### 4.1 开发、办公与网络

| 软件 | 包名 | Loongnix 版本 |
| --- | --- | --- |
| Eclipse IDE | `eclipse` | `4.38.251011` |
| LibreOffice | `libreoffice` | `4:25.2.3-2` |
| Firefox ESR | `firefox-esr` | `140.9.1esr-1~deb13u1` |
| Thunderbird | `thunderbird` | `1:140.8.0esr-1~deb13u1.lnd.1` |
| FileZilla | `filezilla` | `3.68.1-1` |
| Remmina | `remmina` | `1.4.39+dfsg-1.lnd.1` |
| Virtual Machine Manager | `virt-manager` | `1:5.0.0-5` |

### 4.2 多媒体与图形

| 软件 | 包名 | Loongnix 版本 |
| --- | --- | --- |
| VLC | `vlc` | `3.0.23-0+deb13u1` |
| mpv | `mpv` | `0.40.0-3.lnd.2` |
| GIMP | `gimp` | `3.0.4-3.lnd.2+deb13u7` |
| Inkscape | `inkscape` | `1.4-6` |
| Krita | `krita` | `1:5.2.9+dfsg-1+deb13u1` |
| Blender | `blender` | `4.3.2+dfsg-2.lnd.1` |
| OBS Studio | `obs-studio` | `30.2.3+dfsg-3` |
| Kdenlive | `kdenlive` | `24.12.3-2` |
| Audacity | `audacity` | `3.7.3+dfsg-1` |

### 4.3 系统工具

| 软件 | 包名 | Loongnix 版本 |
| --- | --- | --- |
| Timeshift | `timeshift` | `24.06.6-2.lnd.1` |
| GParted | `gparted` | `1.6.0-2` |

安装示例：

```bash
sudo apt install libreoffice firefox-esr thunderbird
sudo apt install filezilla remmina virt-manager
sudo apt install vlc mpv gimp inkscape krita
sudo apt install obs-studio kdenlive audacity
sudo apt install timeshift gparted
```

---

## 5. Debian 官方源桌面软件

Debian sid 的包通常版本更新，但优先级只有 `50`。安装前必须模拟，确认不会连带升级或卸载系统关键组件。

### 5.1 仅 Debian 源可见的桌面软件

| 软件 | 包名 | Debian 版本 | 说明 |
| --- | --- | --- | --- |
| Chromium | `chromium` | `156.0.8078.108-1` | Loongnix 源无此包 |
| Firefox | `firefox` | `161.0-1` | Loongnix 源只有 `firefox-esr` |

### 5.2 Debian 版本比 Loongnix 新

| 软件 | 包名 | Debian 版本 | Loongnix 版本 |
| --- | --- | --- | --- |
| LibreOffice | `libreoffice` | `4:26.8.3.1-3+b1` | `4:25.2.3-2` |
| Firefox ESR | `firefox-esr` | `153.8.0esr-1` | `140.9.1esr-1~deb13u1` |
| Thunderbird | `thunderbird` | `1:153.8.0esr-1` | `1:140.8.0esr-1~deb13u1.lnd.1` |
| VLC | `vlc` | `3.0.24-5` | `3.0.23-0+deb13u1` |
| GIMP | `gimp` | `3.2.8-1+b1` | `3.0.4-3.lnd.2+deb13u7` |
| Inkscape | `inkscape` | `1.4.3-2+b2` | `1.4-6` |
| Krita | `krita` | `1:5.3.5+dfsg-1` | `1:5.2.9+dfsg-1+deb13u1` |
| Blender | `blender` | `5.2.3+dfsg-1+b1` | `4.3.2+dfsg-2.lnd.1` |
| OBS Studio | `obs-studio` | `33.0.3+ds-1` | `30.2.3+dfsg-3` |
| Kdenlive | `kdenlive` | `26.08.3-1` | `24.12.3-2` |
| Audacity | `audacity` | `4.0.2+dfsg-1` | `3.7.3+dfsg-1` |
| GParted | `gparted` | `1.8.0-1` | `1.6.0-2` |
| Timeshift | `timeshift` | `26.11.1-1` | `24.06.6-2.lnd.1` |
| FileZilla | `filezilla` | `3.71.0-1` | `3.68.1-1` |
| Remmina | `remmina` | `1.4.44+dfsg-1` | `1.4.39+dfsg-1.lnd.1` |
| virt-manager | `virt-manager` | `1:5.1.0-2` | `1:5.0.0-5` |

### 5.3 Debian 源安装示例

先模拟：

```bash
apt-cache madison chromium | grep deb.debian.org
apt-get -s install chromium
```

确认输出里没有系统库升级或卸载后，再安装：

```bash
sudo apt install chromium
```

原则：

- 不要为了普通软件升级去提升 sid 优先级。
- 不要用 `--force-depends` 绕过依赖。
- 模拟结果里只要出现系统库升级或卸载，就先停下来评估。

---

## 6. Eclipse 专项

Loongnix 官方源已经提供新版 Eclipse，不需要再使用第三方转换包。

```text
包名：eclipse
版本：4.38.251011
架构：loong64
仓库：loongnix-stable/main
依赖：openjdk-21-jre, openjdk-21-jre-headless
```

安装：

```bash
sudo apt install eclipse
```

安装后：

```text
启动器：/opt/eclipse/eclipse
桌面入口：/usr/share/applications/eclipse.desktop
```

实测窗口可以正常打开，标题类似：

```text
workspace - Eclipse SDK
```

### 不要继续使用旧版 eclipse-platform 4.10

旧包 `eclipse-platform 4.10-1.lnd.3` 是旧世界构建，在当前的 Java 21 新世界环境下会报 SWT 原生库加载失败：

```text
GLIBC_2.27 not found
```

如果已经安装旧包，建议卸载：

```bash
sudo apt purge eclipse-platform
sudo apt install eclipse
```

官方源的新版 Eclipse 是 `loong64` 新世界构建，不需要做架构名转换。

---

## 7. 不在两个官方源中的桌面软件

以下图形软件当前不在 Loongnix 或 Debian 官方源中，不能直接用 `apt install` 完成：

- `linuxqq`：使用腾讯 deb，需要修正包架构。
- `clash-verge`：使用 AOSC loong64 包。

这些软件应分别按各自的安装记录处理，不要为了它们提升 Debian sid 源优先级，也不要用 `--force-architecture` 或 `--force-depends`。

---

## 8. 维护建议

- 安装前先确认版本来源：

  ```bash
  apt-cache madison <包名>
  ```

- 查看候选版本和优先级：

  ```bash
  apt-cache policy <包名>
  ```

- 常规安装使用：

  ```bash
  sudo apt install <包名>
  ```

- 不要用 `apt install -t unstable <包名>` 安装普通软件。
- 如果官方源已有新版本，优先使用官方源，不要继续维护旧世界第三方包。
- 大版本升级前先用 `apt-get -s` 模拟，确认不会连带升级或卸载系统关键组件。
