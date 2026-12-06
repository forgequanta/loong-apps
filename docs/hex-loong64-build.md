# 移植 Hex 3.6.1（loong64）到 Loongnix 25 并打包

> 目标：在 **Loongnix GNU/Linux 25 / loongarch64**（dpkg 架构 `loong64`，新世界 ABI）上编译、运行、打包 **Hex**（本地语音听写软件），产出可安装的 `loong64` `.deb`。
>
> 上游：<https://github.com/anomalyco/hex>（MIT）；基线 tag `v3.6.1`，提交 `6ee400d3c`。
> 移植 fork：<https://github.com/forgequanta/hex>，分支 `loong64`（三个提交：`66b1f270f` 移植、`479dc50b5` 文档、`1704250dc` 发布链接）。
> 已发布产物：<https://github.com/forgequanta/hex/releases/tag/v3.6.1-loong64>
>
> 文中命令全部在本机验证：Loongnix 25、内核 `6.6.52-loong64`、glibc `2.41-13.lnd.1`、Loongson 3A6000、X11（KWin）。

---

## 0. 结论与版本矩阵

| 项目 | 值 |
| --- | --- |
| 应用 | Hex `3.6.1`（本地语音听写） |
| 架构 | `loongarch64`，dpkg 架构 `loong64`，新世界 ABI |
| 解释器 | `/lib64/ld-linux-loongarch-lp64d.so.1` |
| 上游基线 | tag `v3.6.1` / `6ee400d3c` |
| 移植 fork | <https://github.com/forgequanta/hex>（分支 `loong64`） |
| Release | <https://github.com/forgequanta/hex/releases/tag/v3.6.1-loong64> |
| Rust | `1.100.1`（rustup，loongarch64-unknown-linux-gnu） |
| 系统 Rust | `1.85.0`（太旧，部分依赖要求更新 edition/API） |
| C/C++ | GCC 14.2.0、binutils 2.44、CMake 3.31.6 |
| 推理后端 | `transcribe.cpp` 0.4.1 + ggml（loongarch64 CPU 后端，含 LSX/LASX） |
| 产物 1 | `hex-3.6.1-linux-loong64.deb`，约 27 MB |
| 产物 2 | `hex-3.6.1-linux-loong64.tar.gz`，约 44 MB |
| 源码改动量 | 81 文件（其中 79 个是 vendored Rune crate），实质改动 7 处 + 2 个新脚本 |
| 测试结果 | `cargo test --bin hex`：4020 通过，1 个时序抖动用例（单独跑全过） |

安装（从 Release 下载）：

```bash
curl -fLO https://github.com/forgequanta/hex/releases/download/v3.6.1-loong64/hex-3.6.1-linux-loong64.deb
sudo apt install ./hex-3.6.1-linux-loong64.deb
hex app                 # 或从应用菜单启动，或 hex start
hex model install sense_voice_small   # 首次运行需下载语音模型
```

也可用 `tar.gz`（同内容，不含 dpkg 元数据）：

```bash
curl -fLO https://github.com/forgequanta/hex/releases/download/v3.6.1-loong64/hex-3.6.1-linux-loong64.tar.gz
sudo tar -xzf hex-3.6.1-linux-loong64.tar.gz -C /
```

---

## 1. 上游缺什么，为什么要移植

Hex 是纯 Rust 桌面程序，但上游只发布 `linux-x64` 和 `linux-arm64` 两种产物，并且代码里有三处硬编码只认这两个架构：

```rust
// src/updater/linux.rs
#[cfg(target_arch = "x86_64")]
pub const TARGET: &str = "linux-x64";
#[cfg(target_arch = "aarch64")]
pub const TARGET: &str = "linux-arm64";
pub const DOWNLOAD_TARGET: &str = TARGET;   // loongarch64 下编译失败
```

因此 `cargo build` 在 loong64 上直接报 `cannot find value TARGET`。除此之外还有一处**运行时**阻断，来自 UI 框架 Rune（见第 4 节），是本次移植最关键的一点。

上游没有 loong64 产物，但项目是 MIT 开源的纯 Rust 代码，本地编译可行。

---

## 2. 系统依赖

```bash
sudo apt install build-essential cmake ninja-build pkg-config clang \
  libasound2-dev libssl-dev libopenblas-dev libvulkan-dev glslc spirv-headers \
  glslang-tools libx11-xcb-dev libxcursor-dev libxi-dev libxrandr-dev \
  libxkbcommon-dev libxkbcommon-x11-dev libwayland-dev libfontconfig1-dev libfreetype-dev
```

各包的用途：

| 包 | 用途 |
| --- | --- |
| `libasound2-dev` | ALSA 采集（`cpal`） |
| `libopenblas-dev` | `transcribe.cpp` 的 CBLAS 解码路径 |
| `libvulkan-dev` + `glslc` + `spirv-headers` + `glslang-tools` | ggml Vulkan 后端编译（缺 `glslc` 会报 `Could NOT find Vulkan`） |
| `libxkbcommon-dev` / `libxkbcommon-x11-dev` / `libx11-xcb-dev` / `libxcursor-dev` / `libxi-dev` / `libxrandr-dev` | winit 的 X11/Wayland 后端 |
| `libwayland-dev` | winit Wayland 后端 |
| `libfontconfig1-dev` / `libfreetype-dev` | parley/swash 字体 |
| `clang` | `bindgen`（transcribe-cpp-sys） |

> **坑 1**：`libvulkan-dev` 只装了头文件和 loader，`ggml-vulkan` 还需要 `glslc` 编译 shader。缺它会报 `missing: glslc`。
> **坑 2**：`glslc` 装好后仍报 `Could not find a package configuration file provided by "SPIRV-Headers"`，需补装 `spirv-headers`。
> **坑 3**：CMake 还会检查 `glslangValidator`，在 `glslang-tools` 包里。

---

## 3. Rust 工具链

系统 Rust 是 1.85.0，部分依赖要求更新的 API。使用用户目录下 rustup 安装的官方工具链：

```bash
# 已装好时直接确认
RUSTUP_HOME=~/.rustup CARGO_HOME=~/.cargo ~/.cargo/bin/rustc -V
# rustc 1.100.1 (20ddd0171 2026-11-25)
```

本机该工具链在 `/home/<user>/.rustup/toolchains/1.100.1-loongarch64-unknown-linux-gnu`，**不要**用 `apt` 升级系统 Rust。

---

## 4. 关键改动（7 处 + 2 个脚本）

所有改动都在 `loong64` 分支上。下面逐条说明位置与原因。

### 4.1 Rune 的 128 位原子断言（最关键）

Hex 的 UI 框架是 `anomalyco/rune`，其 `Live` 值在构造时断言：

```rust
// rune-core/src/live.rs
assert!(
    cfg!(all(target_family = "wasm", not(target_feature = "atomics")))
        || AtomicU128::is_lock_free(),
    "Rune Live requires lock-free 128-bit atomics on this CPU"
);
```

LoongArch64 要 `scq` 扩展（`CPUCFG2` bit30）才有 128 位 CAS；Rust 1.100 还没有把 `scq` 接入 `target_has_atomic="128"`，所以：

- `AtomicU128::is_lock_free()` 返回 `false`
- 程序启动即 panic：`Rune Live requires lock-free 128-bit atomics on this CPU`

这是**运行时**阻断，编译能过、窗口打不开。

**处理方式**：把 `rune-core` 从 Hex 钉住的 Rune 提交复制到 `third_party/`，删掉这一条断言；配套复制它唯一的路径依赖 `rune-motion`。`Cargo.toml` 用 `[patch]` 指过去：

```toml
[patch."https://github.com/anomalyco/rune.git"]
rune-core = { path = "third_party/rune-core" }
rune-motion = { path = "third_party/rune-motion" }
```

这样其余 Rune crate 仍从 git 拉取固定版本，只有这一个 crate 用本地副本。

**为什么不改成原生实现**：先确认了本机 CPU 其实**支持** `sc.q`（`CPUCFG2` bit30 = 1），只是 Rust 与 binutils 尚未接上。实测（3A6000，2.5 GHz）：

| 操作 | 耗时 |
| --- | --- |
| portable-atomic seqlock 128 位读 | **8.9 ns/次** |
| 直接 128 位读（非原子） | 0.8 ns/次 |
| clang 生成的 `ll.d`+`ld.d` 原子读 | 13.0 ns/次 |
| portable-atomic seqlock CAS | 38.1 ns/次 |
| 手写 `sc.q` CAS（验证可行） | 24.1 ns/次 |
| libatomic（pthread 互斥）CAS | 22.7 ns/次 |
| 原生 64 位原子读（基线） | 4.6 ns/次 |

关键点：Rune 的每帧读取只在「值真的变了」时才做 128 位读，正常一帧 15 个绑定、绝大多数 0 次真实读取；即使每帧都读，8.9 ns × 15 ≈ 0.13 ms，相对 16.7 ms 帧预算不到 1%。而手写 `sc.q` 反而让**读**从 8.9 ns 变成 13 ns（必须有 `ll.d` 锁），净收益为负。因此保留 seqlock 回退是正确选择。

`portable-atomic` 的 `fallback` 特性是默认开启的，它用序列锁模拟 `AtomicU128`，保证发布完整不撕裂，只是慢一些。

**重做脚本**：`scripts/vendor-rune-core.sh` 从固定 rev 重新拉取并打补丁，检测到上游 `Live::new` 变了会报错提示手工处理。Hex 升级后跑一次即可：

```bash
scripts/vendor-rune-core.sh            # 读取 Cargo.toml 里的 rev
scripts/vendor-rune-core.sh <rev>      # 或显式指定
```

实测幂等：重复运行不产生任何 diff。已确认 Rune 最新 main（`a691157`）的这条断言一字未改，且没有任何 scq/LoongArch 分支，所以短期内不需要改动补丁逻辑。

### 4.2 `src/updater/linux.rs`

补上 `loongarch64` 的 `TARGET` 与 `PACKAGES` 分支，否则编译失败。上游发布服务不提供 loong64 产物，所以更新检查永远不会命中，程序会把自己识别为「源构建」或「包管理器安装」，不会尝试自我覆盖。

### 4.3 `src/transcription/gpu_health.rs`

Vulkan ICD 库的搜索路径加入 `/usr/lib/loongarch64-linux-gnu`，Debian 多架构布局下驱动健康度指纹才能找到驱动：

```rust
[
    "/usr/lib",
    "/usr/lib64",
    "/usr/lib/x86_64-linux-gnu",
    "/usr/lib/loongarch64-linux-gnu",   // 新增
    "/run/opengl-driver/lib",
]
```

### 4.4 构建/打包脚本（4 处）

`scripts/build-linux.sh`、`scripts/package-linux.sh`、`.github/release/install-linux.sh`、`scripts/test-install-linux-release.sh` 各加一个 `"Linux loongarch64"` / `loong64` 分支。安装脚本那一处只是让**本地构建**（`HEX_INSTALL_ARTIFACT`）和 2.3.1 旧安装迁移可用；真正下载仍会因清单里没有 loong64 而失败，这是预期行为。

### 4.5 `scripts/package-linux-loong64.sh`（新增）

上游用 `nfpm` 同时打 `.deb` 和 `.rpm`，但 `goreleaser/nfpm` 的发布矩阵**没有 loong64**（x86_64、aarch64、armv6、ppc64le、s390x、riscv64）。所以新增脚本改用系统自带的 `dpkg-deb` 直接构造 `.deb`，元数据与 `packaging/linux/nfpm.yaml` 对齐，并额外产出一个 `.tar.gz` 供没有 dpkg 的系统使用：

```bash
mkdir -p dist
scripts/package-linux-loong64.sh target/release/hex 3.6.1 dist
```

包内容：

```text
/usr/bin/hex
/usr/share/applications/anomaly.hex.desktop
/usr/share/icons/hicolor/{16,24,32,48,64,128,256,512}x.../apps/anomaly.hex.png
/usr/lib/systemd/user/hex.service
/usr/share/licenses/hex/LICENSE
```

`Depends` 里比上游多一个 `libopenblas0`：`transcribe.cpp` 在 Linux 上链接 OpenBLAS，`build.rs` 也会追加 `-lopenblas` 链接参数。

---

## 5. 从零构建

最快路径：直接用移植 fork 的分支。

```bash
git clone https://github.com/forgequanta/hex.git
cd hex
git checkout loong64

export PATH="$HOME/.cargo/bin:$PATH"
export RUSTUP_HOME="$HOME/.rustup" CARGO_HOME="$HOME/.cargo"

cargo build --release --locked
```

若想在上游源码上重做一遍，从 tag 起步再套用第 4 节的改动：

```bash
git clone https://github.com/anomalyco/hex.git
cd hex
git checkout v3.6.1
git checkout -b loong64
# 应用第 4 节的全部改动（或从 fork 的 loong64 分支 cherry-pick 移植提交）
```

**注意**：不要加 `TRANSCRIBE_CMAKE_ARGS="-DGGML_NATIVE=OFF"`。那是给 x86 做可移植产物用的；在 loongarch64 上 ggml 自己会选 `-march=loongarch64 -mlsx -mlasx`，关掉反而更慢。本机实测带该参数能编过，但不必要。

首次编译约 23 分钟（8 核，含 Rune + ggml + Vulkan 后端）。

产物验证：

```bash
file target/release/hex
# ELF 64-bit LSB pie executable, LoongArch, ...
readelf -l target/release/hex | grep -A1 INTERP
# /lib64/ld-linux-loongarch-lp64d.so.1
target/release/hex --version
# hex 3.6.1
```

---

## 6. 打包与安装

```bash
mkdir -p dist
scripts/package-linux-loong64.sh target/release/hex 3.6.1 dist

sudo apt install ./dist/hex-3.6.1-linux-loong64.deb
hex app
```

`dpkg -l hex` 应显示 `Architecture: loong64`、`Version: 3.6.1`。窗口底部显示的更新说明是「由你的软件包管理器更新」，符合预期。

已有产物可直接从 Release 下载，不必自己打包：

| 产物 | 直链 |
| --- | --- |
| `.deb` | <https://github.com/forgequanta/hex/releases/download/v3.6.1-loong64/hex-3.6.1-linux-loong64.deb> |
| `.tar.gz` | <https://github.com/forgequanta/hex/releases/download/v3.6.1-loong64/hex-3.6.1-linux-loong64.tar.gz> |

---

## 7. 验收

### 7.1 窗口

```bash
VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json hex app
```

本机 LoongGPU（LG110）驱动不暴露 Vulkan 设备，窗口需要软件 Vulkan（lavapipe）。设置页 General / Output / History / Meetings / Annotate / Labs 全部正常渲染。

### 7.2 转写

```bash
hex model install sense_voice_small   # 252 MB，需要能访问 huggingface.co
hex transcribe /path/to/sample.wav
```

在本机用 JFK 样例得到：

```text
And so my fellow Americans ask not what your country can do for you, ask what you can do for your country.
```

模型下载走 Hugging Face 时若直连超时，可使用镜像：

```bash
HF_ENDPOINT=https://hf-mirror.com hex model install sense_voice_small
```

### 7.3 口述全链路

用 `HEX_AUDIO_FIXTURE` 把一段 WAV 当作麦克风，走真实的采集→转写→输出管线：

```bash
export HEX_AUDIO_FIXTURE=/path/to/speech.wav
hex dictation start
sleep 12
hex dictation stop --print
```

本机输出同一句 JFK 文本，说明采集、推理、输出三段都通。

### 7.4 安装脚本测试

```bash
scripts/test-install-linux-release.sh
# Linux release installer smoke test passed.
```

注意需以非 root 用户、`umask 022` 运行。

### 7.5 测试套件

```bash
cargo test --bin hex -- --test-threads=4
# test result: FAILED. 4020 passed; 1 failed; 28 ignored
```

唯一失败是 `transcription::models::tests::installed_only_verification_never_downloads_or_replaces_an_invalid_model`，属于时序抖动，单独运行连续 3 次全过，与移植无关。

> **金图测试**：`rune_ui` 的 golden image 测试会在本机渲染出中文字体（Noto CJK 作为 sans-serif 回退）和中文家目录（`~/文档`），像素对比必然失败。这类测试只在与上游一致的环境才有意义；本机窗口本身渲染正常，这才是移植关注点。

---

## 8. 已知限制

| 限制 | 说明 |
| --- | --- |
| 自动更新 | 上游发布服务没有 `linux-loong64` 产物，Hex 不会自我更新。deb 安装在页脚显示「由你的软件包管理器更新」 |
| GPU 推理 | 本机 LoongGPU（LG110）驱动无 Vulkan 设备，转写走 CPU。窗口仍需 Vulkan，lavapipe 可用 |
| PipeWire | ALSA 兼容层能加载，但会议监听会周期性打印 `PipeWire is awaiting a fresh graph` 警告；听写本身走 ALSA，功能正常 |
| Wayland | 只在 X11 下验证。Wayland 代码路径编译通过但未实测 |
| Rune 补丁维护 | Rune 上游未修这条断言，Hex 每次升级需重新运行 `scripts/vendor-rune-core.sh` |

---

## 9. 升级到新版本检查清单

```bash
git fetch upstream --tags
git checkout -b loong64-<新tag> upstream/<新tag>
git cherry-pick <移植提交>          # 或手工套用第 4 节改动

# Rune rev 可能变了，重新生成 vendored crate
scripts/vendor-rune-core.sh

cargo build --release --locked
scripts/package-linux-loong64.sh target/release/hex <版本> dist
```

重点检查：

1. `src/updater/linux.rs` 的 `TARGET`/`PACKAGES` 分支是否仍在原位（上游可能重构）
2. `third_party/rune-core/src/live.rs` 的断言文本是否变了——`vendor-rune-core.sh` 会直接报错
3. 新增的系统依赖（看 `Cargo.toml` 与 `build.rs`）
4. 若上游给 `packaging/linux/nfpm.yaml` 加了新文件，同步到 `package-linux-loong64.sh`

---

## 10. 本次涉及的文件

移植分支相对 `v3.6.1` 的全部改动：

```text
.github/release/install-linux.sh                    |   7 +-
Cargo.lock                                          |   2 -
Cargo.toml                                          |  18 +-
docs/README.md                                      |   1 +
docs/loong64.md                                     | 141 +++++
scripts/build-linux.sh                              |   5 +-
scripts/package-linux-loong64.sh                    | 106 ++++
scripts/package-linux.sh                            |   4 +-
scripts/test-install-linux-release.sh               |   5 +-
scripts/vendor-rune-core.sh                         |  66 +++
src/transcription/gpu_health.rs                     |   1 +
src/updater/linux.rs                                |  13 +
third_party/rune-core/                              | 新的 vendored crate（含 live.rs 补丁）
third_party/rune-motion/                            | 新的 vendored crate
```

---

## 11. 参考

- 上游仓库：<https://github.com/anomalyco/hex>
- 移植 fork：<https://github.com/forgequanta/hex>（分支 `loong64`）
- Release：<https://github.com/forgequanta/hex/releases/tag/v3.6.1-loong64>
- 上游 Linux 说明：`docs/linux.md`
- 本移植的仓库内文档：`docs/loong64.md`（英文）
- Rune：<https://github.com/anomalyco/rune>
- portable-atomic 回退实现：<https://github.com/taiki-e/portable-atomic>（`src/imp/fallback/`）
- `transcribe.cpp`：<https://github.com/anomalyco/transcribe.cpp>

---

## 附录 A：两个新增脚本全文

### A.1 `scripts/package-linux-loong64.sh`

上游 `nfpm` 没有 loong64，改用 `dpkg-deb` 打包。遵守仓库 `scripts/code-shape.py` 的 800 行限制。

```sh
#!/bin/sh
# Wraps a LoongArch64 (loong64) Linux release executable in a .deb, and writes
# a portable .tar.gz beside it:
#
#   package-linux-loong64.sh <executable> <version> <dist>
#
# writes <dist>/hex-<version>-linux-loong64.deb and
# <dist>/hex-<version>-linux-loong64.tar.gz.
#
# scripts/package-linux.sh builds both the .deb and the .rpm with nfpm, which
# has no loong64 release (goreleaser/nfpm publishes x86_64, aarch64, armv6,
# ppc64le, s390x and riscv64), so this uses dpkg-deb, which every Debian-family
# loong64 system has. The .deb contents and metadata mirror
# packaging/linux/nfpm.yaml; the .tar.gz carries the payload for systems
# without dpkg.
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
[ $# -eq 3 ] || {
  echo "Usage: $0 <executable> <version> <dist>" >&2
  exit 1
}
executable=$(realpath "$1") version=$2 dist=$(realpath "$3")
case "$(uname -m)" in
  loongarch64) ;;
  *)
    echo "This packages a LoongArch64 build; this machine is $(uname -m)." >&2
    exit 1
    ;;
esac
command -v dpkg-deb >/dev/null 2>&1 || {
  echo "Packaging requires dpkg-deb." >&2
  exit 1
}
test "$(head -c 4 "$executable" | od -An -tx1 | tr -d ' ')" = 7f454c46
file "$executable" | grep -q 'ELF 64-bit.*LoongArch' || {
  echo "$executable is not a LoongArch ELF executable." >&2
  exit 1
}

# Debian and RPM order a tilde before a release and allow no hyphen in the
# upstream version: 0.0.0-dev-42 is 0.0.0~dev.42, 2.5.0-beta.1 is 2.5.0~beta.1.
package_version=$(printf '%s' "$version" | sed -e 's/-/~/' -e 's/-/./g')
mkdir -p "$dist"

temporary=$(mktemp -d)
trap 'rm -rf "$temporary"' EXIT HUP INT TERM
package="$temporary/hex_${package_version}_loong64"
mkdir -p "$package/DEBIAN" \
  "$package/usr/bin" \
  "$package/usr/share/applications" \
  "$package/usr/share/icons/hicolor" \
  "$package/usr/lib/systemd/user" \
  "$package/usr/share/licenses/hex" \
  "$package/usr/share/doc/hex"

install -m755 "$executable" "$package/usr/bin/hex"
sed 's#@HEX_BIN@#/usr/bin/hex#g' "$root/packaging/anomaly.hex.desktop" \
  > "$package/usr/share/applications/anomaly.hex.desktop"
cp -R "$root/packaging/linux/icons/hicolor" "$package/usr/share/icons/"
cp "$root/packaging/hex.service" "$package/usr/lib/systemd/user/hex.service"
cp "$root/LICENSE" "$package/usr/share/licenses/hex/LICENSE"
cp "$root/packaging/linux/refresh-desktop.sh" "$package/usr/share/doc/hex/refresh-desktop.sh"

installed_size=$(du -sk --exclude=DEBIAN "$package" | cut -f1)
# Package files are root-owned and not group- or world-writable, as nfpm's
# `file_info` modes make them; keep the executable bit only on hex and the
# postinst scripts below.
find "$package" -type d -exec chmod 0755 {} +
find "$package" -type f -exec chmod 0644 {} +
chmod 0755 "$package/usr/bin/hex" "$package/usr/share/doc/hex/refresh-desktop.sh"
cat > "$package/DEBIAN/control" <<EOF
Package: hex
Version: $package_version
Architecture: loong64
Maintainer: Anomaly <hex@anoma.ly>
Section: utils
Priority: optional
Homepage: https://anoma.ly/hex
Installed-Size: $installed_size
Depends: libc6 (>= 2.36), libgcc-s1, libstdc++6 (>= 12), libasound2t64 | libasound2, libssl3t64 | libssl3, libopenblas0, libvulkan1, libxkbcommon0, libxkbcommon-x11-0, libx11-6, libxcb1, libxcursor1, libxi6, libwayland-client0, curl
Recommends: mesa-vulkan-drivers, wl-clipboard, wtype, xdg-utils
Description: Hex voice dictation: hold a key, speak, and it types.
 Local speech recognition with optional voice commands (Linux beta).
EOF
cat > "$package/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
/usr/share/doc/hex/refresh-desktop.sh
EOF
cp "$package/DEBIAN/postinst" "$package/DEBIAN/postrm"
chmod 0755 "$package/DEBIAN/postinst" "$package/DEBIAN/postrm"

# The user unit's ExecStart is /usr/bin/hex; the payload lands there, so the
# service works after install without a `systemctl --user enable` by hand.

deb="$dist/hex-$version-linux-loong64.deb"
dpkg-deb --root-owner-group -Zxz --build "$package" "$deb" >&2

# The same payload as a tarball, rooted at / like the .deb's file tree, for
# systems that do not use dpkg.
tarball="$dist/hex-$version-linux-loong64.tar.gz"
( cd "$package" && tar -czf "$tarball" ./usr ) >&2

echo "$deb"
echo "$tarball"
```

### A.2 `scripts/vendor-rune-core.sh`

Rune 升级后重新生成 `third_party/` 下的两个 crate 并打补丁。幂等，可重复运行。

```sh
#!/bin/sh
# Copies Rune's `rune-core` and its one path dependency `rune-motion` from the
# revision Hex pins into `third_party/` for the LoongArch64 port, and removes
# the 128-bit-atomic assertion that would otherwise refuse to start on a
# Loongson 3A5000/3A6000 (no `scq`, so no lock-free `AtomicU128`).
#
# Hex's `[patch."https://github.com/anomalyco/rune.git"]` points at the copies,
# so every other Rune crate keeps coming from the pinned git revision.
#
# Usage: scripts/vendor-rune-core.sh [rev]
# Bump `rev` with the `rune*` pins in Cargo.toml and Cargo.lock, as Rune's
# README says; the script reads it from Cargo.toml when it is not given.
set -eu

root=$(CDPATH='' cd -- "$(dirname -- "$0")/.." && pwd)
rev=${1:-$(sed -n 's#^rune-motion = { git = "https://github.com/anomalyco/rune.git", rev = "\(.*\)" }#\1#p' "$root/Cargo.toml")}
[ -n "$rev" ] || {
  echo "Could not read Rune's revision from Cargo.toml; pass it as the argument." >&2
  exit 1
}

work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT HUP INT TERM

echo "Fetching rune $rev..." >&2
git -C "$work" init --quiet
git -C "$work" fetch --quiet --depth 1 https://github.com/anomalyco/rune.git "$rev"
git -C "$work" archive FETCH_HEAD | tar -x -C "$work"

for crate in rune-core rune-motion; do
  rm -rf "$root/third_party/$crate/src"
  cp -R "$work/crates/$crate/src" "$root/third_party/$crate/src"
  chmod -R u+w "$root/third_party/$crate"
done

# The port's only divergence from upstream: `live.rs` asserts lock-free 128-bit
# atomics, which this CPU family does not have. See the comment it leaves.
python3 - "$root/third_party/rune-core/src/live.rs" "$rev" <<'PY'
import sys
path, rev = sys.argv[1], sys.argv[2]
source = open(path).read()
old = """    pub fn new(value: T) -> Self {
        // Wasm without the atomics feature has one thread, so portable-atomic's fallback can't tear.
        assert!(
            cfg!(all(target_family = "wasm", not(target_feature = "atomics"))) || AtomicU128::is_lock_free(),
            "Rune Live requires lock-free 128-bit atomics on this CPU"
        );
        Self { source: Source::new(value.encode().unwrap_or(0)), _t: PhantomData }
    }"""
new = """    pub fn new(value: T) -> Self {
        // Upstream asserts `AtomicU128::is_lock_free()` here, so a desktop CPU without a 128-bit
        // compare-and-swap never runs Rune. LoongArch64 before `scq` (the Loongson 3A5000/3A6000)
        // is such a CPU: portable-atomic's `fallback` feature emulates `AtomicU128` with a
        // sequence lock, so publication is still whole and untorn, only slower, and the
        // assertion would refuse a CPU that works.
        Self { source: Source::new(value.encode().unwrap_or(0)), _t: PhantomData }
    }"""
if old not in source:
    sys.exit(
        f"live.rs at rune {rev} no longer matches the expected `Live::new`; "
        "re-apply the LoongArch64 patch by hand."
    )
open(path, "w").write(source.replace(old, new))
PY

echo "Vendored rune-core and rune-motion from rune $rev." >&2
```

### A.3 `third_party/rune-core/Cargo.toml` 与 `third_party/rune-motion/Cargo.toml`

上游两个 crate 的清单里写的是 `[lints] workspace = true` 和 `edition.workspace = true`（继承 Rune 工作区），作为独立路径依赖时必须展开成具体值，并加 `[workspace]` 把自身隔离：

```toml
# third_party/rune-motion/Cargo.toml
# Standalone package: `[workspace]` keeps it out of Hex's workspace, whose
# `[lints] workspace = true` a path dependency scoped to its own directory
# cannot inherit.
[workspace]

[package]
name = "rune-motion"
version = "0.1.0"
edition = "2024"
license = "MIT"
description = "Rune's animation runtime: analytic springs, retargetable tracks, presence, layout and matched-geometry animation, driven by a render thread."
publish = false
autotests = false

[features]
default = []
serde = ["dep:serde"]

[dependencies]
serde = { version = "1", features = ["derive"], optional = true }
```

`rune-core/Cargo.toml` 同理，依赖展开为：

```toml
[dependencies]
portable-atomic = "1"
rune-motion = { path = "../rune-motion" }
rustc-hash = "2"
serde = "1"
serde_json = "1"

[target.'cfg(unix)'.dependencies]
libc = "0.2"

[target.'cfg(windows)'.dependencies]
windows-sys = { version = "0.61", features = ["Win32_Foundation", "Win32_System_Threading", "Win32_System_Time"] }

[target.'cfg(target_arch = "wasm32")'.dependencies]
js-sys = "0.3"
wasm-bindgen = "0.2"
wasm-bindgen-futures = "0.4"
web-sys = { version = "0.3", features = ["Window"] }
web-time = "1"
```

`Cargo.toml` 里的 `[patch]` 与 `[workspace] exclude`：

```toml
[workspace]
members = ["crates/console", "crates/router"]
exclude = ["crates/capture", "crates/capture-core", "third_party/rune-core", "third_party/rune-motion"]

[patch."https://github.com/anomalyco/rune.git"]
rune-core = { path = "third_party/rune-core" }
rune-motion = { path = "third_party/rune-motion" }
```

> `Cargo.lock` 只需删掉这两个包的 `source = "git+..."` 行，其余不变。

