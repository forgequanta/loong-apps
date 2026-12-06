# Loongnix 25 安装企业微信 5.0（Windows 版）

本文只讲 **企业微信的安装与修复**。

> **Wine 安装不在本文范围。** 先按
> [Wine 10 LoongArch 构建：原生 wineserver + i386 客户端](wine-10-loong64-build.md)
> 完成一次系统级安装（需要 root），确保 `wine` / `wineboot` / `winecfg`
> 已在 PATH 中。

适用：Loongnix 25 / loong64，任意桌面用户。

---

## 1. 前提

1. 已按上面的 Wine 构建文档安装好 Wine；
2. 已下载 Windows 企业微信安装包，例如
   `/path/to/WeCom_5.0.16.6016.exe`；
3. 桌面用户能使用 `sudo`（首次安装依赖时需要）。

`install.sh` 会自动检查并按需安装：

```text
python3-fonttools
fonts-noto-cjk
fonts-symbola
cabextract
7z
winetricks（系统源没有时自动下载脚本）
```

用户不需要手动处理这些依赖。

企业微信是 **PE32 i386** 程序，最终仍由 `latx-i386` 翻译执行；原生
LoongArch wineserver 只负责服务端，不执行企业微信本体。

---

## 2. 一键安装

用桌面用户运行（不要 root）：

把下面的 `/path/to/loong-apps` 换成你克隆仓库的位置，
`/path/to/WeCom_5.0.16.6016.exe` 换成安装包路径：

```bash
cd /path/to/loong-apps/scripts/wecom-5-loong64
./install.sh /path/to/WeCom_5.0.16.6016.exe
```

`install.sh` 会自动：

- 初始化 `~/.wine-wecom`（前缀必须在 `/home`，不要放 `/tmp`）；
- 安装字体、Symbola、RichEdit；
- 静默安装企业微信（`/S` 已验证；失败时 7z 解包兜底）；
- 修复 Windows 版本、崩溃转储、省略号、菜单重复；
- 生成 `~/.local/bin/wecom` 和 Wine 菜单入口；
- 启动并检查 `WXWork.exe`。

常用参数：

```text
--prefix PATH   指定 Wine 前缀，默认 ~/.wine-wecom
--force         已安装时强制重跑安装器
--no-launch     安装后不自动启动
--no-menu       不创建/修复菜单
```

登录仍需手机端确认，这是企业微信自身流程。

---

## 3. `install.sh` 修了哪些问题

### 中文字体 / CEF 文字消失

企业微信主界面使用 CEF + DirectWrite，只放 TTC 字体不够。`setup-fonts.sh` 会从系统
Noto CJK 抽取单语言 OTF，改名为 Source Han Sans/Serif CN，并注册到
`HKLM Fonts`、`FontSubstitutes`、`FontLink`。

### 聊天输入框中文方框

安装 `riched30`，设置 `riched20=native,builtin`。

### 预览末尾三个“□”

企业微信自带的 `TencentSans W7` 只有 117 个字形，不含 `U+2026` 省略号。
`setup-fonts.sh` 把它映射到 Source Han Sans CN，并安装 Symbola。

### 崩溃转储占 CPU

启动参数加 `--disable-crash-reporter`，并把安装目录里的
`minidump*.exe` / `crashpad_handler.exe` 改名为 `.disabled`。

### 菜单重复

只保留：

```text
Wine/企业微信
Wine/Programs/企业微信/卸载企业微信
```

### 安装路径差异

自动识别：

```text
Program Files\WXWork
Program Files (x86)\WXWork
```

---

## 4. 启动器与菜单

启动器：

```text
~/.local/bin/wecom
```

关键环境：

```sh
export WINEPREFIX="${WINEPREFIX:-$HOME/.wine-wecom}"
export WINEDEBUG="${WINEDEBUG:--all}"
```

关键参数：

```text
--disable-crash-reporter
--disable-background-networking
```

不要加 `--disable-gpu`：会话列表是 DuiLib，软件渲染会让鼠标 hover 明显变慢。

菜单缓存：

```bash
XDG_MENU_PREFIX=plasma- kbuildsycoca6 --noincremental
```

菜单未出现时，重新登录桌面后再试。

---

## 5. 已知现象

- **xf86vm 断言**：启动 stderr 出现
  `xf86vm_free_modes ... 断言失败`，不影响使用。
- **磁盘空间不足**：前缀不要放 `/tmp`，放 `/home`。
- **主界面文字消失/方框**：字体修复未生效，重新运行 `install.sh`（不要单独手跑 `setup-fonts.sh`）。
- **登录**：首次必须手机确认。
- **预览省略号**：见第 3 节。
- **菜单里两个企业微信**：`winemenubuilder` 会按 Windows 开始菜单再生成一套
  嵌套入口，与脚本的顶层入口重名。`install.sh` 已清理
  `~/.local/share/applications/wine/Programs`、`wine-Programs-*.menu` 和
  `wine-Programs*.directory`，并把“卸载企业微信”快捷方式提到开始菜单根目录，
  避免再次生成。若仍看到两条，重新运行 `install.sh` 即可。
- **启动失败 / 临时 profile 残留**：

  ```bash
  rm -rf ~/.wine-wecom/drive_c/users/*/AppData/Local/Temp/temp_profile_*
  ```

---

## 6. 性能说明

原生 LoongArch wineserver + `--disable-background-networking` 已显著降低
服务端和 CEF 轮询开销：

| 指标（30 秒连续切换） | 数值 |
| --- | --- |
| 原生 server CPU | 2.01s（此前 i386 server 约 14.55s） |
| server + UIThread CPU | 28.80s（此前约 42.69s） |

客户端还合入了 wine-staging 的 `gdiplus` 性能 patch。企业微信通过
`DuiLib.dll` 动态加载 Wine builtin `gdiplus.dll` 处理头像、图片和
缩略图缩放；LATX 下 1200×1200 → 160×160 双线性缩放微基准从约
76.4s 降到约 53.0s（约 **30%** 提升）。

剩余卡顿主要来自客户端 LATX 的系统调用/信号切换，继续调 Wine 环境变量
收益很小。详细测量见
[Wine 10 构建文档](wine-10-loong64-build.md)。

---

## 7. 卸载

```bash
wineserver -k
rm -rf ~/.wine-wecom
rm -f ~/.local/bin/wecom
rm -f ~/.local/share/applications/wine/企业微信.desktop
rm -rf ~/.local/share/applications/wine/Programs/企业微信
rm -f ~/.local/share/desktop-directories/wine-*.directory
rm -f ~/.config/menus/applications-merged/wine-*.menu
XDG_MENU_PREFIX=plasma- kbuildsycoca6 --noincremental
```

Wine runtime 的卸载见 Wine 构建文档。

---

## 8. 腾讯官方 Linux 客户端

官网“Linux 桌面端”是 **企业微信私有版**，需要“组织机构域”，不能登录
标准云端；标准企业微信仍使用本文的 Wine 方案。

如果公司用的是企业微信私有部署，优先使用官方 LoongArch deb，体验更好。

---

## 9. 不要做的事

- 不要用 root 运行企业微信。
- 不要把前缀放 `/tmp`。
- 不要 `--disable-gpu`。
- 不要禁用 `winemenubuilder`（Wine 10 下企业微信会启动即退出）。
- 不要 kill WeMail / WeMailNode / WXDrive / wecom-agent。
- 不要全量覆盖 Debian 的 `i386-unix/*.so`；默认只覆盖 `ntdll.so`。
- PE 模块默认只覆盖 `gdiplus.dll`，不要扩大范围。
- 不要替换其他 PE 模块；默认只覆盖 `gdiplus.dll`。
- 不要启用 `WINEESYNC=1`：esync 下企业微信会在启动后退出。
- 不要手动先启动 wineserver。
- 不要开启 `LATX_AOT_WINE_PEFILES_CACHE`。
