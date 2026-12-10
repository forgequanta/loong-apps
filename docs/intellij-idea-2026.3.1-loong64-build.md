# IntelliJ IDEA 2026.3.1（loong64）移植与 deb 打包完整指南

> 目标：在 **Loongnix GNU/Linux 25 / loongarch64**（`dpkg` 架构 `loong64`）上，把 **IntelliJ IDEA 2026.3.1** 完整运行起来，并打包成可安装的 `.deb`。
>
> 本文以 **IntelliJ IDEA 2026.3.1** 为基线，最终产物已在 Loongnix 25 上实际启动成功。
>
> 按本文从零操作，最终可以得到：
>
> ```text
> build/target/ideaIU-2026.3.1+0-loong64.deb
> ```
>
> 本文配套文件：
>
> - `scripts/idea-2026.3.1/loongarch64-2026.3.1.patch`
>   - 对 `JetBrains-IDE-Multiarch` 的全部修改
> - `scripts/idea-2026.3.1/natives-linux-loongarch64.zip`
>   - 已经构建好的 LoongArch64 原生库
>   - 不想自己编译 native 时，直接使用这个 zip
> - `scripts/idea-2026.3.1/libwebp_java_wrap.c`
>   - WebP JNI 包装源码，供需要从源码重建时使用
> - `scripts/idea-2026.3.1/prepare-jdk25u.sh`
>   - 下载 lsyes/jdk25u 的优化版 JDK 25，并转换成 IDE 构建所需的 tar.gz
>   - 也可以 `--install` 升级系统里的 Zero 版 JDK 25
>
> 如果只想安装，不打算构建，直接使用最终 Release 中的 `.deb` 即可。

---

## 0. 结论与版本矩阵

| 项目 | 值 |
| --- | --- |
| IDE | IntelliJ IDEA `2026.3.1` |
| 上游构建号 | `263.8311.190` |
| 上游 aarch64 基础包 | `idea-2026.3.1-aarch64.tar.gz` |
| 基础包大小 | `1,758,141,237` 字节（约 1.64 GiB） |
| 移植项目 | `Glavo/JetBrains-IDE-Multiarch` |
| 基线提交 | `b71ca08f1cca08f4250028d16606b5bcf388f19e` |
| 目标架构 | `loongarch64` / `dpkg` 架构 `loong64` |
| 构建用 JDK | OpenJDK 21（Loongnix 自带，运行 Gradle） |
| 打包内置 JDK | OpenJDK 25 `25.0.5+7-3-Debian`（lsyes/jdk25u，Hotspot Server VM） |
| Gradle | `9.2.1` |
| Zig（仅重建 ghostty 时需要） | `0.17.1` |
| 最终 deb | `ideaIU-2026.3.1+0-loong64.deb` |
| 最终 deb 大小 | `1,742,801,702` 字节（约 1.62 GiB） |
| 最终 deb SHA256 | `92ab00ccfacd7e09bbec7d5b54725282dda263deed9e2e3a1650a81b3fb8fd9c` |

> 上面的 SHA256 是本次实际构建结果（使用 lsyes/jdk25u 的 JDK 25）。重新构建时，因为 tar 时间戳不同，SHA256 会变化，大小基本一致。

## 直接下载

如果不想自己构建，直接下载已发布的 deb：

- Release 页面：

  <https://github.com/forgequanta/JetBrains-IDE-Multiarch/releases/tag/idea%2F2026.3.1%2B0>

- deb 直链：

  <https://github.com/forgequanta/JetBrains-IDE-Multiarch/releases/download/idea%2F2026.3.1%2B0/ideaIU-2026.3.1%2B0-loong64.deb>

下载后校验：

```bash
sha256sum ideaIU-2026.3.1+0-loong64.deb
```

期望：

```text
92ab00ccfacd7e09bbec7d5b54725282dda263deed9e2e3a1650a81b3fb8fd9c
```

安装：

```bash
sudo dpkg -i ideaIU-2026.3.1+0-loong64.deb
```

安装后：

```text
安装目录：/usr/share/jetbrains-multiarch/intellij-idea-ultimate
启动命令：/usr/bin/idea
桌面菜单：IntelliJ IDEA Ultimate
```

---

## 1. 先理解几个关键背景

### 1.1 2025.3 之后 IDEA 已经合并为统一发行包

从 IntelliJ IDEA 2025.3 开始，JetBrains 不再单独发布 Community Edition 安装包，而是发布统一包：

```text
idea-2025.3-aarch64.tar.gz
idea-2026.3.1-aarch64.tar.gz
```

产品代码是 `IU`，但统一包同时包含 Community/Ultimate 的能力。

因此：

- 最新版 IDEA 使用 `IU` 构建
- 最后一个独立 Community Edition 是 `2025.2.6.5`

本文构建的是最新的统一包 `2026.3.1`。

### 1.2 2026.3.1 需要 JDK 25

官方 2026.3.1 自带的 JBR 是：

```text
JAVA_VERSION="25.0.5.1"
```

LoongArch 上不能用 x86/ARM 的 JBR，必须换成 LoongArch 的 JDK 25。

注意：**Loongnix 自带的 `openjdk-25` 是 Zero 解释器构建**，`java -version` 会显示：

```text
OpenJDK 64-Bit Zero VM (build 25-ea+32-Loongnix-1b2, interpreted mode, sharing)
```

Zero 没有 JIT，IDEA 启动、索引、补全都会非常慢。因此本文改用 [lsyes/jdk25u](https://github.com/lsyes/jdk25u) 的优化构建：

| 项目 | 值 |
| --- | --- |
| Release | `25.0.5+7-ls` |
| 版本 | `25.0.5+7-3-Debian` |
| VM | `OpenJDK 64-Bit Server VM`（Hotspot JIT） |
| Release 页面 | <https://github.com/lsyes/jdk25u/releases/tag/25.0.5%2B7-ls> |

该 Release 只提供 `.deb`，不是 IDE 构建需要的 `.tar.gz`。第 3.4 节的脚本会把它们转换成 `JetBrains-IDE-Multiarch` 所需的归档。

### 1.3 2026.3 的原生库目录结构变了

2025.x 的原生库位置：

```text
lib/pty4j/linux/<arch>/libpty.so
lib/native/linux-<arch>/libsqliteij.so
lib/jna/<arch>/libjnidispatch.so
```

2026.3 变成了插件布局：

```text
plugins/pty4j-plugin/lib/pty4j/linux/<arch>/libpty.so
plugins/platform-vcs-plugin/lib/native/linux-<arch>/libsqliteij.so
plugins/jna-plugin/lib/jna/<arch>/libjnidispatch.so
plugins/webp/lib/libwebp/linux/<arch>/libwebp_jni.so
plugins/terminal/libghostty-vt/linux-<arch>/libghostty-vt.so
plugins/profiler-asyncOne-plugin/lib/async-profiler/<arch>/libasyncProfiler.so
```

配套 patch 已经处理了这些路径。

### 1.4 Station 与 MultiRoutingFileSystem 的冲突

2026.3 默认开启：

```text
-Djava.nio.file.spi.DefaultFileSystemProvider=com.intellij.platform.core.nio.fs.MultiRoutingFileSystemProvider
```

龙芯版使用的是普通 OpenJDK，而不是 JetBrains Runtime。这个自定义文件系统会让 JDK 的 Unix domain socket 失效，Station 启动时报：

```text
java.lang.IllegalArgumentException
at java.net.UnixDomainSocketAddress.of(...)
```

因此 LoongArch/RISC-V 构建会移除这个参数。

代价：EEL/MRFS 远程文件系统功能在龙芯上不可用；本地开发不受影响。

---

## 2. 环境准备

### 2.1 检查系统

```bash
uname -m
dpkg --print-architecture
cat /etc/os-release
```

期望：

```text
loongarch64
loong64
Loongnix GNU/Linux 25
```

### 2.2 安装基础工具

```bash
sudo apt update
sudo apt install -y \
  git curl unzip zip xz-utils \
  openjdk-21-jdk \
  gcc g++ make \
  cargo \
  cmake ninja-build clang pkg-config \
  libwebp-dev libpng-dev libjpeg-dev zlib1g-dev \
  dpkg-dev desktop-file-utils \
  xvfb xdotool
```

检查：

```bash
java -version
gcc --version
cargo --version
dpkg-deb --version | head -1
```

> 构建 Gradle 本身只需要 OpenJDK 21。
> 最终打包内置的是 lsyes/jdk25u 的 JDK 25，由 `prepare-jdk25u.sh` 下载 `.deb` 并转换成 `.tar.gz`（见第 3.4 节），不需要手工安装到系统。
>
> 如果系统自带的 JDK 25 也是 Zero 版，请一并升级，见第 3.5 节。

### 2.3 Gradle Wrapper 下载超时处理

项目使用 Gradle `9.2.1`。如果直接运行 `./gradlew` 时报：

```text
Downloading ... failed: timeout (10000ms)
```

有两种处理方式。

**方式 A：增大 wrapper 超时**

编辑：

```text
gradle/wrapper/gradle-wrapper.properties
```

把：

```properties
networkTimeout=10000
```

改成：

```properties
networkTimeout=120000
```

**方式 B：手工下载 Gradle**

```bash
cd /tmp
curl -fL -o gradle-9.2.1-bin.zip \
  https://services.gradle.org/distributions/gradle-9.2.1-bin.zip

D=~/.gradle/wrapper/dists/gradle-9.2.1-bin/2t0n5ozlw9xmuyvbp7dnzaxug
mkdir -p "$D"
cp gradle-9.2.1-bin.zip "$D"/
cd "$D"
unzip -q gradle-9.2.1-bin.zip
touch gradle-9.2.1-bin.zip.ok
```

然后：

```bash
cd /path/to/JetBrains-IDE-Multiarch
./gradlew --version
```

### 2.4 Zig（只有重建 ghostty-vt 时需要）

使用官方 LoongArch64 构建：

```bash
cd /tmp
curl -LO https://ziglang.org/download/0.17.1/zig-loongarch64-linux-0.17.1.tar.xz

sha256sum zig-loongarch64-linux-0.17.1.tar.xz
# cc698ceda768c2bd94eb15dfa53496da94bc432f20ac713b60798b9f319cc228

sudo mkdir -p /opt/zig
sudo tar -xJf zig-loongarch64-linux-0.17.1.tar.xz -C /opt/zig --strip-components=1
sudo ln -sf /opt/zig/zig /usr/local/bin/zig

zig version
# 0.17.1
```

如果直接使用配套的 `natives-linux-loongarch64.zip`，可以跳过 Zig 安装。

---

## 3. 获取源码并应用 patch

### 3.1 克隆项目

```bash
mkdir -p ~/workspace
cd ~/workspace
git clone https://github.com/Glavo/JetBrains-IDE-Multiarch.git
cd JetBrains-IDE-Multiarch
git checkout b71ca08f1cca08f4250028d16606b5bcf388f19e
```

### 3.2 应用 LoongArch64 patch

```bash
git apply /path/to/loong-apps/scripts/idea-2026.3.1/loongarch64-2026.3.1.patch
```

patch SHA256：

```text
7d763efb647ff6911eb1f63a1794369c6129b9a4d6f14e0f1fdbea3f6d962297
```

如果上游上下文有变化：

```bash
git apply --3way /path/to/loongarch64-2026.3.1.patch
```

检查 patch 是否完整：

```bash
git diff --stat
```

应该能看到这些文件被修改：

```text
README.md
build.gradle.kts
buildSrc/build.gradle.kts
buildSrc/src/main/java/org/glavo/build/Product.java
buildSrc/src/main/java/org/glavo/build/tasks/CreateDeb.java
buildSrc/src/main/java/org/glavo/build/transformer/FileTransformer.java
buildSrc/src/main/java/org/glavo/build/transformer/IDETransformer.java
buildSrc/src/main/java/org/glavo/build/util/OpenHelper.java
buildSrc/src/main/java/org/glavo/build/util/Utils.java
config/jdk.properties
config/product.properties
template/README.md.template
```

### 3.3 放入预构建原生库

```bash
mkdir -p resources
cp /path/to/loong-apps/scripts/idea-2026.3.1/natives-linux-loongarch64.zip \
   resources/natives-linux-loongarch64.zip
```

检查内容：

```bash
unzip -l resources/natives-linux-loongarch64.zip
```

应包含：

```text
fsnotifier
restarter
xplat-launcher
libpty.so
libsqliteij.so
libwebp_jni.so
libasyncProfiler.so
jattach
libghostty-vt.so
```

zip 的 SHA256：

```text
cadaceec3e0ec5f79abb3dc5c8c21e9d67498841c22bd9f44ee081f872b0c009
```

> 如果这个 zip 已存在，Gradle 的 `fetchNatives-loongarch64` 会使用本地文件，不会重新下载旧版 native。

### 3.4 准备 JDK 25（lsyes/jdk25u）

**不要**使用 Loongnix FTP 上的 Zero 版 JDK 25。在 `JetBrains-IDE-Multiarch` 目录中运行：

```bash
cd ~/workspace/JetBrains-IDE-Multiarch
/path/to/loong-apps/scripts/idea-2026.3.1/prepare-jdk25u.sh
```

脚本会：

1. 从 `lsyes/jdk25u` 的 `25.0.5+7-ls` Release 下载 4 个 `.deb`（约 360 MB），并校验 SHA256；
2. 用 `dpkg-deb -x` 解包；
3. 删除 `jmods/`、`include/`、`man/`、`demo/`、`lib/src.zip`；
4. 把 Debian 指向 `/etc` 和系统证书的符号链接替换成真实文件，保证归档自包含；
5. 生成 IDE 构建使用的归档：

```text
build/download/jdk/openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz
```

脚本输出示例：

```text
openjdk version "25.0.5" 2026-10-20
OpenJDK Runtime Environment (build 25.0.5+7-3-Debian)
OpenJDK 64-Bit Server VM (build 25.0.5+7-3-Debian, mixed mode, sharing)
```

> 如果之前用 Zero 版构建过，请先删除旧的 `build/download/jdk/loongson25...tar.gz`，避免混淆。
>
> 需要重新生成时加 `--force`。

### 3.5 升级系统 JDK 25（可选）

如果系统 `/usr/lib/jvm/java-25-openjdk-loong64` 仍是 Zero 版（Loongnix 25 默认如此），可以直接用同一个脚本升级；`dpkg -i` 会覆盖旧的 `openjdk-25-*` 包，只影响 JDK 25，不会动默认的 JDK 21：

```bash
sudo /path/to/loong-apps/scripts/idea-2026.3.1/prepare-jdk25u.sh --install
```

验证：

```bash
/usr/lib/jvm/java-25-openjdk-loong64/bin/java -version
```

期望包含：

```text
OpenJDK 64-Bit Server VM (build 25.0.5+7-3-Debian, mixed mode, sharing)
```

升级后旧的 Zero 版 `lib/zero/libjvm.so` 及其配置会被 dpkg 删除/替换，无需手工清理。

---

## 4. 检查关键配置

### 4.1 `config/product.properties`

patch 修改后应包含：

```properties
default.version=2025.2
default.version.additional=0
default.baseArch=aarch64

# Since 2025.3 IntelliJ IDEA is distributed as a single unified package (product code IU).
# 2025.2.6.5 is the latest standalone Community Edition build.
ic.version=2025.2.6.5
iu.version=2026.3.1

pc.version=2025.2.0.1
py.version=2025.2.0.1
```

构建 `IU` 时使用：

```text
idea-2026.3.1-aarch64.tar.gz
```

### 4.2 `config/jdk.properties`

patch 修改后，LoongArch64 使用本地归档，不再从 Loongnix FTP 下载 Zero 版 JDK：

```properties
# The Loongnix FTP JDK 25 is a Zero (interpreter-only) build and is very slow.
# Prepare an optimized JDK 25 from lsyes/jdk25u instead:
#   scripts/idea-2026.3.1/prepare-jdk25u.sh
jdk.linux.loongarch64.archive=build/download/jdk/openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz
```

该文件由第 3.4 节的 `prepare-jdk25u.sh` 生成。`build.gradle.kts` 会优先使用 `.archive`；如果 `.archive` 不存在会直接报错并提示运行脚本。

也可以手工指定其他归档：

```bash
./gradlew createDebIU-loong64 \
  -Pjdk.linux.loongarch64.archive=/path/to/openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz
```

`.url` 方式仍然保留，适合使用外网可访问的 `.tar.gz`/`.zip`：

```bash
./gradlew createDebIU-loong64 \
  -Pjdk.linux.loongarch64.url=https://example.com/jdk25.tar.gz
```

### 4.3 下载地址命名

2025.3 以后 IDEA 下载文件名从：

```text
ideaIC-2025.2-aarch64.tar.gz
```

变成：

```text
idea-2026.3.1-aarch64.tar.gz
```

patch 中的 `Product.getDownloadLink()` 已处理这个变化。

---

## 5. 构建

### 5.1 设置构建 JDK

```bash
export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-loong64
export PATH="$JAVA_HOME/bin:$PATH"

java -version
```

### 5.2 一键构建 deb

```bash
cd ~/workspace/JetBrains-IDE-Multiarch
./gradlew createDebIU-loong64
```

第一次构建会：

1. 下载官方 `idea-2026.3.1-aarch64.tar.gz`（约 1.7 GB）
2. 使用第 3.4 节生成的 `openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz`（约 85 MB，不再下载 Zero 版 JDK）
3. 转换 IDE 原生库和配置文件
4. 用系统 `tar` 生成 `data.tar`
5. 用系统 `gzip -6` 压缩
6. 生成 deb

产物：

```text
build/target/ideaIU-2026.3.1+0-loongarch64.tar.gz
build/target/ideaIU-2026.3.1+0-loong64.deb
```

### 5.3 只构建 tar.gz

```bash
./gradlew transformIU-loongarch64
```

产物：

```text
build/target/ideaIU-2026.3.1+0-loongarch64.tar.gz
```

### 5.4 构建参数说明

| 参数/任务 | 作用 |
| --- | --- |
| `IU` | 构建统一版 IntelliJ IDEA |
| `loongarch64` | 目标架构名 |
| `loong64` | Debian 包架构名 |
| `transformIU-loongarch64` | 生成 LoongArch tar.gz |
| `createDebIU-loong64` | 生成 Debian/Deepin/Loongnix 用 deb |
| `createDebIU-loongarch64` | 生成 AOSC OS 用 deb，本文不需要 |

### 5.5 构建时不要占用 `/tmp`

项目会把中间文件放在：

```text
build/tmp/createDebIU-loong64/
```

不要在 `/tmp` 解压 IDE。`/tmp` 通常是 tmpfs，容量小，容易出现：

```text
设备上没有空间
```

如果确实需要清理：

```bash
rm -rf build/tmp/createDebIU-loong64
rm -rf build/test-ide
```

---

## 6. 检查 deb

### 6.1 元数据

```bash
dpkg-deb --info build/target/ideaIU-2026.3.1+0-loong64.deb
```

应看到：

```text
Package: intellij-idea-ultimate
Version: 2026.3.1+0
Architecture: loong64
```

### 6.2 文件内容

```bash
dpkg-deb --contents build/target/ideaIU-2026.3.1+0-loong64.deb | head
```

确认关键文件：

```bash
dpkg-deb --contents build/target/ideaIU-2026.3.1+0-loong64.deb | grep -E \
  'bin/idea$|jbr/bin/java$|loongarch64/libwebp_jni.so|loongarch64/libasyncProfiler.so|linux-loongarch64/libghostty-vt.so'
```

确认已经删除不必要的大文件：

```bash
dpkg-deb --contents build/target/ideaIU-2026.3.1+0-loong64.deb | grep -E '/jmods/|/lib/src\.zip$'
```

应该没有输出。

### 6.3 安装

```bash
sudo dpkg -i build/target/ideaIU-2026.3.1+0-loong64.deb
```

或者：

```bash
sudo apt install ./build/target/ideaIU-2026.3.1+0-loong64.deb
```

启动：

```bash
idea
```

---

## 7. 启动验收

### 7.1 正常桌面启动

```bash
idea
```

首次启动会创建配置目录，正常情况应看到 IDEA 窗口。

### 7.2 使用 Xvfb 做无干扰启动检查

在远程/脚本环境中，不要直接占用当前桌面，使用 Xvfb：

```bash
Xvfb :99 -screen 0 1280x900x24 -extension GLX -nolisten tcp -ac &
```

> 必须加 `-extension GLX`。龙芯的 `loonggpu` 驱动会让 Xvfb 在初始化 GLX 时崩溃。

启动 IDE：

```bash
D=/usr/share/jetbrains-multiarch/intellij-idea-ultimate

rm -rf /tmp/idea-test
mkdir -p /tmp/idea-test/config /tmp/idea-test/system /tmp/idea-test/log

cat > /tmp/idea-test.vmoptions <<'EOF'
-Didea.config.path=/tmp/idea-test/config
-Didea.system.path=/tmp/idea-test/system
-Didea.log.path=/tmp/idea-test/log
-Didea.first.run=false
EOF

DISPLAY=:99 IDEA_VM_OPTIONS=/tmp/idea-test.vmoptions \
  timeout 40 "$D/bin/idea" > /tmp/idea-test.out 2>&1 || true
```

检查日志：

```bash
grep -E 'IDE STARTED|JRE:|IDE SHUTDOWN' /tmp/idea-test/log/idea.log
```

期望：

```text
IDE STARTED
JRE: 25.0.5+7-3-Debian, loongarch64 (Debian)
```

如果只看到正常的超时退出，没有崩溃，说明启动成功。

再确认内置 JDK 不是 Zero 解释器：

```bash
D=/usr/share/jetbrains-multiarch/intellij-idea-ultimate

"$D/jbr/bin/java" -version
```

期望看到 `OpenJDK 64-Bit Server VM`，而不是 `OpenJDK 64-Bit Zero VM`。

### 7.3 Station 检查

```bash
grep -n 'UnixDomainSocket\|Station version' /tmp/idea-test/log/idea.log
```

应该没有输出。

### 7.4 原生库检查

```bash
D=/usr/share/jetbrains-multiarch/intellij-idea-ultimate

file "$D/plugins/webp/lib/libwebp/linux/loongarch64/libwebp_jni.so"
file "$D/plugins/profiler-asyncOne-plugin/lib/async-profiler/loongarch64/libasyncProfiler.so"
file "$D/plugins/profiler-asyncOne-plugin/lib/async-profiler/loongarch64/jattach"
file "$D/plugins/terminal/libghostty-vt/linux-loongarch64/libghostty-vt.so"
```

都应该是：

```text
ELF 64-bit ... LoongArch ...
```

`jattach` 检查：

```bash
"$D/plugins/profiler-asyncOne-plugin/lib/async-profiler/loongarch64/jattach"
```

应输出：

```text
jattach 2.2 built on ...
```

### 7.5 Async Profiler 验证

启动一个测试 JVM：

```bash
cat > /tmp/LoopApp.java <<'EOF'
public class LoopApp {
  public static void main(String[] args) throws Exception {
    long x = 0;
    while (true) { x++; Thread.sleep(5); }
  }
}
EOF

D=/usr/share/jetbrains-multiarch/intellij-idea-ultimate

"$D/jbr/bin/javac" /tmp/LoopApp.java
"$D/jbr/bin/java" -cp /tmp LoopApp &
APP_PID=$!
```

加载 agent：

```bash
D=/usr/share/jetbrains-multiarch/intellij-idea-ultimate

"$D/plugins/profiler-asyncOne-plugin/lib/async-profiler/loongarch64/jattach" \
  "$APP_PID" load \
  "$D/plugins/profiler-asyncOne-plugin/lib/async-profiler/loongarch64/libasyncProfiler.so" true
```

期望：

```text
Connected to remote JVM
JVM response code = 0
return code: 0
```

---

## 8. patch 做了什么

### 8.1 IDE 下载命名

`Product.java` 增加 2025.3+ 的新命名规则：

```text
idea-2026.3.1-aarch64.tar.gz
```

同时保留旧版本：

```text
ideaIC-2025.2-aarch64.tar.gz
```

### 8.2 2026.3 插件目录适配

`IDETransformer` 同时支持新旧路径：

- pty4j
- sqlite
- JNA
- WebP
- ghostty-vt
- async-profiler

### 8.3 可选转换器

新增 `FileTransformer.Optional`，用于兼容不同 IDEA 版本中存在/不存在的文件。

### 8.4 Station 修复

对 LoongArch/RISC-V：

- 从 `product-info.json` 的 JVM 参数中移除 `DefaultFileSystemProvider`
- 从 `bin/idea64.vmoptions` 移除
- 从 `bin/jetbrains_client64.vmoptions` 移除

### 8.5 WebP

增加：

```text
plugins/webp/lib/libwebp/linux/loongarch64/libwebp_jni.so
```

并加入：

```text
-Dij.webp.test.lib.location=$IDE_HOME/plugins/webp/lib/libwebp/linux/loongarch64
```

### 8.6 Terminal / ghostty-vt

增加：

```text
plugins/terminal/libghostty-vt/linux-loongarch64/libghostty-vt.so
```

patch 还修改了终端定位器：

```text
com/intellij/terminal/emulator/impl/ghostty/bindings/LibGhosttyVtLocator
```

让它返回：

```text
linux-loongarch64
```

### 8.7 Async Profiler

增加：

```text
plugins/profiler-asyncOne-plugin/lib/async-profiler/loongarch64/libasyncProfiler.so
plugins/profiler-asyncOne-plugin/lib/async-profiler/loongarch64/jattach
```

并设置：

```text
-Didea.async.profiler.agent.path=...
-Didea.async.profiler.jattach.path=...
```

### 8.8 体积优化

- 删除 `jbr/jmods/`
- 删除 `jbr/lib/src.zip`
- 删除 `jbr/include/`
- 删除 `jbr/man/`
- strip 新原生库的 debug 符号
- `data.tar` 用系统 `tar` 生成
- 整体用系统 `gzip -6` 压缩，而不是 Java 逐流压缩

最终 deb 约 1.62 GiB，比官方 aarch64 基础包（1.64 GiB）还小约 15 MB。

---

## 9. 从源码重建原生库（可选）

如果不需要修改 native，直接使用配套 zip 即可。

### 9.1 WebP

源码包装文件：

```text
libwebp_java_wrap.c
```

来自：

```text
https://raw.githubusercontent.com/webmproject/libwebp/main/swig/libwebp_java_wrap.c
```

编译：

```bash
JAVA_HOME=/usr/lib/jvm/java-25-openjdk-loong64

gcc -O2 -fPIC -shared \
  -I"$JAVA_HOME/include" \
  -I"$JAVA_HOME/include/linux" \
  -I/usr/include/webp \
  libwebp_java_wrap.c \
  /usr/lib/loongarch64-linux-gnu/libwebp.a \
  /usr/lib/loongarch64-linux-gnu/libsharpyuv.a \
  -lm \
  -o libwebp_jni.so

strip --strip-debug libwebp_jni.so
```

验证：

```text
file libwebp_jni.so
# ELF 64-bit LSB shared object, LoongArch
```

### 9.2 Async Profiler

```bash
git clone --depth 1 https://github.com/async-profiler/async-profiler.git
cd async-profiler

make -j8 JAVA_HOME=/usr/lib/jvm/java-25-openjdk-loong64

strip --strip-debug build/lib/libasyncProfiler.so
```

jattach：

```bash
git clone --depth 1 https://github.com/jattach/jattach.git
cd jattach
make
strip --strip-debug build/jattach
```

产物：

```text
async-profiler/build/lib/libasyncProfiler.so
jattach/build/jattach
```

### 9.3 ghostty-vt

```bash
git clone --depth 1 https://github.com/ghostty-org/ghostty.git
cd ghostty

# 如果代理导致 deps.files.ghostty.org 返回 400，临时取消代理
env -u http_proxy -u https_proxy \
    -u HTTP_PROXY -u HTTPS_PROXY \
    -u ALL_PROXY -u all_proxy \
  zig build -Doptimize=ReleaseFast -Demit-lib-vt=true -Dapp-runtime=none \
    --prefix /tmp/ghostty-out
```

JetBrains 的终端插件需要 4 个当前上游 Ghostty 没有导出的符号：

```text
ghostty_key_encoder_setopt
ghostty_key_encoder_setopt_from_terminal
ghostty_mouse_encoder_setopt
ghostty_mouse_encoder_setopt_from_terminal
```

创建兼容 stub：

```c
void ghostty_key_encoder_setopt(void *encoder, int option, const void *value) {
    (void)encoder; (void)option; (void)value;
}
void ghostty_key_encoder_setopt_from_terminal(void *encoder, void *terminal) {
    (void)encoder; (void)terminal;
}
void ghostty_mouse_encoder_setopt(void *encoder, int option, const void *value) {
    (void)encoder; (void)option; (void)value;
}
void ghostty_mouse_encoder_setopt_from_terminal(void *encoder, void *terminal) {
    (void)encoder; (void)terminal;
}
```

编译并链接：

```bash
gcc -O2 -fPIC -c ghostty-stubs.c -o ghostty-stubs.o

gcc -shared -o libghostty-vt.so \
  -Wl,--whole-archive /tmp/ghostty-out/lib/libghostty-vt.a -Wl,--no-whole-archive \
  ghostty-stubs.o -lm -lpthread -ldl

strip --strip-debug libghostty-vt.so
```

检查终端需要的符号是否齐全：

```bash
nm -D --defined-only libghostty-vt.so | grep '^ghostty_' | wc -l
```

### 9.4 重新打包 natives zip

```bash
mkdir -p /tmp/natives
cp /path/to/libwebp_jni.so /tmp/natives/
cp /path/to/libasyncProfiler.so /tmp/natives/
cp /path/to/jattach /tmp/natives/
cp /path/to/libghostty-vt.so /tmp/natives/

# 其余 5 个文件来自原项目 Release 或 buildNatives
cp fsnotifier restarter xplat-launcher libpty.so libsqliteij.so /tmp/natives/

rm -f resources/natives-linux-loongarch64.zip
cd /tmp/natives
zip -j /path/to/JetBrains-IDE-Multiarch/resources/natives-linux-loongarch64.zip ./*
```

---

## 10. 常见问题

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `Unsupported class file version: 69` | classfile 0.5.0 不支持 Java 25 字节码 | patch 已加入 ASM 9.11.1，用于终端定位器改造 |
| `Missing jna option` | 2026.3 的 `idea.sh` 不再包含旧 JNA 参数 | patch 已兼容 |
| `UnixDomainSocketAddress IllegalArgumentException` | MRFS 与普通 OpenJDK 的 UDS 冲突 | patch 已移除 `DefaultFileSystemProvider` |
| 终端 `libghostty-vt.so` 找不到 | 定位器只认 x86_64/aarch64 | patch 已改为 `linux-loongarch64` |
| 终端缺少 `ghostty_key_encoder_setopt` | 上游 Ghostty 没有该私有 ABI 符号 | 使用本文的 stub 重新链接 |
| WebP 报 `WebP JNI binding is missing` | 没有 loongarch64 的 `libwebp_jni.so` | 使用配套 zip 或第 9.1 节重建 |
| Async Profiler 报找不到 agent | 没有设置 `idea.async.profiler.agent.path` | patch 已加入 product-info 参数 |
| `tar: 归档文件中异常的 EOF` | 旧流程在 tar 流未关闭时启动 gzip | patch 已改为先关闭 tar，再调用系统 gzip |
| `设备上没有空间` | `/tmp` 是 tmpfs，被解压占满 | 清理 `/tmp`，构建中间文件放在 `build/` |
| Gradle 下载超时 | services.gradle.org 网络问题 | 增大 `networkTimeout` 或手工安装 Gradle |
| `gzip: command not found` | 系统缺少 gzip | `sudo apt install gzip` |
| `tar: command not found` | 系统缺少 tar | `sudo apt install tar` |
| IDEA 启动、索引、补全非常慢 | 内置/系统 JDK 25 是 Zero 解释器版本 | 使用 lsyes/jdk25u，见第 1.2、3.4、3.5 节 |
| 启动后只有 Full Line Code Completion 异常 | 该 ML 模型不支持 loongarch64 | 忽略，不影响主体功能 |

---

## 11. 已知限制

### 11.1 Compose / Skiko 未解决

IDEA 2026.3 的 Compose UI 依赖：

```text
plugins/platform-compose-plugin/lib/skiko-awt-runtime-all/libskiko-linux-arm64.so
```

这是 ARM64 原生库，不能用于 LoongArch。

Skiko 依赖 Skia，而：

- Skia 的 GN 构建体系没有 LoongArch 目标
- JetBrains 没有发布 `linux-loongarch64` 的 Skiko 包
- 需要单独移植 Skia/GN，工作量很大

影响：

- 使用 Compose/Jewel 的局部界面可能无法加载
- 普通 Java/Kotlin 编辑、构建、调试、VCS 不受影响

### 11.2 Station / 远程开发

为了修复 Station，移除了 `MultiRoutingFileSystemProvider`。

因此：

- 本地 Station 正常
- EEL/MRFS 远程文件系统功能受影响

### 11.3 Full Line Code Completion

JetBrains 的本地 ML 补全模型没有 loongarch64 版本：

```text
Unsupported cpu arch loongarch64
```

不影响普通代码补全和开发。

### 11.4 JCEF

JCEF 是内嵌 Chromium，官方没有 loongarch64 版本。

影响：

- 内置浏览器
- HTML/JS 预览
- 部分网页型 AI 界面

---

## 12. 完整复现检查清单

```text
[ ] 系统是 Loongnix 25 / loong64
[ ] 已安装 OpenJDK 21、gcc、make、cargo、dpkg-dev、gzip、tar
[ ] 已克隆 JetBrains-IDE-Multiarch 并 checkout b71ca08
[ ] 已应用 loongarch64-2026.3.1.patch
[ ] 已把 natives-linux-loongarch64.zip 放到 resources/
[ ] 已运行 prepare-jdk25u.sh，生成 build/download/jdk/openjdk-25.0.5+7-ls-linux-loongarch64.tar.gz
[ ] 系统 JDK 25（如果安装）不是 Zero：java -version 显示 Server VM
[ ] JAVA_HOME 指向 OpenJDK 21
[ ] ./gradlew --version 能正常输出 Gradle 9.2.1
[ ] ./gradlew createDebIU-loong64 成功
[ ] build/target/ideaIU-2026.3.1+0-loong64.deb 存在
[ ] dpkg-deb --info 显示 Architecture: loong64
[ ] dpkg-deb --contents 包含 loongarch64 原生库
[ ] 安装后 /usr/bin/idea 存在
[ ] 启动日志出现 IDE STARTED 和 JRE 25.0.5+7-3-Debian ... loongarch64
[ ] 内置 $D/jbr/bin/java -version 显示 Server VM，不是 Zero VM
[ ] Station 没有 UnixDomainSocket 异常
```

---

## 附录 A：交付文件

```text
loong-apps/
├── docs/
│   └── intellij-idea-2026.3.1-loong64-build.md
└── scripts/
    └── idea-2026.3.1/
        ├── loongarch64-2026.3.1.patch
        ├── natives-linux-loongarch64.zip
        ├── libwebp_java_wrap.c
        └── prepare-jdk25u.sh
```

最终产物：

```text
JetBrains-IDE-Multiarch/build/target/ideaIU-2026.3.1+0-loongarch64.tar.gz
JetBrains-IDE-Multiarch/build/target/ideaIU-2026.3.1+0-loong64.deb
```
