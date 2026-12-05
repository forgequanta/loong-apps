# Wine 10 LoongArch 构建：原生 wineserver + i386 客户端交叉编译

本文记录在 Loongnix 25 / loong64 上构建 Wine 10 的完整流程：

1. 用原生 LoongArch 工具链构建 `wineserver`；
2. 用 zig 在 loong64 上交叉编译 i386 的 Wine unix 模块（`.so`）；
3. 可选：用 zig 的 mingw 目标构建 i386 PE 模块（`.dll/.exe`）。

测试基线为 Debian `wine 10.0~repack-6` 的 i386 runtime，客户端通过
LATX 运行。

源码与一键构建：

```text
仓库:   https://github.com/forgequanta/wine
分支:   loongarch-wine10
脚本:   tools/loong64/build-loong64.sh all
```


---

## 1. 路径约定

- 源码：仓库根目录（脚本自动定位）
- 构建目录：`--workdir`，默认 `~/wine-loong64-build`
- i386 runtime：`--runtime`，默认 `/opt/lat-i386-trixie`
- 交叉 wrapper、sysroot、host tools 都由脚本在 workdir 内生成

构建产物不要放 `/tmp`（tmpfs 空间有限）。

---

## 2. 交叉工具链

### 2.1 zig 目标

本机使用 zig 0.17.1（LoongArch 原生可执行文件），它同时支持：

```text
x86-linux-gnu        i386 ELF（Wine unix 模块）
x86-windows-gnu      i386 PE（Wine Windows 模块）
```

zig 自带 `cc`、`c++`、`ar`、`ranlib`、`objcopy`、`rc`、`dlltool`；
资源编译和导入库生成使用 LLVM 19 的 `llvm-windres-19` / `llvm-dlltool-19`。

### 2.2 i386-linux 编译器 wrapper

脚本会生成 `$WORKDIR/toolchain/linux/i686-linux-gnu-*`，核心是：

```sh
exec zig cc -target x86-linux-gnu "$@"
```

同时提供 `g++`、`ar`、`ranlib`、`strip` 等。

### 2.3 mingw 编译器 wrapper

Wine 会给编译器传一些 zig 不接受的参数，wrapper 需要做过滤：

- 去掉 Wine 自带的 `-target i686-w64-mingw32` 和 `--no-default-config`；
- 去掉 `-Wl,--kill-at`、`-Wl,--exclude-all-symbols`、
  `-Wl,--enable-stdcall-fixup`、`-Wl,-delayload,*`、
  `-Wl,--large-address-aware`、`-Wl,--wine-builtin`；
- 修正入口符号：Wine 传 `--entry,_mainCRTStartup`，zig/lld 会再加一个
  下划线，需要先去掉一个；
- `-c` 但未给 `-o` 时补默认 `.o`（autoconf 依赖这个行为）；
- `-print-libgcc-file-name` 返回自己准备的 `libgcc.a`；
- `-nostdlib` 探针补 `-Wl,-e,mainCRTStartup`。

完整实现见 `tools/loong64/build-loong64.sh` 中的
`$WORKDIR/toolchain/mingw/i686-w64-mingw32-gcc`。

`libgcc.a` 不能是空归档，需要包含 compiler-rt 的 64 位除法、
`__alloca` 等：

```bash
zig build-lib -target x86-windows-gnu -fcompiler-rt -O ReleaseFast \
  -femit-bin="$WORKDIR/toolchain/lib/libgcc.a" dummy.zig
```

### 2.4 原生 host 工具

脚本会自动在 `$WORKDIR/host-build` 中构建
`winebuild/widl/wrc/wmc/winegcc`。

`wrc` 编译资源需要 `locale.nls`；脚本把 `$WORKDIR/share/wine` 链接到
runtime 的 `share/wine`，并用 `--datarootdir=$WORKDIR/share` 配置 host
工具，因此不依赖宿主机的 `/usr/local/share/wine`。

---

## 3. 源码状态

分支 `loongarch-wine10` 已包含全部修改，不需要再打补丁：

- Wine 10.0 + Debian 的入口点重定位、fstype、server_tmpdir 修复；
- LoongArch server：协议版本 1、4K/16K 页分离、
  `IMAGE_FILE_MACHINE_I386`；
- 客户端：`server_tmpdir.h` 已注册，`NtYieldExecution` 优化已包含；
- 已合入的 wine-staging 性能 patch：`ntdll-APC_Performance`、
  `server-Signal_Thread`、`server-PeekMessage`、
  `gdiplus-Performance-Improvements`（见 10.6）。

`server_tmpdir.h` 未注册会导致 configure 报找不到头文件，见第 8 节。

---

## 4. 原生 wineserver 构建

在 loong64 上只编 server：

```bash
cd "$WINE_SRC"
CFLAGS="-O3 -march=la664 -mtune=la664 -flto=auto -fno-plt \
        -fno-semantic-interposition -DNDEBUG -pipe" \
LDFLAGS="-Wl,-O1 -Wl,--as-needed -flto=auto" \
./configure --without-mingw --enable-win64 --disable-tests \
  --without-x --without-freetype --without-fontconfig --without-alsa \
  --without-pulse --without-oss --without-cups --without-dbus \
  --without-gnutls --without-gstreamer --without-krb5 --without-netapi \
  --without-opencl --without-opengl --without-pcap --without-pcsclite \
  --without-sane --without-udev --without-usb --without-v4l2 \
  --without-vulkan --without-wayland --without-coreaudio

make -C server -j8
strip --strip-all server/wineserver
install -Dm755 server/wineserver \
  /opt/lat-i386-trixie/usr/lib/wine/wineserver64
```

Debian 的 `/usr/lib/wine/wineserver` 脚本会优先使用 `wineserver64`。
启动后确认：

```bash
readlink /proc/$(pgrep -x wineserver64)/cwd
# /run/user/1000/wine/server-...
```

---

## 5. i386 开发 sysroot

客户端交叉编译需要 i386 的 X11/freetype/fontconfig/gnutls 等开发文件。
不要解压 glibc/libgcc（由 zig 提供，避免头文件和目标架构冲突）。

使用的根包：

```text
libx11-dev libxext-dev libxrender-dev libxfixes-dev libxi-dev
libxrandr-dev libxinerama-dev libxcursor-dev libxcomposite-dev
libxkbcommon-dev libxkbcommon-x11-dev
libfreetype-dev libfontconfig-dev libgnutls28-dev
libgl-dev libegl-dev
```

从 Debian trixie i386 的 `Packages.gz` 递归解析依赖，跳过：

```text
libc6 libc6-dev libc-dev linux-libc-dev
libgcc-s1 libgcc-14-dev gcc-14-base
libstdc++6 libstdc++-14-dev
dpkg debconf install-info sensible-utils
```

解压到 `$WORKDIR/i386-sysroot`（约 292 MiB）。完整实现见
`tools/loong64/fetch-i386-sysroot.py`。

---

## 6. i386 客户端交叉编译

### 6.1 configure

```bash
SYS=$WORKDIR/i386-sysroot
export PATH=$WORKDIR/toolchain/mingw:$WORKDIR/toolchain/linux:$PATH
export CC=i686-linux-gnu-gcc CXX=i686-linux-gnu-g++
export CFLAGS="-O2 -g -fno-delete-null-pointer-checks"
export CPPFLAGS="-I$SYS/usr/include -I$SYS/usr/include/freetype2 \
                -I$SYS/usr/include/fontconfig"
export LDFLAGS="-L$SYS/usr/lib/i386-linux-gnu"
export PKG_CONFIG_LIBDIR="$SYS/usr/lib/i386-linux-gnu/pkgconfig:$SYS/usr/share/pkgconfig"
export PKG_CONFIG_SYSROOT_DIR="$SYS"

mkdir -p $WORKDIR/client-build
cd $WORKDIR/client-build

"$WINE_SRC/configure" \
  --host=i686-linux-gnu --build=loongarch64-linux-gnu \
  --prefix=/usr --bindir=/usr/lib/wine \
  --libdir=/usr/lib/i386-linux-gnu/wine --datarootdir=/usr/share \
  --with-wine-tools=$WORKDIR/host-build \
  --with-mingw --disable-tests \
  --without-alsa --without-pulse --without-oss --without-cups \
  --without-dbus --without-gstreamer --without-krb5 --without-netapi \
  --without-opencl --without-pcap --without-pcsclite --without-sane \
  --without-udev --without-usb --without-v4l2 --without-vulkan \
  --without-wayland --without-coreaudio
```

关键点：`--bindir` 必须是 `/usr/lib/wine`，与 Debian 一致。
`init_paths()` 用编译时的 `BINDIR` 计算 `data_dir`；如果用
`--bindir=/usr/bin`，运行时会算出
`/usr/lib/wine/../share/wine`，导致 `l_intl.nls` 加载失败，
第一次大小写比较就空指针崩溃。

### 6.2 编译

```bash
make -k -j8
```

- `loader/wine-preloader` 会失败：zig 不接受 `-Wl,-Ttext=...`。
  这个文件可以直接使用 Debian 自带的 `wine-preloader`。
- 首次编译如果 `.res` 报 `unable to load locale.nls`，检查
  `$WORKDIR/share/wine` symlink。
- 全量 PE 构建还需要注意 `-delayload`、入口符号、`libgcc.a` 等问题，
  已在 wrapper 里处理。

### 6.3 产物

```text
dlls/*/*.so                     unix 模块（ntdll.so、win32u.so、winex11.so …）
dlls/*/i386-windows/*.dll       PE DLL
dlls/*/i386-windows/*.drv       PE 驱动
programs/*/i386-windows/*.exe   PE 程序
```

---

## 7. 安装与部署

### 7.0 从零安装

前提：

- Loongnix 25 / loong64
- 宿主安装 `lat` 包（提供 `latx-i386`）
- 构建依赖：zig 0.17+、LLVM 19、`python3`、`curl`、`pkg-config`、
  `dpkg-deb`
- 首次安装需要网络下载 i386 runtime；有代理时导出
  `http_proxy`/`https_proxy`

完整步骤：

```bash
# 1. 获取源码
git clone --depth 1 --branch loongarch-wine10 \
    https://github.com/forgequanta/wine ~/wine
cd ~/wine

# 2. 构建（约 15 分钟，产物在 ~/wine-loong64-build）
tools/loong64/build-loong64.sh all

# 3. 安装：
#    自动下载 Debian trixie wine 10.0~repack + i386 依赖，
#    然后覆盖原生 wineserver64、ntdll.so 和 gdiplus.dll
sudo tools/loong64/install-wine-loong64.sh \
    --workdir ~/wine-loong64-build

# 4. 创建用户前缀并验证
export WINEPREFIX=$HOME/.wine
wine --version
wineboot -u
wine cmd /c echo OK
```

安装脚本会：

1. 用独立 apt 根下载并解包 Debian trixie `wine 10.0~repack` 及其 i386
   依赖到 `/opt/lat-i386-trixie`（不进入宿主 dpkg 数据库）；
2. 覆盖我们编译的 `wineserver64`、`i386-unix/ntdll.so` 和
   `i386-windows/gdiplus.dll`；其余 unix 模块保留 Debian（全量替换会
   触发 CEF/Flutter GPU 崩溃），其余 PE 模块也保留 Debian；
3. 建立宿主符号链接、`/usr/gnemul/lat-i386` bind mount 和 fstab 项。

常用选项：

```text
--force-runtime       重新安装 Debian i386 runtime
--skip-runtime        保留现有 runtime，只覆盖我们的模块
--skip-overlay        只装 Debian i386 runtime
--wine-version VER    固定 wine/wine32 版本
--all-unix            覆盖全部 unix 模块（实验）
```

如果机器上已有 `/opt/lat-i386-trixie`，第 3 步会自动跳过重复安装；
需要重建时加 `--force-runtime`。

LATX（`lat` 包）是宿主前提；用户 prefix 不在安装范围内。

### 7.1 备份/恢复 Debian runtime

```bash
D=/opt/lat-i386-trixie/usr/lib/i386-linux-gnu
tar -C $D -czf "$WORKDIR/wine-runtime-debian.tar.gz" wine

# 恢复
rm -rf $D/wine
tar -xzf "$WORKDIR/wine-runtime-debian.tar.gz" -C $D
```

### 7.2 已验证可用的最小替换：ntdll.so + gdiplus.dll

保留 Debian 的其他 unix 模块和其他 PE 模块，只替换 `ntdll.so` 与
`gdiplus.dll`：

```bash
D=/opt/lat-i386-trixie/usr/lib/i386-linux-gnu/wine
cp -f "$WORKDIR/client-build/dlls/ntdll/ntdll.so" "$D/i386-unix/ntdll.so"
cp -f "$WORKDIR/client-build/dlls/gdiplus/i386-windows/gdiplus.dll" \
      "$D/i386-windows/gdiplus.dll"
```

- 全量替换 `i386-unix/*.so` 会触发 CEF/Flutter 的 GPU 崩溃
  （page fault + GPU 进程反复重启）；
- 全量替换 PE 模块仍会在 `msacm32` 初始化阶段失败；
- `gdiplus.dll` 是单独验证过的 PE 替换，企业微信确实加载 Wine
  builtin gdiplus，缩放性能提升见 10.6。

该组合已验证：

- `wineboot -u` 正常；
- `wine cmd /c echo` 正常；
- 企业微信能启动，窗口、消息列表、中文渲染正常。

### 7.3 全量 PE 替换的现状

全量 PE 模块可以编译出来，镜像基址、入口 RVA、重定位表与 Debian
版本一致，但启动 `wineboot` 时会在 `msacm32.dll` / activation
context 初始化处失败：

```text
err:commdlg:DllMain failed to create activation context
err:heap:unsafe_heap_from_handle Invalid handle 00000000!
err:module:loader_init "msacm32.dll" failed to initialize
```

该问题与优化等级无关（`-O1` 同样复现），目前只使用 unix 模块替换。
后续如果要用全量 PE，需要继续定位 clang PE 侧与 Debian PE 侧的差异。

---

## 8. 已知问题速查

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| configure 报 `wine/server_tmpdir.h` 找不到 | 新头文件未注册 | 加入 `include/Makefile.in` |
| `wrc: unable to load locale.nls` | host 工具数据目录不对 | symlink 或正确的 `--datarootdir` |
| `-O0` 构建运行时报 `applying non-zero offset ...` | zig `-O0` 默认开启 UBSan | 用 `-O1` 及以上，或 `-fno-sanitize=all` |
| PE `-O2` 启动崩溃 | clang 删除空指针检查 | 加 `-fno-delete-null-pointer-checks` |
| `undefined symbol: __mainCRTStartup` | 入口符号多了一个下划线 | wrapper 去掉一个前导 `_` |
| `unsupported linker arg: --kill-at/-delayload` | zig 参数白名单 | wrapper 过滤 |
| `libgcc.a: file not found` | winegcc 用 `-print-libgcc-file-name` | 提供含 compiler-rt 的 `libgcc.a` |
| `kernel32.lib` 重复符号 | zig 自动带 mingw 默认库 | 链接时 `-nostdlib` + 自备 compiler-rt |
| `loader/wine-preloader` 失败 | zig 不支持 `-Ttext` | 使用 Debian 的 preloader |
| `l_intl.nls` 为空、`uctable=NULL` 崩溃 | `bindir` 不对导致 data_dir 错 | `--bindir=/usr/lib/wine` |

---

## 9. 验证命令

```bash
# 原生 server
readlink /proc/$(pgrep -x wineserver64)/cwd

# 客户端基本功能
WINEPREFIX=/tmp/wine-test WINEDEBUG=-all wine wineboot -u
WINEPREFIX=/tmp/wine-test WINEDEBUG=-all wine cmd /c 'echo OK'

# 企业微信
WINEPREFIX=$HOME/.wine-wecom \
  wine 'C:\Program Files (x86)\WXWork\WXWork.exe' \
  --disable-crash-reporter --disable-background-networking
```

---

## 10. 客户端优化实验（ntdll.so）

### 10.1 测量方法

用两个 i386 PE 微基准，直接压 `server_select` 路径，避免受企业微信
CEF 波动影响：

```text
/home/<user>/workspace/bench-pe/waitbench.exe
    100000 次 WaitForSingleObject(event, 0)

/home/<user>/workspace/bench-pe/suspendstress.exe
    一个线程循环 zero-timeout wait，主线程 20000 次 SuspendThread/ResumeThread
```

基线（我们的 ntdll.so，O2）：

```text
wait0 per_us ≈ 28.1
每次等待的 syscall：
  rt_sigprocmask 7.3
  getrusage      2
  sched_yield    1
  read           3.5
  writev         1.1
```

### 10.2 已采用：去掉 NtYieldExecution 里的 getrusage

`NtYieldExecution()` 原来每次超时都做两次 `getrusage()`，只是为了判断
是否真的发生了上下文切换。改成直接 `sched_yield()`：

```c
NTSTATUS WINAPI NtYieldExecution(void)
{
#ifdef HAVE_SCHED_YIELD
    sched_yield();
    return STATUS_SUCCESS;
#else
    return STATUS_NO_YIELD_PERFORMED;
#endif
}
```

微基准：28.1 → 24.9 µs（约 -11%）。

也测试过进一步去掉 `server_wait()` 里的 `NtYieldExecution()` 调用：
24.9 → 23.9 µs（再多约 -4%），但会改变超时等待的调度行为，生产版保留了
yield 调用。

### 10.3 已采用：编译参数

`ntdll.so` 使用：

```text
-O3 -g -fno-delete-null-pointer-checks -fno-plt -flto
LDFLAGS=-flto
```

- `-fno-delete-null-pointer-checks` 是必需的；
- `-fno-plt` 在 i386 上可用，微基准约再快 3%～5%；
- LTO 可用（zig/lld 支持），差异在噪声范围内；
- 生产版最终约 25.5 µs / 次等待（保留 yield 调用），对比基线约 -9%。

空闲时与企业微信基线一致（UIThread 约 1%～2%，wineserver 约 2%～3%）。

### 10.4 已否决的方案

| 方案 | 结果 |
| --- | --- |
| zero-timeout server call 跳过信号掩码 | 微基准 22 → 15.3 µs（-30%），但 `SuspendThread` 压力测试死锁，否决 |
| 每线程嵌套计数，跳过嵌套 block/unblock | 运行时段错误，未能稳定定位，否决 |

### 10.5 企业微信自动切换 A/B

用固定的自动点击脚本切换会话（每轮 30 秒、约 42 次点击）：

| 轮次 | ntdll | wineserver syscr | wineserver CPU | UIThread syscr | UIThread CPU |
| --- | --- | ---: | ---: | ---: | ---: |
| A1 | 优化 | 884,155 | 8.29s | 474,896 | 36.29s |
| A2 | 优化 | 1,249,462 | 11.22s | 757,320 | 35.39s |
| A3 | 优化 | 499,909 | 4.10s | 200,881 | 34.25s |
| B1 | Debian | 646,914 | 5.23s | 352,488 | 34.44s |
| B2 | Debian | 468,238 | 3.43s | 261,678 | 37.28s |
| B3 | Debian | 610,301 | 4.94s | 351,837 | 36.19s |

结论：

- **UIThread CPU 基本一致（约 34～37 秒 / 30 秒）**；
- server 的 syscr/CPU 波动很大（CEF 进程重建、消息同步），A/B 区间重叠；
- 切换时 `rt_sigprocmask` 仍占约 50%（约 10～11 万次 / 10 秒），
  这部分优化没有触及。

因此 microbenchmark 的收益存在，但**企业微信切换体感/CPU 没有可测的
改善**，与主观感受一致。

### 10.6 已采用：wine-staging 性能 patch

从 `wine-staging v10.0` 选取了 4 个低风险 patch：

| patch | 内容 |
| --- | --- |
| `ntdll-APC_Performance` | 异步文件 I/O 复用旧 `async_fileio` 结构，减少反复 malloc/free |
| `server-Signal_Thread` | 强杀线程时等它真正退出再唤醒等待者 |
| `server-PeekMessage` | 修正 `PeekMessage` 之后 `GetMessage` 的消息处理 |
| `gdiplus-Performance-Improvements` | 双线性缩放去掉 `ceilf/floorf`，使用预乘 ARGB |

**gdiplus 缩放微基准**（1200×1200 → 160×160，
`InterpolationModeHighQualityBilinear`，3000 次，LATX 下）：

```text
Debian gdiplus.dll   约 76.4 s
patched gdiplus.dll  约 53.0 s
```

约 **30%** 提升。企业微信确实加载 Wine builtin
`C:\windows\system32\gdiplus.dll`（`DuiLib.dll` 动态 `LoadLibrary`
用于头像/图片/缩略图），patched 版本下窗口正常，page fault / GPU
崩溃 / 错误框均为 0。

**esync（`eventfd_synchronization`）已评估但未采用**：

- `WINEESYNC=1 wine cmd` 正常，说明 esync 核心可用；
- 企业微信在 esync 下启动后主进程退出（首轮还有
  `safe_close` 断言和 `partial write`），无法作为生产配置；
- 相关改动保留在 wine fork 的 `experimental` 提交中，默认构建不包含。

### 10.7 后续可研究方向

1. **延迟 SIGUSR1 处理**：如果能把 suspend 请求延迟到 server call
   返回后处理，就可以去掉每次 server call 的两次 `rt_sigprocmask`。
   这是收益最大、但复杂度也最高的方向。
2. **PGO**：zig 支持 `-fprofile-generate/use`，但需要覆盖真实
   消息循环的训练负载。
3. **PE 侧优化**：`getsockopt`/`recvmsg` 的 socket 轮询在 PE 侧
   `ws2_32`/CEF；除 `gdiplus.dll` 外，PE 全量替换仍无法启动，暂时
   不能扩大 PE 覆盖范围。
4. **wineserver 侧**：空闲时 server 仍有约 5k syscall/s
   （epoll/read/write），可以在原生 server 上做事件合并，但主要降低
   server CPU，对客户端 LATX 开销帮助有限。

## 11. 脚本在干净环境中的验证

用远端分支重新 clone，并清空 `HOME` 和 workdir 后执行：

```bash
git clone --depth 1 --branch loongarch-wine10 \
    https://github.com/forgequanta/wine ~/wine-clean

env -i HOME=$HOME/clean-home USER=$USER LANG=C \
    PATH=/usr/local/bin:/usr/bin:/bin \
    http_proxy=... https_proxy=... \
    bash ~/wine-clean/tools/loong64/build-loong64.sh all \
      --workdir ~/clean-home/wine-build \
      --runtime /opt/lat-i386-trixie
```

结果：

```text
build_rc = 0
```

产物与功能验证：

| 项目 | 结果 |
| --- | --- |
| `wineserver` | LoongArch ELF，836 KiB，已 stripped |
| `wineboot -u` | 成功，system32 下 842 个文件 |
| `wine cmd /c echo` | 输出正常 |
| ntdll 优化 | 反汇编无 `getrusage`，只有 `sched_yield` |
| 等待微基准 | 脚本 ntdll 约 26.8 µs，Debian ntdll 约 29.9 µs（约 -10%） |
| 挂起压力测试 | 20000 次 SuspendThread/ResumeThread 通过 |
| 企业微信 | 主窗口正常，稳定后 UIThread 约 2.6%、server 约 2.8% |
| PE 产物 | 671 个 dll/exe 生成；默认不安装（msacm32 初始化问题仍在） |
| unix 覆盖 | 只覆盖 `ntdll.so`；全量覆盖会触发 CEF/Flutter GPU 崩溃 |
| PE 覆盖 | 只覆盖 `gdiplus.dll`；企业微信加载 builtin gdiplus，缩放约快 30% |

### 11.1 安装脚本干净验证

先移走现有 runtime、删除宿主链接和 fstab 项，然后只运行：

```bash
sudo tools/loong64/install-wine-loong64.sh \
  --workdir ~/wine-loong64-build
```

结果：

| 项目 | 结果 |
| --- | --- |
| 脚本返回码 | 0 |
| i386 runtime | Debian `wine 10.0~repack-6` + 依赖，约 1.1 GiB |
| 原生 server | `/opt/lat-i386-trixie/usr/lib/wine/wineserver64` |
| overlay | 只覆盖 `ntdll.so` + `gdiplus.dll`；`opengl32.so` 等其他模块保持 Debian |
| 宿主链接 / mount / fstab | 全部创建，fstab 只有 1 条 |
| `wineboot -u` | 成功，system32 下 842 个文件 |
| `wine cmd` | 正常 |
| 企业微信 | 窗口正常；page fault 0、GPU 崩溃 0、错误框 0 |
| 运行中 server | 原生 `wineserver64`，cwd `/run/user/1000/wine/server-*` |
| 稳定空闲 | UIThread 约 3.9%，server 约 3.7% |

依赖前提：

- zig 0.17+
- LLVM 19（`llvm-windres-19`、`llvm-dlltool-19`）
- `python3`、`curl`、`pkg-config`、`dpkg-deb`
- Debian i386 Wine runtime（默认 `/opt/lat-i386-trixie`）
- 首次运行需要下载 i386 sysroot（约 292 MiB），需要网络/代理

注意：如果运行环境依赖 HTTP 代理，需要在执行脚本时导出
`http_proxy`/`https_proxy`；否则 sysroot 下载会非常慢。

## 12. 参考文件

```text
tools/loong64/build-loong64.sh            全流程构建脚本
tools/loong64/fetch-i386-sysroot.py       sysroot 下载脚本
$WORKDIR/toolchain/                       自动生成的交叉编译器 wrapper
$WORKDIR/host-build/                      原生 host 工具
$WORKDIR/server-build/                    原生 wineserver
$WORKDIR/client-build/                    i386 客户端
$WORKDIR/wine-runtime-debian.tar.gz       Debian runtime 备份
```
