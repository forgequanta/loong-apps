# opencode 2.4.2（loong64）完整构建指南

> 目标：在 **Loongnix 25 / loongarch64** 上，从上游源码构建出可用的 `opencode v2.4.2`，
> 包含 TUI、浏览器 UI、PTY（进程内 + 终端面板）功能，全程**不修改系统目录**。
>
> 本指南中的每条命令均在 2026-11-28 于一台 Loongnix 25 机器（glibc 2.41、内核 6.6.52-loong64）
> 上按顺序执行并验证；文末 `verify-opencode.sh` 为端到端验收脚本。
>
> 配套脚本在本仓库 `scripts/opencode-2.4.2/`；文末附录 A 是它们的同内容备份，单独转发本文件时也可用。
>
> **本文自包含**：不需要先读其他文档即可照做。唯一需要的是 4 个脚本
> （本仓库 `scripts/opencode-2.4.2/`，或附录 A）。

---

## 0. 结论与版本矩阵

上游 v2.4.2 的 26 个 release 资产里没有 loong64，因此必须自己编译。最终产物：

| 组件 | 版本 | 来源 |
| --- | --- | --- |
| opencode | 2.4.2 | GitHub tag `v2.4.2` |
| OpenTUI（TUI 渲染库） | 0.9.9 | GitHub tag `v0.9.9`，用 Zig 编译 |
| bun（运行时/构建器） | 1.4.3 | loongarchlinux `extra` |
| Zig（编 OpenTUI） | 0.17.1 | loongarchlinux `extra` |
| Zig（编 Ghostty） | **0.16.0** | ziglang.org 官方 tar |
| Rust（编 daemon） | 1.100.0 | loongarchlinux `extra`（系统自带 1.85 编不过） |
| Ghostty（终端模拟） | revision `ab0b9da9e88fcb4b0533a1854e84628f663930af` | GitHub |
| ICU | 78.3 | loongarchlinux `core`（系统只有 76） |

---

## 0.1 你需要哪些文件（交付清单）

本指南本身**不包含**脚本正文，需要同时拿到下面 4 个文件（与指南放在同一目录）：

| 文件 | 作用 | sha256（前 16 位） |
| --- | --- | --- |
| `patches-242.py` | 源码补丁 | `fb5b974f5ff981eb` |
| `patches-ghostty.py` | Ghostty ABI 补丁 | `e50f9adbb343479e` |
| `extract-app-archive.py` | 提取 Web UI 归档 | `ebb867da6ce3d1cc` |
| `verify-opencode.sh` | 端到端验收 | `c0a7de4b458bee3a` |

> 这 4 个脚本在仓库 `scripts/opencode-2.4.2/`；附录 A 为同内容备份（便于单文件转发）。
> 本手册不依赖其他文档。

---

## 0.2 执行约定（照做前先看）

- 所有命令建议在**同一个 shell** 里顺序执行（2.1 设置的 `$OC`、`$MIRROR` 等变量后续步骤要用）。
  如果分多个 shell，每段执行前先重新 `export` 一遍。
- 附录 A 的脚本保存后：`chmod +x verify-opencode.sh`（`patches-*.py`、`extract-app-archive.py` 不需要执行位）。
- 2.5 的 node-gyp 编译应产出 `build/Release/watcher.node`；如果不存在，说明 Node 头文件或编译器有问题，
  先解决再继续（否则 2.11 构建会报找不到 `@parcel/watcher/.../watcher.node`）。
- 每步命令后的"期望输出"是排错基准；对不上就先停下来，不要继续下一步。

---

## 1. 快速路径：直接用已构建好的便携目录

如果你只是要运行，不需要构建，用现成目录即可（约 256 MB）：

```bash
cd oc-research/opencode-portable-2.4.2
./opencode --version          # opencode v2.4.2
./opencode                     # TUI
./opencode serve --port 4096   # 浏览器 UI（先看第 7 节注意事项）
```

成品目录（约 256 MB）不在本仓库中；可自行构建，或向维护者索取。

> 想复现构建过程 / 自己跟进新版本，继续往下。

---

## 2. 从零构建

### 2.1 准备目录与变量

```bash
export OC="$HOME/oc-build"                # 工作量目录（建议 ≥15 GB 空闲）
export SCRIPTS="/path/to/loong-apps/scripts/opencode-2.4.2"   # 本仓库脚本目录
export MIRROR="https://mirrors.pku.edu.cn/loongarch-lcpu/archlinux"
export NPM_REGISTRY="https://registry.npmmirror.com"   # 直连 npmjs 不通
mkdir -p "$OC"/{tools,src,app}
cd "$OC"
```

### 2.2 系统依赖（apt）

```bash
sudo apt install -y build-essential python3 zstd git curl ca-certificates pkg-config \
                    libssl-dev
```

Node.js：构建 `@parcel/watcher` 需要 node + node-gyp。推荐用 nvm 装 Node 22（本指南实测路径）：

```bash
# 如果已有 node 22 可跳过
curl -o- https://raw.githubusercontent.com/nvm-sh/nvm/v0.40.1/install.sh | bash
. "$HOME/.nvm/nvm.sh" && nvm install 22
node -v          # v22.x
```

### 2.3 工具链

全部**解包到 $OC/tools**，不装进系统。

```bash
cd "$OC/tools"

# --- bun 1.4.3（构建器 + 运行时）；需要 ICU 78 才能启动
curl -fLO "$MIRROR/extra/os/loong64/bun-1.4.3-1-loong64.pkg.tar.zst"
mkdir -p bun && zstd -dc bun-1.4.3-1-loong64.pkg.tar.zst | tar -xf - -C bun
curl -fLO "$MIRROR/core/os/loong64/icu-78.3-1-loong64.pkg.tar.zst"
mkdir -p icu78 && zstd -dc icu-78.3-1-loong64.pkg.tar.zst | tar -xf - -C icu78

# --- zig 0.16.0（编 Ghostty；Ghostty 会硬性校验版本）
curl -fLO https://ziglang.org/download/0.16.0/zig-loongarch64-linux-0.16.0.tar.xz
echo "2503be8ecc5965f1f7962471d267d9f83fcb3cc2f7ff78ac34093b9722bbea93  zig-loongarch64-linux-0.16.0.tar.xz" | sha256sum -c -
mkdir -p zig016 && tar xf zig-loongarch64-linux-0.16.0.tar.xz -C zig016 --strip-components=1

# --- zig 0.17.1（编 OpenTUI；loongarchlinux 包，需要 LLVM22 运行库）
curl -fLO "$MIRROR/extra/os/loong64/zig-0.17.1-1-loong64.pkg.tar.zst"
curl -fLO "$MIRROR/extra/os/loong64/clang22-22.1.8-1-loong64.pkg.tar.zst"
curl -fLO "$MIRROR/extra/os/loong64/llvm22-libs-22.1.8-2-loong64.pkg.tar.zst"
curl -fLO "$MIRROR/extra/os/loong64/lld22-22.1.8-1-loong64.pkg.tar.zst"
mkdir -p zig017 && for f in zig-0.17.1-1-loong64.pkg.tar.zst clang22-*.pkg.tar.zst llvm22-libs-*.pkg.tar.zst lld22-*.pkg.tar.zst; do
  zstd -dc "$f" | tar -xf - -C zig017
done

# --- rust 1.100（编 process-daemon）；需要 LLVM23 运行库
curl -fLO "$MIRROR/extra/os/loong64/rust-1:1.100.0-1-loong64.pkg.tar.zst"
curl -fLO "$MIRROR/extra/os/loong64/llvm-libs-23.1.5-1-loong64.pkg.tar.zst"
mkdir -p rust && for f in "rust-1:1.100.0-1-loong64.pkg.tar.zst" llvm-libs-23.1.5-1-loong64.pkg.tar.zst; do
  zstd -dc "$f" | tar -xf - -C rust
done

# --- libxml2.so.16（rust/zig 运行库依赖；系统是 loongarchlinux 以外的版本）
curl -fLO "$MIRROR/core/os/loong64/libxml2-2.15.4-1-loong64.pkg.tar.zst"
mkdir -p libxml2 && zstd -dc libxml2-2.15.4-1-loong64.pkg.tar.zst | tar -xf - -C libxml2

# --- 兼容层：libedit.so.0（系统只有 .so.2）、libxml2.so.16
mkdir -p compat
ln -sf /usr/lib/loongarch64-linux-gnu/libedit.so.2 compat/libedit.so.0
ln -sf "$OC/tools/libxml2/usr/lib/libxml2.so.16" compat/libxml2.so.16
```

> 说明：这几个 `LD_LIBRARY_PATH` 兼容库只影响我们解包出来的 rustc/zig，**不动系统**。

**给 zig 0.17.1 打一个 glibc 头文件补丁**（translate-c 在 loongarch64 上不定义 `__loongarch_grlen`，
否则 OpenTUI 构建会报 `unsupported ABI`）：

```bash
python3 - <<'PY'
import os, pathlib
p = pathlib.Path(os.environ.get("OC", os.path.expanduser("~/oc-build"))) / "tools/zig017/usr/lib/zig/libc/include/loongarch-linux-gnu/bits/wordsize.h"
s = p.read_text()
old = '''// zig patch: handle 32-bit and 64-bit in the same header
#if __loongarch_grlen == (__SIZEOF_POINTER__ * 8)
# define __WORDSIZE __loongarch_grlen
#else
# error unsupported ABI
#endif'''
new = '''// zig patch: handle 32-bit and 64-bit in the same header
#if !defined(__WORDSIZE)
# if defined(__loongarch_grlen) && __loongarch_grlen == 32
#  define __WORDSIZE 32
# else
#  define __WORDSIZE 64
# endif
#endif'''
assert old in s
p.write_text(s.replace(old, new))
print("patched wordsize.h")
PY
```

验证工具链：

```bash
export LD_BASE="$OC/tools/icu78/usr/lib:$OC/tools/compat:$OC/tools/rust/usr/lib:$OC/tools/zig017/usr/lib"
LD_LIBRARY_PATH="$LD_BASE" "$OC/tools/bun/usr/bin/bun" --version          # 1.4.3
"$OC/tools/zig016/zig" version                                            # 0.16.0
LD_LIBRARY_PATH="$LD_BASE" "$OC/tools/zig017/usr/bin/zig" version         # 0.17.1
LD_LIBRARY_PATH="$LD_BASE" "$OC/tools/rust/usr/bin/rustc" --version       # 1.100.0
cargo --version                                                           # 系统 1.85 即可
```

> `rust/usr/bin/cargo` 依赖 `libssl.so.4`（本机没有），所以**用系统的 cargo 1.85 驱动 rustc 1.100**，
> 通过 `RUSTC=` 指定（见 2.10）。

### 2.4 源码

```bash
cd "$OC/src"

# opencode 2.4.2（约 85 MB）
curl -fL -o opencode-2.4.2.tar.gz \
  https://codeload.github.com/anomalyco/opencode/tar.gz/refs/tags/v2.4.2
tar xzf opencode-2.4.2.tar.gz && mv opencode-2.4.2 work

# OpenTUI 0.9.9（约 36 MB）
curl -fL -o opentui-0.9.9.tar.gz \
  https://codeload.github.com/anomalyco/opentui/tar.gz/refs/tags/v0.9.9
tar xzf opentui-0.9.9.tar.gz && mv opentui-0.9.9 opentui

# Ghostty：必须是指定 revision 的 git checkout（build.rs 会校验 HEAD）
mkdir -p ghostty && cd ghostty
git init -q . && git remote add origin https://github.com/ghostty-org/ghostty.git
git fetch --depth=1 origin ab0b9da9e88fcb4b0533a1854e84628f663930af
git checkout -q --detach FETCH_HEAD
git rev-parse HEAD     # 必须等于上面那个 sha
cd "$OC/src"
```

> 没有代理时，也可以让别人用浏览器下 tarball 给你：opencode / opentui 用上面的 codeload 地址；
> ghostty 用 `https://github.com/ghostty-org/ghostty/archive/<sha>.tar.gz` 解压后目录不是 git checkout，
> 此时需要 `git init && git add -A && git commit` 并让 `rev-parse HEAD` 等于该 sha（或者改 build.rs 跳过校验）。

### 2.5 安装 npm 依赖

```bash
cd "$OC/src/work"

# bun 的 lockfile 把所有平台的 optional 依赖标成 cpu:none，要把 loong64 的打开
sed -i '/linux-loong64/s/"cpu": "none"/"cpu": "loong64"/' bun.lock

LD_LIBRARY_PATH="$OC/tools/icu78/usr/lib" \
BUN_CONFIG_REGISTRY="$NPM_REGISTRY" \
"$OC/tools/bun/usr/bin/bun" install --ignore-scripts
```

编译 `@parcel/watcher`（loongarchlinux 没有预编译包，必须本地编）：

```bash
cd "$OC/src/work/packages/core/node_modules/@parcel/watcher"
NODE_PREFIX="$(dirname "$(dirname "$(command -v node)")")"    # nvm: ~/.nvm/versions/node/v22.x
node "$NODE_PREFIX/lib/node_modules/npm/node_modules/node-gyp/bin/node-gyp.js" \
  rebuild --nodedir="$NODE_PREFIX"
ls -l build/Release/watcher.node    # 必须存在，否则先排查 Node 头文件/编译器
```

> 用 apt 的 node-gyp 也可以：`node-gyp rebuild --nodedir=/usr`（需要 `nodejs-dev` 提供头文件）。
> 产物：`build/Release/watcher.node`，后面构建脚本会直接引用它。

### 2.6 打源码补丁

把 `patches-242.py` 复制到 `$OC/src/`（它默认找同目录下的 `work/`），执行：

```bash
cp "$SCRIPTS/patches-242.py" "$OC/src/"
cd "$OC/src" && python3 patches-242.py
```

它会改这些地方（幂等，可重复执行）：

| # | 文件 | 改动 |
| --- | --- | --- |
| 1 | `packages/script/src/index.ts` | bun 版本要求放宽为 `>=1.4.3` |
| 2 | `script/native-arch.ts` | ELF `e_machine=258` → `loong64`，`verify()` 签名 |
| 3 | `packages/cli/script/build.ts` | 增加 `linux-loong64` 目标；parcel watcher 指向本地产物；iroh 置空；ws 改为属性式 re-export；注入 Web UI 归档 |
| 4 | `packages/core/package.json` | `#fff` → workerd 实现（无 loong64 原生包） |
| 5 | `packages/cli/package.json`、`packages/simulation/package.json` | `ws` 8.21 → 8.22 |
| 6 | `packages/cli/script/opencode-pty.ts` | 架构白名单加 `loong64` |
| 7 | `packages/process-daemon/Cargo.toml` | `rust-version` 1.90 → 1.85（用 1.100 编） |
| 8 | `packages/process-daemon/src/ghostty/{ffi.rs,mod.rs}` | Ghostty FFI 两处按值结构体改指针（loongarch64 ABI 修复） |

> 注意：对 `@opentui/core`（node_modules 里）的修改必须在 `bun install` 之后执行，本步骤满足。
> 正常应看到 3 行 `patched opentui: ...`；若出现 `WARN: opentui loong64 guard not patched`，
> 说明 2.5 的依赖没装好，先修好再继续。

改完后重新跑一次依赖安装（ws 版本变了）：

```bash
cd "$OC/src/work"
LD_LIBRARY_PATH="$OC/tools/icu78/usr/lib" BUN_CONFIG_REGISTRY="$NPM_REGISTRY" \
  "$OC/tools/bun/usr/bin/bun" install --ignore-scripts
```

### 2.7 编译 OpenTUI 原生库（Zig 0.17.1）

```bash
cd "$OC/src/opentui/packages/native"
bash scripts/prepare-zig-deps.sh        # 依赖已 vendored 在仓库里，无需联网

LD_LIBRARY_PATH="$OC/tools/zig017/usr/lib:$OC/tools/compat:$OC/tools/icu78/usr/lib" \
ZIG_GLOBAL_CACHE_DIR="$OC/zig-cache-opentui" \
"$OC/tools/zig017/usr/bin/zig" build -Doptimize=ReleaseFast \
  -Dlibrary-target=loongarch64-linux-gnu.2.36
```

产物：`lib/loongarch64-linux-gnu.2.36/libopentui.so`（约 32 MiB）。

### 2.8 准备 Web UI 归档

loong64 上跑不了 `vite build`（bun 没有 WebAssembly；node 走 Loongnix 的 app-compat 旧 glibc；
rolldown 的 wasm 版又要 SIMD）。但 Web UI 是纯 JS/CSS，直接复用官方 release 的归档：

```bash
cd "$OC/app"
curl -fL -O https://github.com/anomalyco/opencode/releases/download/v2.4.2/opencode-linux-x64.tar.gz
tar xzf opencode-linux-x64.tar.gz                    # 得到 ./opencode（x64 二进制，只用它的内嵌资源）
python3 "$SCRIPTS/extract-app-archive.py" opencode app-archive-2.4.2.bin
# 期望输出：offset=... entries=2882 size=26.88MB
```

### 2.9 编译 librust_pty（进程内 PTY）

```bash
cd "$OC/src"
curl -fL -o bun-pty.tgz https://codeload.github.com/sursaone/bun-pty/tar.gz/refs/tags/v0.4.11
tar xzf bun-pty.tgz && cd bun-pty-0.4.11/rust-pty

# crates.io 走 rsproxy 镜像
export CARGO_HOME="$OC/cargo-home"
mkdir -p "$CARGO_HOME"
cat > "$CARGO_HOME/config.toml" <<'EOF'
[source.crates-io]
replace-with = "rsproxy"
[source.rsproxy]
registry = "sparse+https://rsproxy.cn/index/"
[net]
retry = 3
EOF

cargo fetch
# nix 0.25.1 的 ioctl 白名单没有 loongarch64：给它补一行（幂等）
NIX=$(find "$CARGO_HOME/registry/src" -maxdepth 2 -type d -name 'nix-0.25.1' | head -1)
python3 - "$NIX/src/sys/ioctl/linux.rs" <<'PY'
import sys, pathlib
p = pathlib.Path(sys.argv[1]); s = p.read_text()
if 'target_arch = "loongarch64"' in s:
    print("nix already patched")
else:
    s = s.replace('    target_arch = "riscv64"', '    target_arch = "riscv64",\n    target_arch = "loongarch64"', 1)
    p.write_text(s); print("patched nix ioctl consts")
PY
cargo build --release
```

把产物放进 bun-pty 的**两个**文件名（Bun 会把两条 require 都静态打进产物）：

```bash
D="$OC/src/work/node_modules/.bun/bun-pty@0.4.11/node_modules/bun-pty/rust-pty/target/release"
cp target/release/librust_pty.so "$D/librust_pty.so"
cp target/release/librust_pty.so "$D/librust_pty_musl.so"
```

> `bun-pty` 版本要和 lockfile 一致（2.4.2 用的是 0.4.11）。如不一致，按 `ls node_modules/.bun | grep bun-pty` 改路径。

### 2.10 编译 opencode-pty daemon（终端面板）

```bash
# 1) 先给 Ghostty 打 ABI 补丁
python3 "$SCRIPTS/patches-ghostty.py" "$OC/src/ghostty"
# 期望：patched terminal.zig / formatter.zig

# 2) 编 daemon（zig 拉 ghostty 依赖必须直连，先关代理）
unset https_proxy http_proxy HTTPS_PROXY HTTP_PROXY
export CARGO_HOME="$OC/cargo-home"
cd "$OC/src/work/packages/process-daemon"
GHOSTTY_SOURCE_DIR="$OC/src/ghostty" \
RUSTC="$OC/tools/rust/usr/bin/rustc" \
PATH="$OC/tools/zig016:$PATH" \
LD_LIBRARY_PATH="$OC/tools/rust/usr/lib:$OC/tools/compat:$OC/tools/zig017/usr/lib:$OC/tools/icu78/usr/lib" \
ZIG_GLOBAL_CACHE_DIR="$OC/zig-cache-ghostty" \
cargo build --release
```

注意：
- 必须用 **zig 0.16.0**（PATH 里第一个 zig），Ghostty 的 `requireZig` 会拒绝 0.17。
- Ghostty 的依赖从 `deps.files.ghostty.org` 拉取，**不要走代理**（代理会返回 400），直连即可。
- 产物：`target/release/opencode-pty`（约 3.4 MB）。

### 2.11 编译 CLI（注入 Web UI 与 daemon）

```bash
cd "$OC/src/work/packages/cli"
LD_LIBRARY_PATH="$OC/tools/icu78/usr/lib" \
OPENCODE_PTY_BIN="$OC/src/work/packages/process-daemon/target/release/opencode-pty" \
OPENCODE_APP_ARCHIVE_FILE="$OC/app/app-archive-2.4.2.bin" \
OPENCODE_TARGET=linux-loong64 OPENCODE_VERSION=2.4.2 \
"$OC/tools/bun/usr/bin/bun" run ./script/build.ts --skip-install --skip-web-ui
```

产物：`dist/cli-linux-loong64/bin/opencode`（约 185 MiB，内含 26.9 MB Web UI 与 3.4 MB daemon）。
构建脚本会用 `NativeArch.verify` 检查产物内所有 ELF 都是 loong64，不通过会直接报错。

### 2.12 打包便携目录

```bash
OUT="$HOME/oc-dist/opencode-2.4.2"
mkdir -p "$OUT"/{bin,lib}
install -m755 "$OC/src/work/packages/cli/dist/cli-linux-loong64/bin/opencode" "$OUT/bin/opencode"
install -m755 "$OC/src/opentui/packages/native/lib/loongarch64-linux-gnu.2.36/libopentui.so" "$OUT/lib/libopentui.so"
cp -a "$OC/tools/icu78/usr/lib/libicu"{data,uc,i18n}.so.78* "$OUT/lib/"

cat > "$OUT/opencode" <<'EOF'
#!/bin/sh
set -e
DIR=$(CDPATH= cd -- "$(dirname -- "$(readlink -f "$0" 2>/dev/null || echo "$0")")" && pwd)
if [ "${1:-}" = "upgrade" ] || [ "${1:-}" = "update" ]; then
  echo "已阻止：官方升级通道没有 loongarch64 制品，会装成错误架构。" >&2
  exit 1
fi
export LD_LIBRARY_PATH="$DIR/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
export OPENTUI_LIB_PATH="$DIR/lib/libopentui.so"
exec "$DIR/bin/opencode" "$@"
EOF
chmod 755 "$OUT/opencode"
```

### 2.13 验收

```bash
# 端到端（版本 / 建终端 / 执行命令 / snapshot 渲染）
"$SCRIPTS/verify-opencode.sh" "$OUT/opencode"
# 最后一行应为：全部通过 ✅
```

手工验收：

```bash
"$OUT/opencode" --version        # opencode v2.4.2
"$OUT/opencode"                  # TUI 正常渲染
"$OUT/opencode" serve --port 4096
# 浏览器打开 http://127.0.0.1:4096（注意第 7 节）
```

---

## 3. 关键原理与坑（移植时必读）

| # | 问题 | 现象 | 解决 |
| --- | --- | --- | --- |
| 1 | OpenTUI 的 `bun:ffi` 在 loong64 上需要 JIT | TUI 渲染库加载失败 | 实测 bun 1.4.3 的 `bun:ffi`/`JSCallback` 在本机可用，**不需要 Koffi**；只需给 `getNativeAssetDescriptor` 放行 `linux+loong64` |
| 2 | `libopentui.so` 路径 | 2.2.5 时代硬编码 `/usr/lib/opencode` | 0.9.9 起支持 `OPENTUI_LIB_PATH` 环境变量，便携化即可 |
| 3 | Zig 0.17 的 glibc 头 translate-c | `unsupported ABI`（`__loongarch_grlen` 未定义） | 改 `wordsize.h`（2.3 里的补丁） |
| 4 | rustc/zig 包依赖新版 LLVM 运行库 | `libLLVM.so.23.1 not found` / `libclang-cpp.so.22.1 not found` | 解包 llvm-libs 23 / clang22+llvm22-libs，用 `LD_LIBRARY_PATH` 提供 |
| 5 | `libedit.so.0` / `libxml2.so.16` 缺失 | 同上 | 软链系统 `libedit.so.2`、用 loongarchlinux 的 libxml2 |
| 6 | Ghostty 只认 zig 0.16.0 | `Your Zig version does not meet the required build version` | 用官方 0.16.0 tar，放 PATH 首位 |
| 7 | Ghostty 依赖源走代理返回 400 | `bad HTTP response code: '400'` | zig 拉依赖时**取消代理** |
| 8 | Ghostty FFI 的 loongarch64 ABI | 建终端失败 / snapshot 503 `Ghostty rejected an invalid value` | `patches-ghostty.py`：两处按值结构体改指针 |
| 9 | process-daemon 要求 Rust 1.90 | `io::pipe`/let-chains/`extract_if` 编译失败 | 用 rust 1.100 + 系统 cargo 驱动 |
| 10 | `@parcel/watcher` 无 loong64 预编译 | 构建时找不到 `@parcel/watcher-linux-loong64-glibc` | 本地 `node-gyp rebuild`，构建脚本指向 `build/Release/watcher.node` |
| 11 | `@ff-labs/fff-bun`、iroh、PTY 二进制无 loong64 包 | 构建产物混入 x64 ELF，校验失败 | `#fff` 走 workerd 实现；iroh 置空；PTY 用自建 daemon |
| 12 | `ws` 8.21 的 CJS 命名导出 | 运行时 `Export named 'subprotocol' not found` | 升到 8.22 + 构建脚本改用属性式 re-export |
| 13 | vite 构建 Web UI | bun 无 WebAssembly / node 无 SIMD | 复用官方 release 的 app 归档注入 |
| 14 | 系统 ICU 只有 76 | 启动报 `libicuuc.so.78` 缺失 | 私有 ICU 78 + `LD_LIBRARY_PATH` |
| 15 | 旧 Service Worker | 浏览器还显示 2.2.5 | DevTools → Clear site data（含 Service workers） |

---

## 4. 常见问题

**Q：`snapshot` 返回 503 / 终端面板白屏？**
A：daemon 里的 Ghostty ABI 没修全。确认 `patches-ghostty.py` 两处都打过，并重新 `cargo build --release`（会触发 Ghostty 重编）。

**Q：`/terminal` 报「终端连接失败」？**
A：先看服务端日志里 `snapshot` 的状态码：
- `503` → daemon 问题（见上一条）；
- `403 Invalid persistent PTY connect token request` → 浏览器访问的 Origin 与请求 Host 不一致。请用 `http://127.0.0.1:4096` 打开，不要用 `0.0.0.0`；局域网访问加 `--cors http://<ip>:<port>`。

**Q：构建时 `@opentui/core` 的补丁没生效？**
A：`patches-242.py` 必须在 `bun install` 之后执行（需要 node_modules）。

**Q：能否不编译，只复用你的成品？**
A：可以，见第 1 节；成品目录与本指南产物结构一致。

**Q：升级到 2.5.x 要改什么？**
A：见第 5 节检查清单。

---

## 5. 升级到新版本检查清单

1. 改版本号与源码 tag；看 `package.json` 里 `@opentui/core` 版本，确认它要求的 Zig 最低版本（`packages/native/build.zig.zon`）。
2. 确认 `patches-242.py` 里的每个模式是否还能匹配（尤其 `build.ts` 的 target 列表、ws re-export、`#fff`/`#pty` 映射）。
3. 若 `process-daemon` 的 Ghostty revision 变了，重新下载 checkout 并重跑 `patches-ghostty.py`。
4. Web UI：下载同版本官方 `opencode-linux-x64.tar.gz`，用 `extract-app-archive.py` 重新提取。
5. bun-pty / `@opencode/pty` 等原生依赖：确认版本与架构白名单。
6. 跑 `verify-opencode.sh` 验收。

---

## 6. 本文涉及的文件

| 文件 | 说明 |
| --- | --- |
| `patches-242.py` | 源码补丁（幂等），在 `$OC/src/`（含 `work/`）下运行 |
| `patches-ghostty.py` | Ghostty 的 loongarch64 ABI 补丁 |
| `extract-app-archive.py` | 从官方二进制提取 Web UI 归档 |
| `verify-opencode.sh` | 端到端验收脚本 |

## 7. 运行注意事项

- 浏览器用 `http://127.0.0.1:<port>` 访问；用 `0.0.0.0` 或反代改 Host 会导致 pty 连接 403。
- 首次打开或升级后，务必在 DevTools → Application → Storage 里 **Clear site data**（含 Service workers）。
- 关闭自动更新：`~/.config/opencode/opencode.json` 加 `{"autoupdate": false}`；启动脚本已拦截 `upgrade`。
- 终端面板需要在实验开关里打开（TUI：`ctrl+p` → experiments → TUI tools；或配置 `"experimental": {"client-mcp": true}`）。
- 已知限制：无 iroh（机器间连接）、无桌面版（electron44）。

## 8. 参考

- 上游：<https://github.com/anomalyco/opencode>（tag `v2.4.2`）、<https://github.com/anomalyco/opentui>（`v0.9.9`）
- Ghostty：<https://github.com/ghostty-org/ghostty>（revision `ab0b9da9…`）
- bun-pty：<https://github.com/sursaone/bun-pty>（`v0.4.11`）
- 二进制仓库：<https://mirrors.pku.edu.cn/loongarch-lcpu/archlinux/>
- lcpu 的 loong64 补丁集（2.2.5 参考）：<https://github.com/lcpu-club/loongarch-packages/tree/master/opencode>

---

## 附录 A：4 个配套脚本全文（备份）

| 文件 | 行数 | sha256（前 16 位） |
| --- | --- | --- |
| `patches-242.py` | 229 | `fb5b974f5ff981eb` |
| `patches-ghostty.py` | 85 | `e50f9adbb343479e` |
| `extract-app-archive.py` | 71 | `ebb867da6ce3d1cc` |
| `verify-opencode.sh` | 105 | `c0a7de4b458bee3a` |

### A.1 `patches-242.py`

```python
#!/usr/bin/env python3
"""把 opencode 2.4.2 源码 + 已安装的 @opentui/core 0.9.9 打上 loong64 移植补丁。

在 work/ 目录下执行。可重复运行（幂等）。
"""
import pathlib, re, sys

root = pathlib.Path(__file__).resolve().parent / "work"
if not root.is_dir():
    sys.exit("work/ 不存在")

def sub(path, old, new, count=1):
    p = root / path
    s = p.read_text()
    if new in s and old not in s:
        print(f"skip (already patched): {path}")
        return
    if old not in s:
        sys.exit(f"pattern not found in {path}:\n{old[:200]}")
    s = s.replace(old, new, count)
    p.write_text(s)
    print(f"patched: {path}")

# 1) 放宽 bun 版本检查（loongarchlinux 只有 bun 1.4.3，仓库 pin 1.4.4）
sub("packages/script/src/index.ts",
    "const expectedBunVersionRange = `^${expectedBunVersion}`",
    "// loong64: loongarchlinux ships bun 1.4.3 while the repo pins 1.4.4\n"
    "const expectedBunVersionRange = `>=1.4.3`")

# 2) 让 Bun 的编译产物校验认识 loong64（ELF e_machine = 258）
sub("script/native-arch.ts",
    'const ELF_MACHINES: Record<number, string> = { 62: "x64", 183: "arm64", 3: "x86", 40: "arm" }',
    'const ELF_MACHINES: Record<number, string> = { 62: "x64", 183: "arm64", 3: "x86", 40: "arm", 258: "loong64" }')
sub("script/native-arch.ts",
    'export async function verify(file: string, arch: "x64" | "arm64") {',
    'export async function verify(file: string, arch: "x64" | "arm64" | "loong64") {')

# 3) 构建目标加入 linux-loong64
sub("packages/cli/script/build.ts",
    '  arch: "arm64" | "x64"\n',
    '  arch: "arm64" | "x64" | "loong64"\n')
sub("packages/cli/script/build.ts",
    "}[] = [\n  { os: \"linux\", arch: \"arm64\" },",
    "}[] = [\n  { os: \"linux\", arch: \"loong64\" },\n  { os: \"linux\", arch: \"arm64\" },")

# 3b) parcel watcher 没有 loong64 预编译包，指向本地 node-gyp 编译产物
sub("packages/cli/script/build.ts",
    '  const parcelWatcherPackage = `@parcel/watcher-${item.os}-${item.arch}${item.os === "linux" ? `-${item.abi ?? "glibc"}` : ""}`\n',
    '  const parcelWatcherPackage =\n'
    '    item.arch === "loong64"\n'
    '      ? "@parcel/watcher/build/Release/watcher.node"\n'
    '      : `@parcel/watcher-${item.os}-${item.arch}${item.os === "linux" ? `-${item.abi ?? "glibc"}` : ""}`\n')

# 3c) iroh 没有 loong64 原生包，降级为 undefined
sub("packages/cli/script/build.ts",
    '  const irohPackage =\n    item.os === "darwin" && item.arch === "x64"\n',
    '  const irohPackage =\n    (item.os === "darwin" && item.arch === "x64") || item.arch === "loong64"\n')

# 4) OpenTUI 0.9.9：允许 linux/loong64 目标（有了它才能走 OPENTUI_LIB_PATH）
ot = root / "packages/cli/node_modules/@opentui/core"
old_guard = '(target.arch !== "arm64" && target.arch !== "x64")'
new_guard = '(target.arch !== "arm64" && target.arch !== "x64" && !(target.platform === "linux" && target.arch === "loong64"))'
count = 0
for f in list(ot.glob("chunk-bun-*.js")) + list(ot.glob("chunk-node-*.js")) + [ot / "node-assets.js"]:
    if not f.exists():
        continue
    s = f.read_text()
    if old_guard in s:
        f.write_text(s.replace(old_guard, new_guard))
        print(f"patched opentui: {f.relative_to(root)}")
        count += 1
if count == 0:
    print("WARN: opentui loong64 guard not patched (already done or layout changed)")


# ---------------------------------------------------------------------------
# 以下为 2.4.2 新增的移植点（2026-11-28 实测通过）
# ---------------------------------------------------------------------------

# 5) #fff / #pty 没有 loong64 原生实现，改走 wasm / 本地 stub
import json
core_pkg = root / "packages/core/package.json"
if core_pkg.is_file():
    d = json.loads(core_pkg.read_text())
    fff = d["imports"]["#fff"]
    fff["bun"] = "./src/filesystem/fff.workerd.ts"
    fff["default"] = "./src/filesystem/fff.workerd.ts"
    # PTY: 恢复 bun-pty。librust_pty.so 需先用 rust-pty 源码自建 loong64 版，
    # 并替换 bun-pty 包里 rust-pty/target/release/{librust_pty,librust_pty_musl}.so
    # （见 移植笔记 4.6；若暂时不建，可改回 ./src/pty/pty.loong64.ts 用 stub）
    pty = d["imports"]["#pty"]
    pty["bun"] = "./src/pty/pty.bun.ts"
    pty["default"] = "./src/pty/pty.bun.ts"
    core_pkg.write_text(json.dumps(d, indent=2, ensure_ascii=False) + "\n")
    (root / "packages/core/src/pty/pty.loong64.ts").write_text(
        'import type { Proc } from "./pty.js"\n\n'
        'export type { Disp, Exit, Opts, Proc } from "./pty.js"\n\n'
        "// loong64 没有 librust_pty 构建，bun-pty 会把 x64 的 .so 打进产物。\n"
        "export function spawn(): Proc {\n"
        '  throw new Error("PTY spawning is unsupported on loong64: no librust_pty shared library.")\n'
        "}\n")
    print("patched: packages/core package.json + pty.loong64.ts")

# 6) ws 8.21 没有 subprotocol 的 CJS 命名导出，升级到 8.22 并改成属性式 re-export
for rel in ("packages/cli/package.json", "packages/simulation/package.json"):
    f = root / rel
    if f.is_file():
        s = f.read_text()
        if '"ws": "8.21.0"' in s:
            f.write_text(s.replace('"ws": "8.21.0"', '"ws": "8.22.0"'))
            print(f"patched: {rel} ws -> 8.22.0")

build_ts = root / "packages/cli/script/build.ts"
s = build_ts.read_text()
old_ws = """        'export { createWebSocketStream, extension, Receiver, Sender, subprotocol, WebSocket, WebSocketServer } from "ws"',"""
new_ws = """        // loong64/local port: Bun 无法静态识别 ws 的 CJS 命名导出
        // （subprotocol 挂在 WebSocket 类上），改用默认导出的属性再导出。
        'import ws from "ws"\\n' +
          'export const createWebSocketStream = ws.createWebSocketStream\\n' +
          'export const extension = ws.extension\\n' +
          'export const Receiver = ws.Receiver\\n' +
          'export const Sender = ws.Sender\\n' +
          'export const subprotocol = ws.subprotocol\\n' +
          'export const WebSocket = ws.WebSocket ?? ws\\n' +
          'export const WebSocketServer = ws.WebSocketServer ?? ws.Server\\n',"""
if old_ws in s and new_ws not in s:
    build_ts.write_text(s.replace(old_ws, new_ws))
    print("patched: ws named reexports")

# 8) 持久 PTY（TUI 终端面板）：允许 loong64 目标
#    还需要用 rustc>=1.90 + zig 0.16 + ghostty 源码构建 packages/process-daemon，
#    并修掉 Zig loongarch64 "按值传结构体" 的 ABI 问题（详见 移植笔记 4.7）。
pty_ts = root / "packages/cli/script/opencode-pty.ts"
s = pty_ts.read_text()
old_arch = '  if (target.arch !== "arm64" && target.arch !== "x64") return undefined'
new_arch = '  if (target.arch !== "arm64" && target.arch !== "x64" && target.arch !== "loong64") return undefined'
if old_arch in s:
    pty_ts.write_text(s.replace(old_arch, new_arch))
    print("patched: opencode-pty.ts arch guard")

# 9) process-daemon（opencode-pty daemon）：降低 rust-version，并修 ghostty FFI 的 ABI
#    （Zig loongarch64 后端"按值传结构体"与 C ABI 不一致，必须改成指针）
pd = root / "packages/process-daemon"
cargo_toml = pd / "Cargo.toml"
if cargo_toml.is_file():
    s = cargo_toml.read_text()
    if 'rust-version = "1.90"' in s:
        cargo_toml.write_text(s.replace('rust-version = "1.90"', 'rust-version = "1.85"'))
        print("patched: process-daemon Cargo.toml rust-version -> 1.85")

ffi = pd / "src/ghostty/ffi.rs"
if ffi.is_file():
    s = ffi.read_text()
    a = """        terminal: *mut GhosttyTerminal,
        options: GhosttyTerminalOptions,"""
    b = """        terminal: *mut GhosttyTerminal,
        options: *const GhosttyTerminalOptions,"""
    c = """        terminal: GhosttyTerminal,
        options: GhosttyFormatterTerminalOptions,"""
    d = """        terminal: GhosttyTerminal,
        options: *const GhosttyFormatterTerminalOptions,"""
    changed = False
    if a in s:
        s = s.replace(a, b); changed = True
    if c in s:
        s = s.replace(c, d); changed = True
    if changed:
        ffi.write_text(s)
        print("patched: process-daemon ffi.rs (by-value -> pointer)")

mod = pd / "src/ghostty/mod.rs"
if mod.is_file():
    s = mod.read_text()
    old_t = """        check(unsafe {
            ffi::ghostty_terminal_new(
                ptr::null(),
                &mut raw,
                ffi::GhosttyTerminalOptions {
                    cols: options.cols,
                    rows: options.rows,
                    max_scrollback: options.max_scrollback,
                },
            )
        })?;"""
    new_t = """        let raw_options = ffi::GhosttyTerminalOptions {
            cols: options.cols,
            rows: options.rows,
            max_scrollback: options.max_scrollback,
        };
        check(unsafe { ffi::ghostty_terminal_new(ptr::null(), &mut raw, &raw_options) })?;"""
    old_f = """            ffi::ghostty_formatter_terminal_new(
                ptr::null(),
                &mut raw,
                terminal.raw.as_ptr(),
                options,
            )"""
    new_f = """            ffi::ghostty_formatter_terminal_new(
                ptr::null(),
                &mut raw,
                terminal.raw.as_ptr(),
                &options,
            )"""
    changed = False
    if old_t in s:
        s = s.replace(old_t, new_t); changed = True
    if old_f in s:
        s = s.replace(old_f, new_f); changed = True
    if changed:
        mod.write_text(s)
        print("patched: process-daemon mod.rs (pass options by reference)")

# 10) 内嵌 Web UI：loong64 上 vite 依赖 wasm SIMD / 原生 rolldown（不可用），
#     改为用 OPENCODE_APP_ARCHIVE_FILE 注入官方 release 的平台无关 app 归档。
build_ts = root / "packages/cli/script/build.ts"
s = build_ts.read_text()
old_archive = 'await Bun.write(appArchive, await buildAppArchive(Script.channel, Script.version, { skipBuild: skipWebUi }))'
new_archive = """// loong64/local port: the web UI build needs wasm SIMD / native rolldown, neither is
// available on loong64. Reuse the official release's platform-independent app archive.
const externalAppArchive = process.env.OPENCODE_APP_ARCHIVE_FILE
if (externalAppArchive) {
  await Bun.write(appArchive, Buffer.from(await Bun.file(externalAppArchive).arrayBuffer()))
} else {
  await Bun.write(appArchive, await buildAppArchive(Script.channel, Script.version, { skipBuild: skipWebUi }))
}"""
if old_archive in s and "OPENCODE_APP_ARCHIVE_FILE" not in s:
    build_ts.write_text(s.replace(old_archive, new_archive))
    print("patched: embedded web UI archive injection")

print("done")
```

### A.2 `patches-ghostty.py`

```python
#!/usr/bin/env python3
"""修 Ghostty（固定 revision）在 loongarch64 上的 ABI 问题。

背景：Zig 0.16 的 loongarch64 后端对"按值传递结构体"的 ABI 与 C 不一致，
导致导出函数读到错误字段并返回 GHOSTTY_INVALID_VALUE。把两个入口改成指针传参。

用法：
    python3 patches-ghostty.py <ghostty 源码目录>

幂等：重复执行不会重复修改。
"""
import pathlib
import sys


def patch(path: pathlib.Path, old: str, new: str, label: str) -> bool:
    s = path.read_text()
    if new in s:
        print(f"skip (already patched): {label}")
        return False
    if old not in s:
        sys.exit(f"pattern not found in {path}:\n{old[:200]}")
    path.write_text(s.replace(old, new, 1))
    print(f"patched: {label}")
    return True


def main() -> None:
    if len(sys.argv) != 2:
        sys.exit(__doc__)
    root = pathlib.Path(sys.argv[1]).resolve()
    if not (root / "src/terminal/c/terminal.zig").is_file():
        sys.exit(f"不像 ghostty 源码目录：{root}")

    # 1) ghostty_terminal_new：options 按值 -> 指针
    patch(
        root / "src/terminal/c/terminal.zig",
        """pub fn new(
    alloc_: ?*const CAllocator,
    result: *Terminal,
    opts: Options,
) callconv(lib.calling_conv) Result {
    result.* = new_(alloc_, opts) catch |err| {""",
        """pub fn new(
    alloc_: ?*const CAllocator,
    result: *Terminal,
    opts: *const Options,
) callconv(lib.calling_conv) Result {
    result.* = new_(alloc_, opts.*) catch |err| {""",
        "terminal.zig: ghostty_terminal_new(opts: *const Options)",
    )

    # 2) ghostty_formatter_terminal_new：opts 按值 -> 指针
    patch(
        root / "src/terminal/c/formatter.zig",
        """pub fn terminal_new(
    alloc_: ?*const CAllocator,
    result: *Formatter,
    terminal_: terminal_c.Terminal,
    opts: TerminalOptions,
) callconv(lib.calling_conv) Result {
    result.* = terminal_new_(
        alloc_,
        terminal_,
        opts,
    ) catch |err| {""",
        """pub fn terminal_new(
    alloc_: ?*const CAllocator,
    result: *Formatter,
    terminal_: terminal_c.Terminal,
    opts: *const TerminalOptions,
) callconv(lib.calling_conv) Result {
    result.* = terminal_new_(
        alloc_,
        terminal_,
        opts.*,
    ) catch |err| {""",
        "formatter.zig: ghostty_formatter_terminal_new(opts: *const TerminalOptions)",
    )

    print("done")


if __name__ == "__main__":
    main()
```

### A.3 `extract-app-archive.py`

```python
#!/usr/bin/env python3
"""从 opencode 官方 release 二进制里提取内嵌的 Web UI 归档。

Web UI（AppArchive）是平台无关的：`u32le 索引长度 + JSON 索引 + brotli 资源体`。
官方二进制把它原样嵌在可执行文件里，所以可以直接挖出来给 loong64 构建复用。

用法：
    python3 extract-app-archive.py <opencode 二进制> <输出.bin>

例：
    python3 extract-app-archive.py opencode ./app-archive-2.4.2.bin
"""
import json
import re
import struct
import sys

MAGIC = re.compile(rb'\{"[^"\\]{1,160}":\[\d+,\d+\]')


def carve(data: bytes):
    best = None
    for m in MAGIC.finditer(data):
        p = m.start()
        if p < 4:
            continue
        idx_len = struct.unpack_from("<I", data, p - 4)[0]
        if idx_len < 1000 or idx_len > 4_000_000 or p + idx_len > len(data):
            continue
        try:
            index = json.loads(data[p : p + idx_len].decode())
        except Exception:
            continue
        if not isinstance(index, dict) or len(index) < 50:
            continue
        if "index.html" not in index:
            continue
        ok = all(
            isinstance(v, list)
            and len(v) == 2
            and all(isinstance(x, int) for x in v)
            for v in index.values()
        )
        if not ok:
            continue
        body = max(off + size for off, size in index.values())
        if 4 + idx_len + body > len(data) - p:
            continue
        if best is None or len(index) > best[3]:
            best = (p, idx_len, body, len(index))
    return best


def main() -> None:
    if len(sys.argv) != 3:
        sys.exit(__doc__)
    src, dst = sys.argv[1], sys.argv[2]
    data = open(src, "rb").read()
    found = carve(data)
    if not found:
        sys.exit("没有在二进制里找到 app 归档（可能构建时 --skip-web-ui）")
    p, idx_len, body, entries = found
    start = p - 4
    total = 4 + idx_len + body
    archive = data[start : start + total]
    open(dst, "wb").write(archive)
    print(f"offset={start} entries={entries} size={total/1e6:.2f}MB -> {dst}")


if __name__ == "__main__":
    main()
```

### A.4 `verify-opencode.sh`

```bash
#!/usr/bin/env bash
# opencode 2.4.2（loong64）端到端验证脚本
#
# 用法：
#   ./verify-opencode.sh [opencode 启动器路径]
#   ./verify-opencode.sh ./opencode-portable-2.4.2/opencode
#
# 默认参数为当前目录下的 ./opencode。
# 会做：
#   1) --version 是否为 2.4.2
#   2) 起一个临时 serve（独立 HOME/XDG，不污染你的配置）
#   3) 建会话 -> 建终端（执行命令并写入标记文件）-> 调 snapshot 读取屏幕
#   4) 校验标记文件内容、stty 尺寸、snapshot 文本
#   5) 退出前清理临时目录与该实例的 daemon
#
# 环境变量：
#   PORT=4287            临时端口
#   EXPECT_VERSION=2.4.2 期望版本
set -euo pipefail

OC=${1:-./opencode}
PORT=${PORT:-4287}
EXPECT_VERSION=${EXPECT_VERSION:-2.4.2}

say() { printf '\033[1;32m[verify]\033[0m %s\n' "$*"; }
fail() { printf '\033[1;31m[FAIL]\033[0m %s\n' "$*" >&2; exit 1; }

[ -x "$OC" ] || fail "找不到可执行文件：$OC"

# 先建独立 HOME/XDG，再做版本检查：避免污染用户日志，也避免只读 HOME 下写日志失败
TMP=$(mktemp -d "$PWD/.verify.XXXXXX")
export HOME="$TMP/home"
export XDG_DATA_HOME="$TMP/data" XDG_CONFIG_HOME="$TMP/config"
export XDG_CACHE_HOME="$TMP/cache" XDG_STATE_HOME="$TMP/state"
export OPENCODE_SERVER_PASSWORD="verify-$RANDOM"
mkdir -p "$HOME"

say "1/5 版本检查"
VERSION=$("$OC" --version 2>/dev/null | tail -1)
[ "$VERSION" = "opencode v$EXPECT_VERSION" ] || fail "版本不符：$VERSION（期望 opencode v$EXPECT_VERSION）"
say "    $VERSION"

SERVE_PID=""
cleanup() {
  [ -n "$SERVE_PID" ] && kill "$SERVE_PID" 2>/dev/null || true
  pkill -f "opencode-pty.*$(basename "$TMP")" 2>/dev/null || true
  rm -rf "$TMP"
}
trap cleanup EXIT

say "2/5 启动临时 serve（127.0.0.1:$PORT）"
"$OC" serve --hostname 127.0.0.1 --port "$PORT" >"$TMP/serve.log" 2>&1 &
SERVE_PID=$!
AUTH="opencode:$OPENCODE_SERVER_PASSWORD"
for _ in $(seq 1 40); do
  if curl -sf -o /dev/null -u "$AUTH" "http://127.0.0.1:$PORT/api/info"; then break; fi
  kill -0 "$SERVE_PID" 2>/dev/null || { tail -5 "$TMP/serve.log" >&2; fail "serve 启动失败"; }
  sleep 0.5
done
curl -sf -o /dev/null -u "$AUTH" "http://127.0.0.1:$PORT/api/info" || fail "serve 无响应"
say "    serve ok"

say "3/5 创建会话与终端"
SID=$(curl -sf -u "$AUTH" -H 'content-type: application/json' \
  -d '{"title":"verify"}' "http://127.0.0.1:$PORT/api/session" |
  python3 -c 'import sys,json;print(json.load(sys.stdin)["data"]["id"])') || fail "建会话失败"
MARKER="$TMP/marker.txt"
BODY=$(MARKER="$MARKER" python3 - <<'PY'
import json, os
print(json.dumps({
    "args": ["-lc", f"echo VERIFY-OK; echo VERIFY-OK > '{os.environ['MARKER']}'; stty size >> '{os.environ['MARKER']}'; sleep 30"],
    "title": "verify",
    "env": {},
    "size": {"cols": 100, "rows": 30},
}))
PY
)
RESP=$(curl -sf -u "$AUTH" -H 'content-type: application/json' -d "$BODY" \
  "http://127.0.0.1:$PORT/api/experimental/session/$SID/terminal") || fail "建终端失败（503 通常表示 daemon 不可用）"
PTY_ID=$(printf '%s' "$RESP" | python3 -c 'import sys,json;print(json.load(sys.stdin)["data"]["id"])') || fail "返回里没有 pty id"
say "    session=$SID pty=$PTY_ID"

say "4/5 校验命令执行与尺寸"
for _ in $(seq 1 20); do [ -s "$MARKER" ] && break; sleep 0.2; done
[ -s "$MARKER" ] || fail "终端内命令没有执行（marker 未生成）"
MARKER_TEXT=$(tr '\n' '|' <"$MARKER")
[ "$MARKER_TEXT" = "VERIFY-OK|30 100|" ] || fail "marker 内容不符：$MARKER_TEXT"
say "    $MARKER_TEXT"

say "5/5 校验 snapshot（终端渲染数据）"
SNAP=$(curl -sf -u "$AUTH" "http://127.0.0.1:$PORT/api/experimental/persistent-pty/$PTY_ID/snapshot") ||
  fail "snapshot 失败（返回 503 时通常是 daemon 的 ghostty ABI 没修）"
SNAP="$SNAP" python3 - <<'PY' || exit 1
import os, sys, json
d = json.loads(os.environ["SNAP"]).get("data") or {}
text = d.get("text") or ""
size = (d.get("info") or {}).get("size") or {}
if "VERIFY-OK" not in text:
    sys.exit(f"snapshot 文本里没有 VERIFY-OK：{text!r}")
if size.get("cols") != 100 or size.get("rows") != 30:
    sys.exit(f"snapshot 尺寸不对：{size}")
print(f"    snapshot text={text.strip()!r} size={size}")
PY

say "全部通过 ✅"
```

