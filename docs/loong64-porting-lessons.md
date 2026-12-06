# LoongArch / loong64 软件移植经验

本文只记录与 **LoongArch 架构、loong64 ABI、新旧世界兼容** 直接相关的经验，来自本机实际移植 Clash Verge、Rust、Tailscale、QQ、Eclipse 和 browse 的过程。

通用问题（网络排查、下载加速、Git 权限等）不在此列。

---

## 1. 两个架构名：`loongarch64` 与 `loong64`

这是最常见、也最容易误判的一类问题。

```text
uname -m                  loongarch64    内核名
dpkg --print-architecture loong64        Debian ABI 名
```

Loongnix 25 是标准 Debian 系打包，dpkg 只认 `loong64`。但不少第三方或旧工具链打出来的包，control 里写的是内核名：

```text
Architecture: loongarch64
```

于是 apt 会把依赖解析成不存在的架构：

```text
依赖: libc6:loongarch64 (>= 2.28) 但无法安装它
```

### 关键陷阱

`dpkg-deb -f` 会做架构名映射，把 `loongarch64` 显示成 `loong64`，**掩盖包里的原文**：

```bash
dpkg-deb -f 包.deb Architecture     # 可能显示 loong64
```

必须直接读原始 control：

```bash
dpkg-deb --ctrl-tarfile 包.deb | tar -xO ./control
```

### 修正方式

优先用 AOSC 的 `loong64-it`，它只把 `Architecture: loongarch64` 改成 `Architecture: loong64` 并重建 control，不改依赖、不改程序文件：

```text
https://github.com/AOSC-Dev/loong64-it
```

也可以手工重建：

```bash
dpkg-deb -R 原包.deb /tmp/pkg
sed -i 's/^Architecture: loongarch64/Architecture: loong64/' /tmp/pkg/DEBIAN/control
dpkg-deb -b --root-owner-group /tmp/pkg 新包.deb
```

验证只改了元数据：

```bash
for a in 原包.deb 新包.deb; do
  ar p "$a" data.tar.xz | sha256sum
done
```

两个哈希应完全一致。

### 禁止的做法

- `dpkg --add-architecture loongarch64`
- `--force-architecture` / `--force-depends`
- 只根据 `dpkg-deb -f` 判断架构

---

## 2. 新旧世界 ABI 要先看 ELF

LoongArch 目前存在两套用户态 ABI，包名上看不出来，必须看二进制解释器：

| 世界 | 解释器 |
| --- | --- |
| 旧世界 | `/lib64/ld.so.1` |
| 新世界 | `/lib64/ld-linux-loongarch-lp64d.so.1` |

Loongnix 25 自带兼容层，`/lib64/ld.so.1` 指向：

```text
/usr/local/app-compat/usr/lib/loongarch64-linux-gnu/ld-2.28.so
```

### 检查命令

```bash
readelf -l 二进制 | grep -A1 INTERP
readelf -Ws 二进制 | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sort -Vu
```

### 实际教训

- **QQ**：旧世界二进制加私有解释器，靠 Loongnix 的兼容加载器正常启动。`ldd` 报 `GLIBC_2.27 not found` 是误导，不要据此改系统 glibc。
- **Eclipse 4.10**：SWT 原生库是旧世界构建，配上新世界的 Java 21 直接失败：

  ```text
  UnsatisfiedLinkError: libswt-gtk-...so: version `GLIBC_2.27' not found
  ```

  这不是配置问题，换驱动、换参数都没用，最后改用官方源的新世界版本。

结论：**同一个发行版里，新旧世界的二进制不能混着用**；遇到 `GLIBC_2.xx not found` 先判断是“缺符号”还是“世界不匹配”。

---

## 3. 控制文件写的 glibc 版本 ≠ 真实 ABI 需求

AOSC 的 loong64 包控制文件要求：

```text
glibc >= 1:2.42-6
```

但二进制实际最高只用到：

```text
Clash Verge  GLIBC_2.39
Tailscale    GLIBC_2.36
```

Loongnix 25 的 glibc 是 `2.41-13.lnd.1`，按控制文件会被判为不满足，实际完全可用。

判断方法：用 `readelf -Ws` 取最高符号版本，和控制文件要求对比，再决定是否值得绕过。

这也意味着：**不要为了满足控制文件的版本号去升级系统 glibc**。

---

## 4. 官方源优先，别硬啃旧世界包

Loongnix 官方源里同时存在新旧世界的同名软件。Eclipse 就是典型：

| 包 | 版本 | 世界 | 结果 |
| --- | --- | --- | --- |
| `eclipse-platform` | 4.10-1.lnd.3 | 旧世界 | 转换架构后能装，但 SWT 加载失败 |
| `eclipse` | 4.38.251011 | 新世界 | 直接可用 |

经验：

- 装之前先 `apt-cache policy` 看有没有更新的官方重打包版本。
- 旧世界包即便能通过元数据转换装进系统，运行时仍可能因为 ABI 不匹配失败。
- 判断依据：解释器路径、构建时间、依赖的 Java 版本（新版要求 Java 21）。

---

## 5. 第三方 loong64 包的非侵入安装

对 AOSC 等第三方发行版提供的 loong64 包，本机采用的方式是**解包到 `/opt`，不注册 dpkg**：

```bash
dpkg-deb -x 包.deb /opt/软件名
ln -s /opt/软件名/usr/bin/程序 /usr/local/bin/程序
```

适用案例：Clash Verge、Tailscale。

优点：

- 不进入依赖图，不需要为了一个包升级 glibc 或系统库
- 出问题直接删目录，系统保持干净

代价：

- 没有自动升级，需要手动替换
- 桌面入口、systemd 单元、PATH 链接要自己补
- 包自带的卸载脚本可能按 dpkg 布局写，不能直接用

适合：闭源、依赖要求过高、或上游只提供 x64/arm64 但社区有 loong64 重打包的软件。

---

## 6. 上游没有 loong64 产物时

先确认发布矩阵，再决定路线。

以 browse 为例：

```text
官方脚本 → Unsupported OS/Arch: linux/loongarch64
发布平台 → linux-x64 / linux-arm64 / darwin / windows
```

上游开源（MIT、Rust）时，本地编译是可行路线：

```bash
git clone --depth 1 仓库地址
cd 仓库/rust
cargo build --release -p 主程序 \
  --config 'profile.release.lto=false' \
  --config 'profile.release.codegen-units=16'
```

要点：

- 用 rustup 安装的官方 loongarch64 工具链（本机 1.100.1），**不要为了新软件升级系统 Rust**；系统包保持 1.85.0 即可。
- release profile 的 LTO 在 loong64 上很慢，首次构建可以临时关闭提速。
- 产物是标准 loong64 ELF，放到用户目录即可。
- 这类手工构建的程序要**关闭自动更新**，否则官方更新会拉取不存在的 loong64 包，或者用 x64/arm64 二进制覆盖掉。

上游闭源且无 loong64 产物时，只能考虑兼容层方案，而且要接受渲染、性能和稳定性的额外成本。

### 6.1 编译通过 ≠ 能运行：注意第三方框架的 CPU 特性断言

Hex 这个案例值得单独记一笔。它编译完全正常，一启动就 panic：

```text
Rune Live requires lock-free 128-bit atomics on this CPU
```

原因是 UI 框架 Rune 的 `Live` 值构造时断言 `portable_atomic::AtomicU128::is_lock_free()`。LoongArch64 要 `scq` 扩展（`CPUCFG2` bit30）才有 128 位 CAS，而**Rust 还没把 `scq` 接入 `target_has_atomic="128"`**，所以该函数恒为 `false`。

排查顺序：

```bash
# 1. CPU 到底支不支持？别信工具链的结论
cat > /tmp/cpucfg.c <<'EOF'
#include <stdio.h>
int main(void){ unsigned long c=0; __asm__ volatile("cpucfg %0,%1":"=r"(c):"r"(2UL));
  printf("CPUCFG2=0x%lx  SCQ(bit30)=%lu\n", c, (c>>30)&1); return 0; }
EOF
gcc -O2 /tmp/cpucfg.c -o /tmp/cpucfg && /tmp/cpucfg
# 3A6000: CPUCFG2=0x7e7cccc7  SCQ(bit30)=1   ← 硬件支持

# 2. 工具链支不支持？
rustc --print target-features | grep scq          # 有 scq，但 target_has_atomic 仍无 128
echo 'int main(){}' | clang -march=la664 -dM -E - | grep -i scq   # clang 19 已能生成 sc.q
```

结论：**硬件支持、工具链没接上**。第三方库若用 `is_lock_free()` 做硬断言，就会误杀这类 CPU。

处理方式是给库打最小补丁（Hex 用 `[patch]` 指向本地 vendored crate，只删一条断言），而不是改硬件假设或升级 glibc。`portable-atomic` 的 `fallback` 特性（默认开启）用序列锁模拟 `AtomicU128`，保证发布完整不撕裂。

**代价要先量化再决定**。本机实测（3A6000 @2.5 GHz）：

| 操作 | 耗时 |
| --- | --- |
| seqlock 模拟的 128 位读 | 8.9 ns/次 |
| seqlock 模拟的 128 位 CAS | 38.1 ns/次 |
| 手写 `sc.q` CAS | 24.1 ns/次 |
| 原生 64 位原子读 | 4.6 ns/次 |

看起来慢，但要结合**调用频率**判断：Hex 的 UI 每帧只在值变化时才读一次，15 个绑定里通常 0 次真实读取，总开销 < 1% 帧预算。而手写 `sc.q` 反而让读变慢（必须 `ll.d` 加锁），净收益为负。**先测频率再优化**，不要看到 ns 数就动手。

---

## 7. loongarch 图形栈的常见现象

本机是 gsgpu / loonggpu 显卡，Mesa 的 EGL/GBM 支持不完整，表现包括：

- Clash Verge（WebKit）白屏
- QQ 启动日志出现 `libGL error: No driver found`
- 窗口能出现但内容黑屏

通用绕法：

```bash
LIBGL_ALWAYS_SOFTWARE=1 MESA_LOADER_DRIVER_OVERRIDE=swrast GBM_BACKEND=dri 程序
```

必要时补私有 EGL vendor 目录和 `/usr/lib/dri` 兼容链接。

判断标准：**渲染问题通常只影响显示，不影响程序逻辑**，不要为了消除 `libGL error` 去改显卡驱动或系统库。

---

## 8. Debian sid 的 loong64 源

Debian unstable 已经有 loong64 包，可以作为补充，但要注意：

- 优先级保持低（本机 Pin-Priority `50`），Loongnix 源保持 `500`
- sid 包可能牵出系统库升级，例如：

  ```text
  rustc 1.99.1 → libgcc-16-dev、libstdc++6 16.2.0-5
  ```

- 安装前必须模拟：

  ```bash
  apt-get -s install 包名
  ```

- 只要模拟结果里出现系统库升级或卸载，就先停下来评估
- 不要用 `apt install -t unstable`

本机的取舍：系统 Rust 保持 Loongnix 的 1.85.0，需要新版本时用 rustup 装在用户目录。

---

## 9. 移植决策流程

```text
1. 官方源有 loong64 包？
   有 → apt 直接装

2. 有 deb，但 control 写 loongarch64？
   → 只转换元数据后安装（loong64-it）

3. 官方源版本太旧，或是旧世界构建？
   → 找官方源的新世界重打包版本
   → 没有再看上游是否提供 loong64

4. 上游只有 x64/arm64？
   → 开源则本地编译，关闭自动更新
   → 闭源则考虑第三方重打包或兼容层

5. 第三方包依赖要求过高？
   → 解包到 /opt，不进 dpkg
```

---

## 10. 检查清单

面对一个新软件，先跑这几条：

```bash
uname -m
dpkg --print-architecture

dpkg-deb --ctrl-tarfile 包.deb | tar -xO ./control

readelf -l 二进制 | grep -A1 INTERP
readelf -Ws 二进制 | grep -oE 'GLIBC_[0-9]+(\.[0-9]+)+' | sort -Vu

apt-cache madison 包名
apt-get -s install 包名
```

需要避免的操作：

- 不改系统 glibc、不升级系统 libstdc++
- 不使用 `--force-architecture` / `--force-depends`
- 不添加 `loongarch64` 外来架构
- 不只凭 `dpkg-deb -f` 或 `ldd` 的结论动手
- 不把新旧世界的二进制混用
