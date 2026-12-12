# 百度网盘 8.11.2 在 loong64 上的安装与运行

本文记录 **Loongnix GNU/Linux 25（loong64）** 上运行百度网盘 8.11.2 的
两种方案：

| 方案 | 包版本 | 运行时 | 状态 |
| --- | --- | --- | --- |
| **A. 原生 Electron + RPC 桥** | `8.11.2+rpc1` | loong64 Electron 22.3.27 + x86_64 helper | 已实现并验收（推荐） |
| **B. LATX 整包重打包** | `8.11.2+latx1` | 整个应用跑在 LATX 下 | 可用，作为兜底/回滚 |

两者 `Package` 名相同（`baidunetdisk`），安装新包会替换旧包，
可用版本号随时回退。

相关文档：

```text
docs/x86-electron-to-loong64-migration.md         通用迁移方法（本文的抽象版）
docs/baidunetdisk-8.11.2-libbrowserengine-rpc-bridge.md   RPC 桥设计
docs/baidunetdisk-8.11.2-native-electron-research.md      原生 Electron 可行性
docs/rpc-bridge/ACCEPTANCE.md                     最终验收记录
docs/rpc-bridge/DEGRADATIONS.md                   降级与已知差异
scripts/baidunetdisk-8.11.2/rpc-bridge/           桥接源码、测试、打包
scripts/baidunetdisk-8.11.2/repack.sh             LATX 重打包脚本
```

---

## 0. 先看结论

| 项目 | A. 原生 `+rpc1` | B. LATX `+latx1` |
| --- | --- | --- |
| 主界面/渲染 | loong64 原生 | LATX 翻译 x86 |
| 闭源引擎库 | x86_64 `be-server` 子进程 | 同进程（LATX） |
| 启动到窗口（实测） | **2.7–4.7 s**（随翻译缓存冷热） | 约 9.3–10 s（冷缓存首次 40–60 s） |
| 合计 RSS（实测） | **约 370 MB** | 约 638 MB |
| 引擎调用开销（预热后） | **0.08–0.11 ms/次** | 无额外 IPC |
| 功能验证 | 启动/登录页/进程模型/崩溃恢复/稳定性和 385 函数等价性已验 | 整包翻译，原有功能路径不变 |
| 登录后的云功能 | `[manual]` 未验证（无测试账号） | `[manual]` |
| 已知限制 | D03（抑制库主动退出）、D04（NULL/空串） | 性能差、首次启动慢 |

**建议**：

- 日常使用优先 **A（`+rpc1`）**；出问题用 `apt install baidunetdisk=8.11.2+latx1` 回退。
- 需要“完全不改运行方式、只看功能”的场景用 **B（`+latx1`）**。

---

# 方案 A：原生 Electron + RPC 桥（`8.11.2+rpc1`）

## A1. 原理

```text
loong64 Electron 22.3.27（原生主界面/渲染/V8）
  └── koffi.load("<APP_DIR>/libbrowserengine.so")   ← loong64 代理
        └── Unix socket（0600，长度前缀帧）
              └── be-server（x86_64，经 binfmt/LATX 透明运行）
                    └── dlopen libbrowserengine-x86_64.so（真实闭源库）
```

`core.asar` 里的 JS **不需要改**：它仍然加载同名的 `libbrowserengine.so`，
只是实际加载到的是代理；代理再把调用转发给 x86 helper。

## A2. 产物

```text
scripts/baidunetdisk-8.11.2/rpc-bridge/packaging/build/
  baidunetdisk_8.11.2+rpc1_loong64.deb
```

实测：

```text
size    : 226,112,192 B（约 216 MiB）
sha256  : b53d0f5fc2eaaa1f80d94db0e88d301102fee8c8a7f51dd05804555ea1d91b05
Package : baidunetdisk
Version : 8.11.2+rpc1
Arch    : loong64
```

包内关键文件：

```text
/opt/baidunetdisk/
  baidunetdisk                  loong64 Electron
  libbrowserengine.so           loong64 代理（我们生成）
  libbrowserengine-x86_64.so    真实 x86_64 库（改名保留）
  be-server                     x86_64 helper（动态链接）
  libkernel.so / libplayer.so / libminosagent.so / ...   百度 x86 原生库
  x86_64/                       x86 版媒体库（libEGL/libGLESv2/libvulkan/...）
  resources/app.asar            重打包（原生插件已换 loong64，零 JS 改动）
  resources/core.asar           原样
  resources/video_player.asar   原样
```

## A3. 安装

```bash
# 模拟
apt-get -s install ./baidunetdisk_8.11.2+rpc1_loong64.deb

# 实际安装（会替换已安装的 +latx1 包）
sudo apt install ./baidunetdisk_8.11.2+rpc1_loong64.deb
```

依赖（以 Loongnix 25 / Debian trixie 为准，均已在包内声明）：

```text
lat, i386-runtime-extra, desktop-file-utils, xdg-utils,
libgtk-3-0t64, libnss3, libasound2t64, libxss1, libxtst6,
libatspi2.0-0t64, libuuid1, libsecret-1-0, libnotify4, libgbm1
```

`lat` 与 `i386-runtime-extra` 提供 x86_64 binfmt 和运行库；
二进制文件本身是透明的（直接 exec x86 ELF 即可）。

## A4. 启动与验证

从桌面菜单启动，或：

```bash
/opt/baidunetdisk/baidunetdisk --no-sandbox
```

预期：

- 主进程为 LoongArch，`be-server` 为 x86_64，二者同时存在；
- 出现 905×547 的“百度网盘”登录窗口（扫码/账号/短信三种方式）；
- 无 `invalid ELF` / `koffi` 加载错误。

检查：

```bash
pgrep -af '/opt/baidunetdisk/baidunetdisk'   # 应看到 LoongArch 主进程
pgrep -af '/opt/baidunetdisk/be-server'      # 应看到 x86_64 helper
file /opt/baidunetdisk/baidunetdisk | cut -d, -f1-2
file /opt/baidunetdisk/be-server | cut -d, -f1-2
xwininfo -root -tree | grep -i '百度网盘'
```

如需引擎日志（排查用）：

```bash
BE_LOG=/tmp/be-engine.log BE_DEBUG=1 \
  /opt/baidunetdisk/baidunetdisk --no-sandbox
```

`engine.log` 里正常会看到：

```text
[be-server] auto-init: disabled (default)
[be-server] browser_engine_global_init(...) callbacks: client=2 trampoline=0
[be-server] browser_engine_global_init -> 0 (source=client-callbacks, ...)
[be-server] exit intercepted: ... thread-park ...     # 库想退出宿主，被抑制（D03）
```

## A5. 从源码构建

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge

# 零参数即可：
#   1) 自动找原始 amd64 deb（~/下载、~/Downloads）并解包
#   2) 自动补齐 x86 gtkmm 兼容库（从 repack.sh 的缓存）
#   3) 缺少桥接/T07/Electron 产物时自动构建
#   4) 组装并打包到 packaging/build
bash packaging/repack-native.sh
```

也可以显式指定输入和输出：

```bash
# 指定原始 deb 与输出目录
bash packaging/repack-native.sh \
  --deb ~/下载/baidunetdisk_8.11.2_amd64.deb \
  --out /tmp/out

# 只打包、不自动编译（所有产物必须已存在）
bash packaging/repack-native.sh --no-build

# 其他：--app-dir（包内安装目录）、--version（后缀）、--gtkmm-dir
```

打包脚本会校验：

- 代理是 LoongArch、ABI `0x43`；
- `be-server` 是 x86-64、动态链接、带退出守卫；
- `app.asar` 与 T07 产物一致；
- 架构断言、`md5sums`、desktop 文件、`chrome-sandbox` 权限；
- 重复构建字节一致。

需要的前置产物（缺哪些就自动补哪些）：

```text
原始 amd64 deb                                   自动在 ~/下载 / ~/Downloads 查找，
                                                 或 --deb 指定；自动解包
~/.cache/baidunetdisk-rpc/electron/              Electron 22.3.27 loong64
~/.cache/loong-apps/baidunetdisk-gtkmm/          x86 gtkmm debs（repack.sh 缓存）
scripts/.../rpc-bridge/native-addons/build/resources/   T07 重打包 asar
```

脚本不写死任何用户目录：缓存路径都基于 `$HOME` / `$XDG_CACHE_HOME`。

## A6. 测试与验收（可复跑）

```bash
cd scripts/baidunetdisk-8.11.2/rpc-bridge

# 单元/集成（不含 GUI）
./tests/run_all.sh --suite interface
./tests/run_all.sh --suite proxy_runtime
./tests/run_all.sh --suite server_runtime
./tests/run_all.sh --suite codegen
./tests/run_all.sh --suite callbacks
./tests/run_all.sh --suite lifecycle
./tests/run_all.sh --suite adapters
./tests/run_all.sh --suite coverage
./tests/run_all.sh --suite rpc_equivalence

# 等价性：直连 x86 库 vs RPC 桥（385/385 函数、143/143 proto）
tools/rpcprobe/rpcprobe selftest
tools/rpcprobe/rpcprobe suite --cases tests/cases/T18 --lib mock

# 真实应用（需要 X11；自动化建议 Xvfb + flock）
flock /tmp/be-gui.lock tests/integration/run_native.sh --stage build/T20/stage
flock /tmp/be-gui.lock tests/e2e/run_matrix.sh --stage build/T20/stage
```

验收结论与证据见 `docs/rpc-bridge/ACCEPTANCE.md`。

## A7. 已知限制与回退

| 编号 | 内容 | 处理 |
| --- | --- | --- |
| D03 | 闭源库的 `ExitManager` 会主动 `exit(0)`；已拦截并把非主线程 park | 默认启用；`BE_SERVER_EXIT_THREAD_POLICY=process` 回退为“库退出即退出” |
| D04 | 未初始化时库对 `encrypt/decrypt/get_cmdline` 返回 NULL，桥接返回 `""` | 已知差异，当前应用未观测到异常 |
| — | 登录、云端文件列表、上传/下载/分享/同步、播放器画面、文件对话框、托盘 | `[manual]`，需要真实账号与交互验收 |

回退到 LATX 版：

```bash
sudo apt install baidunetdisk=8.11.2+latx1
```

> 注意：`global_init` 之后库只接受一次回调注册。默认配置下 server
> **不会自动初始化**，由应用自己的 `global_init` 完成初始化，
> 这样日志/事件回调才能装进库。不要随意打开 `BE_SERVER_AUTO_INIT=1`。

---

# 方案 B：LATX 整包重打包（`8.11.2+latx1`）

## B1. 结论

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
| 启动验证 | 窗口正常显示；首次启动（冷缓存）约 40～60 秒，之后约 10 秒 |

关键点：

1. 只把架构字段改成 `loong64` 还不够，原包依赖的 `libgtkmm-2.4-1v5`
   在 loong64 源里没有候选包。
2. LATX 的 x86_64 运行环境里有 GTK3，但没有 gtkmm。百度网盘启动时会
   通过 `koffi` 加载 `libgtkmm-2.4.so.1`，缺失时会直接抛 JavaScript 异常。
3. 因此需要把一套 x86_64 gtkmm 运行库一起打包进 `/opt/baidunetdisk`。
   主程序带 `RPATH=$ORIGIN`，会优先从自身目录加载。

## B2. 环境信息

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

## B3. 原包的问题

### B3.1 架构不被 dpkg 接受

原包是 amd64，loong64 系统上不能直接安装：

```bash
apt-get -s install baidunetdisk_8.11.2_amd64.deb
```

需要把 `Architecture` 改为 `loong64`。

### B3.2 依赖没有候选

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

### B3.3 LATX 缺少 x86_64 gtkmm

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

## B4. 使用重打包脚本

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

## B5. 脚本做了什么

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

## B6. 安装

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

## B7. 启动验证

从桌面菜单点击“百度网盘”，或直接运行：

```bash
/opt/baidunetdisk/baidunetdisk --no-sandbox
```

首次启动（冷翻译缓存）可能白屏 40～60 秒；本机已有缓存时实测约 10 秒。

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

## B8. 卸载

```bash
sudo apt-get purge baidunetdisk
```

## B9. 注意事项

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

---

## 附录：为什么不能直接把 Electron 换成 loong64 原生版

Electron 22.3.27 有可用的 loong64 构建，但百度网盘把登录、文件列表、
上传下载、同步、播放等核心逻辑都放在闭源的 x86_64
`libbrowserengine.so` 里，由 koffi 在**进程内**加载；loong64 进程无法
映射 x86 共享库。

官方源里只有 2020 年的原生 4.3.0（旧世界 ABI `0x3`），其核心库：

| 项目 | 8.11.2 的 x86 库 | 4.3.0 的 loong64 库 |
| --- | --- | --- |
| `browser_engine_*` 导出函数 | 421 | 77 |
| 两者共有 | 75 | 75 |
| 8.11.2 需要但 4.3.0 没有 | 346 | — |

8.11.2 的 koffi 绑定覆盖其中 385 个函数；相对 4.3.0 缺约 310 个。

所以不能把 4.3.0 的核心库拿来配 8.11.2 的 JS。解决办法就是本文的
方案 A：把 x86 库放进子进程，用 RPC 桥暴露给 loong64 代理。

方案 A 的实测结论：

- **385/385 函数、143/143 回调原型**的“直连 vs 桥接”等价性通过，
  1471 个用例、1200 次回调、0 差异；工具自带负向自检；
- 原生应用启动到登录窗口 **2.7–4.7 s**，合计 RSS **约 370–385 MB**；
- 预热后的单次桥接调用 **78–109 µs**（1000 次均值，p95 < 0.15 ms）；
- 60 s/180 s 稳定性、崩溃恢复（kill -9 后 924 ms 恢复）、干净退出均通过；
- 登录后的云端功能因缺少测试账号，仍为 `[manual]`。
