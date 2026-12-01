# DBeaver CE 26.3.1（loong64）移植与打包完整指南

> 目标：在 **Loongnix GNU/Linux 25 / loongarch64**（`dpkg` 架构 `loong64`）上，从 DBeaver CE 源码构建可运行的桌面版，并打出可分发的 `.deb`。
>
> 本文以 **DBeaver CE 26.3.1** 为基线，最终产物已在 Loongnix 25 上实际启动成功（主窗口正常显示）。
>
> 本文与以下文件配套使用，即可从上游源码完整复现：
>
> - `scripts/dbeaver-26.3.1/loongarch64.patch`：全部源码修改（含构建脚本）
> - `scripts/dbeaver-26.3.1/verify-dbeaver.sh`：构建结果验收脚本
>
> 如果不想自己编译，直接安装 Release 中的 `.deb` 即可，见第 3 节。

---

## 0. 结论与版本矩阵

| 项目 | 值 |
| --- | --- |
| 应用版本 | DBeaver CE `26.3.1` |
| 上游基线提交 | `1707e893e4`（`dbeaver/dbeaver` `devel`，2026-12-01） |
| 移植分支/标签 | `forgequanta/dbeaver`，标签 `26.3.1-loongarch64` |
| 移植提交 | `d8e043b810` |
| 架构 | `loongarch64`，`dpkg` 架构 `loong64` |
| JDK | OpenJDK `21.0.8`（Loongnix，HotSpot/Server VM） |
| Maven | `3.9.16` |
| Tycho | `5.0.4` |
| Eclipse 目标平台 | Eclipse `4.38` / `2025-12`（Loongnix 包 `4.38.251011`） |
| SWT | `3.132`（本机 Eclipse 自带 loongarch64 原生片段） |
| 产物 | `dbeaver-ce_26.3.1_loong64.deb` |
| deb SHA256 | `0d80346b2e97044d8cce67793e11a1df49919829158a4bbc5a75cc087b4e8b1d` |
| SQLite 驱动 | `sqlite-jdbc 3.54.1.0` + LoongArch64 native（单独发布） |
| SQLite 驱动包 SHA256 | `b24e566e1cea302adbef2a3bc527a52d19b69d0f52394d98fcde435565aeab70` |
| Release | <https://github.com/forgequanta/dbeaver/releases/tag/26.3.1-loongarch64> |
| deb 直链 | <https://github.com/forgequanta/dbeaver/releases/download/26.3.1-loongarch64/dbeaver-ce_26.3.1_loong64.deb> |
| SQLite 驱动直链 | <https://github.com/forgequanta/dbeaver/releases/download/26.3.1-loongarch64/sqlite-jdbc-3.54.1.0-loongarch64.tar.gz> |

安装：

```bash
sudo apt install ./dbeaver-ce_26.3.1_loong64.deb
dbeaver
```

验证结果：日志中可以看到 `OS: Linux ... (loongarch64)`、`Java version: 21.0.8 by Loongnix`，并到达 `Finish initialization`，主窗口正常显示。

---

## 1. 为什么不能直接替换官方 jar

官方 DBeaver 26.3.0/26.3.1 的 Linux 发行包可以直接下载，但**不能**简单地把本机 Eclipse 的 SWT/qt 片段替换进去运行：

1. **官方 jar 是 Java 25 字节码**
   - 官方包里的类是 class file major version `69`（Java 25）。
   - 本机 Loongnix 的 JDK 25 只有 **Zero 解释器**（`lib/zero/libjvm.so`），没有 Server/C2 JIT；运行会非常慢。
   - 本机带 JIT 的是 JDK 21。

2. **官方包使用 Eclipse 2026-12 平台**
   - 其 `org.eclipse.jface` 等 bundle 硬性要求 `org.eclipse.swt >= 3.136`。
   - 本机 Loongnix Eclipse 4.38 只有 loongarch64 的 **SWT 3.132**。
   - 实际替换后启动会报：

   ```text
   Unresolved requirement: Require-Bundle: org.eclipse.swt; bundle-version="[3.136.0,4.0.0)"
   ```

3. **Eclipse 官方 p2 仓库不含 loongarch64 原生片段**
   - 官方 `releases/2025-12`、`releases/2026-12` 的 `content.xml` 中都没有
     `org.eclipse.swt.gtk.linux.loongarch64`、`org.eclipse.equinox.launcher.gtk.linux.loongarch64`。

因此本移植采用**版本一致的组合**：

```text
DBeaver 26.3.1 源码（Java 21 编译）
        +
Eclipse 2025-12 目标平台
        +
本机 Eclipse 4.38 的 LoongArch64 SWT 3.132 / filesystem / launcher 原生片段
```

---

## 2. 环境准备

### 2.1 检查架构和基础工具

```bash
uname -m                    # loongarch64
dpkg --print-architecture   # loong64
java -version               # 需要 21.x
mvn -version                # 需要 3.9.x
```

`loongarch64` 是内核架构名，`loong64` 是 Debian 包架构名，打包时 `control` 必须写 `loong64`。

### 2.2 安装 JDK 21、Git、dpkg-dev

```bash
sudo apt update
sudo apt install -y openjdk-21-jdk git dpkg-dev desktop-file-utils
```

确认 JDK 21 带 Server VM：

```bash
java -version
ls /usr/lib/jvm/java-21-openjdk-loong64/lib/server/libjvm.so
```

> Loongnix 的 JDK 21 包可能没有 `lib/ct.sym`，这会让 Tycho 的 `javac --release 21` 失败。
> 本项目的 `build.sh` 会自动检测并切换到 JDT/ECJ 编译器，不需要额外处理。
> 如果手工执行 Maven，请加 `-Dtycho.compiler.id=jdt`。

### 2.3 安装 Maven 3.9.16

如果系统源没有 3.9.16，可直接下载：

```bash
curl -LO https://repo.maven.apache.org/maven2/org/apache/maven/apache-maven/3.9.16/apache-maven-3.9.16-bin.tar.gz
sudo tar -C /opt -xzf apache-maven-3.9.16-bin.tar.gz
echo 'export PATH=/opt/apache-maven-3.9.16/bin:$PATH' >> ~/.bashrc
source ~/.bashrc
mvn -version
```

### 2.4 安装带 loongarch64 片段的 Eclipse

Loongnix 25 仓库自带 Eclipse 4.38：

```bash
sudo apt install -y eclipse
```

默认安装到 `/opt/eclipse`。确认原生片段存在：

```bash
ls /opt/eclipse/plugins/org.eclipse.swt.gtk.linux.loongarch64_*
ls /opt/eclipse/plugins/org.eclipse.core.filesystem.linux.loongarch64_*
ls -d /opt/eclipse/plugins/org.eclipse.equinox.launcher.gtk.linux.loongarch64_*
find /opt/eclipse/features/org.eclipse.equinox.executable_* \
     -path '*bin/gtk/linux/loongarch64/launcher'
```

正常应看到：

```text
org.eclipse.swt.gtk.linux.loongarch64_3.132.0.v20251011.jar
org.eclipse.core.filesystem.linux.loongarch64_1.4.200.v20251011.jar
org.eclipse.equinox.launcher.gtk.linux.loongarch64_1.2.1300.v20251011/
.../bin/gtk/linux/loongarch64/launcher
```

如果使用其他发行版的 Eclipse，只要它包含上述 loongarch64 片段即可，通过 `ECLIPSE_HOME` 指定路径。

### 2.5 目录布局

DBeaver 构建需要三个仓库位于同一父目录：

```text
${DBEAVER_DEV_HOME}/
├── dbeaver
├── dbeaver-common
└── datadam-api
```

例如：

```bash
mkdir -p ~/workspace
cd ~/workspace

# DBeaver（二选一）
# A. 直接使用已移植好的 tag
git clone https://github.com/forgequanta/dbeaver.git
cd dbeaver
git checkout 26.3.1-loongarch64
cd ..

# B. 从上游基线 + patch 复现
# git clone https://github.com/dbeaver/dbeaver.git
# cd dbeaver
# git checkout 1707e893e4
# git apply /path/to/loongarch64.patch
# cd ..

git clone https://github.com/dbeaver/dbeaver-common.git
git clone https://github.com/dbeaver/datadam-api.git
```

本次验证使用的依赖版本：

| 仓库 | 提交 | 说明 |
| --- | --- | --- |
| `dbeaver` | `1707e893e4` + 移植补丁 | 26.3.1 基线 |
| `dbeaver-common` | `1d3d04ce5bd899b50b17d455f732a171864715ee` | `2.9.1-SNAPSHOT` 构建根 |
| `datadam-api` | `3b58dc9418a546c67d1733acc7fe7b6685d20fd3` | `0.0.19-SNAPSHOT` |

如果使用新的 `dbeaver-common`/`datadam-api`，先检查 `dbeaver/project.deps` 和父 POM 中的版本是否仍然匹配。

### 2.6 Maven 镜像（可选）

如果 Maven Central 较慢，可在 `~/.m2/settings.xml` 配置阿里云镜像：

```xml
<settings>
  <mirrors>
    <mirror>
      <id>aliyun-central</id>
      <name>Aliyun Maven Central</name>
      <url>https://maven.aliyun.com/repository/public</url>
      <mirrorOf>central</mirrorOf>
    </mirror>
  </mirrors>
</settings>
```

第一次构建会下载约 500 MB 的 Maven/Tycho 依赖和 Eclipse p2 包，后续构建会使用缓存。

---

## 3. 快速路径：直接安装 Release deb

只想运行/测试，不打算编译：

```bash
wget https://github.com/forgequanta/dbeaver/releases/download/26.3.1-loongarch64/dbeaver-ce_26.3.1_loong64.deb
sudo apt install ./dbeaver-ce_26.3.1_loong64.deb
dbeaver
```

deb 信息：

```text
Package: dbeaver-ce
Version: 26.3.1
Architecture: loong64
Installed-Size: ~130800 KB
Depends: openjdk-21-jre-headless | default-jre-headless,
         libgtk-3-0t64 | libgtk-3-0,
         libsecret-1-0,
         libwebkit2gtk-4.1-0 | libwebkit2gtk-4.0-0
```

安装后：

- 安装目录：`/opt/dbeaver`
- 启动命令：`/usr/bin/dbeaver`
- 系统菜单：**DBeaver CE**

卸载：

```bash
sudo apt remove dbeaver-ce
```

> SQLite 驱动不包含在 deb 中，需要额外下载安装，见第 8 节。

---

## 4. 准备 LoongArch64 原生片段 p2 仓库

### 4.1 原理

Tycho 需要从 p2 仓库解析目标平台的 fragment。官方 p2 没有 loongarch64 片段，因此把本机 Eclipse 里的片段重新发布成本地 p2 仓库：

```text
~/.cache/dbeaver-loongarch64/p2
```

需要发布的内容：

| 片段 | 作用 |
| --- | --- |
| `org.eclipse.swt.gtk.linux.loongarch64` | SWT Java 类 + `libswt-*.so` |
| `org.eclipse.core.filesystem.linux.loongarch64` | 文件系统原生实现 |
| `org.eclipse.equinox.launcher.gtk.linux.loongarch64` | `eclipse_*.so` 启动库 |
| `org.eclipse.equinox.executable` feature | 内含 `bin/gtk/linux/loongarch64/launcher` 可执行文件 |

`org.eclipse.equinox.executable` 的版本需要抬高，确保 Tycho 优先选择本地这个带 loongarch launcher 的 feature，而不是官方 p2 里没有 loongarch 二进制的同 ID feature。

### 4.2 生成脚本

脚本位于 DBeaver 仓库：

```text
tools/loongarch64/make-p2-repo.sh
```

用法：

```bash
# 默认从 /opt/eclipse 取片段，输出到 ~/.cache/dbeaver-loongarch64/p2
dbeaver/tools/loongarch64/make-p2-repo.sh

# 自定义 Eclipse 安装路径
ECLIPSE_HOME=/path/to/eclipse dbeaver/tools/loongarch64/make-p2-repo.sh
```

脚本关键步骤：

1. 从 `$ECLIPSE_HOME/plugins` 复制三个 loongarch64 fragment；
2. 复制 `org.eclipse.equinox.executable` feature，并把 feature 版本改为当前日期；
3. 把所有 plugin 版本改为 `0.0.0`（接受目标平台中的任意版本）；
4. 用 Eclipse 的 `FeaturesAndBundlesPublisher` 发布到本地 p2 仓库。

验证：

```bash
unzip -p ~/.cache/dbeaver-loongarch64/p2/content.jar content.xml |
    grep -o "id='org.eclipse.swt.gtk.linux.loongarch64' version='[^']*'"
```

应看到类似：

```text
id='org.eclipse.swt.gtk.linux.loongarch64' version='3.132.0.v20251011'
```

并确认 filter 中包含 `osgi.arch=loongarch64`。

> 注意：p2 发布器是 Eclipse 自带的，不需要重新编译 SWT 或任何 C 代码。

---

## 5. 源码修改

### 5.1 应用补丁

如果使用 `forgequanta/dbeaver` 的 `26.3.1-loongarch64` 标签，可以跳过本节。

从上游基线复现：

```bash
cd ~/workspace/dbeaver
git checkout 1707e893e4
git apply /path/to/loong-apps/scripts/dbeaver-26.3.1/loongarch64.patch
```

如果上下文有轻微变化：

```bash
git apply --3way /path/to/loongarch64.patch
```

补丁包含 15 个文件，概括如下。

### 5.2 根 `pom.xml`

新增本地 p2 仓库：

```xml
<properties>
    <repo.p2.loongarch64.url>file://${user.home}/.cache/dbeaver-loongarch64/p2</repo.p2.loongarch64.url>
</properties>

<repositories>
    <repository>
        <id>loongarch64-platform-fragments</id>
        <url>${repo.p2.loongarch64.url}</url>
        <layout>p2</layout>
    </repository>
</repositories>
```

新增目标环境：

```xml
<environment>
    <os>linux</os>
    <ws>gtk</ws>
    <arch>loongarch64</arch>
</environment>
```

新增只构建 LoongArch64 的 profile：

```xml
<profile>
    <id>loongarch64</id>
    <build>
        <plugins>
            <plugin>
                <groupId>org.eclipse.tycho</groupId>
                <artifactId>target-platform-configuration</artifactId>
                <version>${tycho-version}</version>
                <configuration combine.self="override">
                    <pomDependencies>consider</pomDependencies>
                    <environments>
                        <environment>
                            <os>linux</os>
                            <ws>gtk</ws>
                            <arch>loongarch64</arch>
                        </environment>
                    </environments>
                </configuration>
            </plugin>
        </plugins>
    </build>
</profile>
```

测试模块改为显式 `-Ptests` 才构建，避免默认编译测试插件。

### 5.3 平台相关模块移到 OS 激活 profile

上游 `plugins/pom.xml` 和 `features/pom.xml` 无条件包含 Windows/macOS 模块。单环境构建时，这些模块会被 Tycho 尝试解析/编译，导致：

```text
org.jkiss.dbeaver.ui.swt.windows cannot be installed in this environment
because its filter is not applicable
```

补丁把以下模块移到 OS 激活 profile：

- `desktop-windows`：`org.jkiss.dbeaver.ui.app.msstore`、`org.jkiss.dbeaver.ext.wmi`、`org.jkiss.dbeaver.ui.swt.windows`
- `desktop-macos`：`org.jkiss.dbeaver.ui.swt.macos`
- `windows-features`：`org.jkiss.dbeaver.msstore.feature`
- `test-features`：测试 feature 改为 `-Ptest-features` 可选

在 Linux 上构建时，这些 profile 不激活，对应模块不会进入 reactor，也就不会编译。

同时，从跨平台 feature 中移除以下条目：

| 文件 | 移除内容 | 原因 |
| --- | --- | --- |
| `features/org.jkiss.dbeaver.app.base.feature/feature.xml` | macOS/Windows SWT helper | 模块已不在 Linux reactor |
| `features/org.jkiss.dbeaver.db.ui.feature/feature.xml` | `org.jkiss.dbeaver.ext.wmi` | Windows-only |
| `features/org.jkiss.dbeaver.runtime.feature/feature.xml` | `org.eclipse.equinox.spi` | Eclipse 2025-12 没有该可选 bundle |

### 5.4 LoongArch64 片段加入 RCP feature

`features/org.jkiss.dbeaver.rcp.feature/feature.xml` 增加：

```xml
<plugin id="org.eclipse.core.filesystem.linux.loongarch64"
        os="linux" arch="loongarch64" version="0.0.0"/>
<plugin id="org.eclipse.swt.gtk.linux.loongarch64"
        os="linux" arch="loongarch64" version="0.0.0" fragment="true"/>
<plugin id="org.eclipse.equinox.launcher.gtk.linux.loongarch64"
        os="linux" arch="loongarch64" version="0.0.0" fragment="true"/>
```

这样产品物化时会安装对应的原生 fragment，并使用 loongarch launcher。

### 5.5 产品启动参数

`product/community/DBeaver.product`：

```diff
- -Dosgi.requiredJavaVersion=25
+ -Dosgi.requiredJavaVersion=21
  -Dfile.encoding=UTF-8
- --sun-misc-unsafe-memory-access=allow
  --enable-native-access=ALL-UNNAMED
```

`--sun-misc-unsafe-memory-access` 是 JDK 24+ 才支持的参数，JDK 21 无法识别，必须去掉。

### 5.6 Java 兼容性修改

DBeaver 26.3.1 使用了 Eclipse 2026 才有的 API。为适配 2025-12/SWT 3.132：

1. `plugins/org.jkiss.dbeaver.net.ssh.ui/.../SSHTunnelDefaultConfiguratorUI.java`

   ```diff
   - dialog.setFilterExtensions("*.sock", "*");
   + dialog.setFilterExtensions(new String[]{"*.sock", "*"});
   ```

2. `plugins/org.jkiss.dbeaver.ui.editors.erd/.../ShortPathRouting.java`

   旧 GEF 的 `PointList` 不是 `Iterable`：

   ```diff
   - for (Point p : pointList) {
   -     if (p.equals(point)) {
   + for (int i = 0; i < pointList.size(); i++) {
   +     if (pointList.getPoint(i).equals(point)) {
   ```

3. `plugins/org.jkiss.dbeaver.ui.app.standalone/.../ApplicationWorkbenchAdvisor.java`

   `ImageDescriptor.asDisabledDescriptor()` 在 Eclipse 2025-12 中不存在，跳过 disabled 图标覆盖，保留默认图标即可。

---

## 6. 构建

### 6.1 一键构建

```bash
cd ~/workspace/dbeaver
tools/loongarch64/build.sh
```

脚本会：

1. 调用 `make-p2-repo.sh` 生成本地 p2 仓库；
2. 检查 JDK 21；
3. 如果 JDK 没有 `lib/ct.sym`，自动加 `-Dtycho.compiler.id=jdt`；
4. 执行 Tycho 构建。

### 6.2 手工命令

等价的 Maven 命令：

```bash
export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-loong64
export PATH="$JAVA_HOME/bin:$PATH"

mvn -B -f product/aggregate/pom.xml -T1C \
    -Pproduct-dbeaver-ce,loongarch64 \
    -pl '!:org.jkiss.dbeaver.git.feature' \
    -DskipTests -Dmaven.test.skip=true \
    -Declipse.p2.mirrors=false -Dtycho.disableP2Mirrors=true \
    -Drepo.p2.eclipse.url=https://mirrors.tuna.tsinghua.edu.cn/eclipse/releases/2025-12/202512101000/ \
    -Djava.version=21 -Djava.version.runtime=21 \
    package
```

如果 JDK 缺少 `ct.sym`，再加：

```bash
-Dtycho.compiler.id=jdt
```

### 6.3 参数说明

| 参数 | 作用 |
| --- | --- |
| `-Pproduct-dbeaver-ce` | 构建 DBeaver CE standalone 产品 |
| `-Ploongarch64` | 只物化 linux/gtk/loongarch64 产品，避免同时构建 Windows/macOS |
| `-pl '!:org.jkiss.dbeaver.git.feature'` | Git feature 依赖 `jcl.over.slf4j`，不在 Eclipse 2025-12 目标里，CE standalone 不需要 |
| `-Declipse.p2.mirrors=false` | 禁用 p2 镜像，避免 Tycho 卡在慢镜像 |
| `-Dtycho.disableP2Mirrors=true` | 同上（兼容旧参数） |
| `-Djava.version=21` | 编译 source/target 21 |
| `-Djava.version.runtime=21` | 目标执行环境 JavaSE-21 |
| `-Dtycho.compiler.id=jdt` | 无 `ct.sym` 时改用 ECJ，避免 `--release` 失败 |

### 6.4 构建结果

成功时：

```text
[INFO] BUILD SUCCESS
```

产品目录：

```text
product/community/target/products/org.jkiss.dbeaver.core.product/linux/gtk/loongarch64/dbeaver
```

检查：

```bash
P=product/community/target/products/org.jkiss.dbeaver.core.product/linux/gtk/loongarch64/dbeaver

file $P/dbeaver
# ELF 64-bit LSB pie executable, LoongArch ...

unzip -l $P/plugins/org.eclipse.swt.gtk.linux.loongarch64_*.jar | grep libswt-gtk
grep osgi.requiredJavaVersion $P/dbeaver.ini
```

首次构建需要下载依赖，时间较长；增量构建约 1–2 分钟。

---

## 7. 打包 deb

### 7.1 生成 deb

```bash
cd ~/workspace/dbeaver
tools/loongarch64/make-deb.sh
```

输出：

```text
product/community/target/dbeaver-ce_26.3.1_loong64.deb
```

脚本会：

- 把产品复制到 `/opt/dbeaver`；
- 写入 `/usr/bin/dbeaver` 启动包装脚本（固定使用 JDK 21）；
- 写入 `/usr/share/applications/dbeaver-ce.desktop`；
- 写入 256×256 图标；
- 生成 `DEBIAN/control`，`Architecture` 取 `dpkg --print-architecture`（`loong64`）；
- 用 `dpkg-deb --root-owner-group` 打包。

### 7.2 检查 deb

```bash
dpkg-deb --info dbeaver-ce_26.3.1_loong64.deb
dpkg-deb --contents dbeaver-ce_26.3.1_loong64.deb | head
apt-get install --simulate ./dbeaver-ce_26.3.1_loong64.deb
```

### 7.3 安装和运行

```bash
sudo apt install ./dbeaver-ce_26.3.1_loong64.deb
dbeaver
```

或者从系统菜单点击 **DBeaver CE**。

卸载：

```bash
sudo apt remove dbeaver-ce
```

---

## 8. SQLite 驱动（可选）

### 8.1 为什么需要单独处理

SQLite 本身是 C 库，没有成熟、完整的纯 Java 实现。DBeaver 默认使用
Xerial `org.xerial:sqlite-jdbc`，它通过 JNI 调用原生 SQLite。

`sqlite-jdbc 3.54.1.0` 的 jar 里包含：

```text
org/sqlite/native/Linux/x86_64/
org/sqlite/native/Linux/aarch64/
org/sqlite/native/Linux/arm/
org/sqlite/native/Linux/ppc64/
org/sqlite/native/Linux/riscv64/
...
```

但**没有** `Linux/loongarch64`。在 LoongArch64 上连接 SQLite 会报：

```text
No native library found for os.name=Linux, os.arch=loongarch64
```

因此本项目额外编译了 loongarch64 原生库，并提供了打过补丁的驱动包。

### 8.2 下载和安装

驱动包在同一个 Release 中：

```text
https://github.com/forgequanta/dbeaver/releases/download/26.3.1-loongarch64/sqlite-jdbc-3.54.1.0-loongarch64.tar.gz
```

如果 GitHub 直连不可用，请通过代理下载。

```bash
wget https://github.com/forgequanta/dbeaver/releases/download/26.3.1-loongarch64/sqlite-jdbc-3.54.1.0-loongarch64.tar.gz
tar -xzf sqlite-jdbc-3.54.1.0-loongarch64.tar.gz
cd sqlite-jdbc-3.54.1.0-loongarch64
./install.sh
```

`install.sh` 会安装到 DBeaver 的驱动缓存：

```text
~/.local/share/DBeaverData/drivers/maven/maven-central/org.xerial/sqlite-jdbc-3.54.1.0.jar
```

并保留原 jar 的备份：

```text
sqlite-jdbc-3.54.1.0.jar.before-loongarch64
```

如果 DBeaver 使用了非默认数据目录：

```bash
DBEAVER_DATA=/path/to/DBeaverData ./install.sh
```

安装完成后重启 DBeaver，新建 SQLite 连接，选择 `.db` 文件即可。

### 8.3 手动安装

```bash
cp sqlite-jdbc-3.54.1.0.jar \
  ~/.local/share/DBeaverData/drivers/maven/maven-central/org.xerial/sqlite-jdbc-3.54.1.0.jar
```

或者只使用独立的原生库：

```text
-Dorg.sqlite.lib.path=/path/to/libsqlitejdbc.so
```

### 8.4 驱动包内容

```text
sqlite-jdbc-3.54.1.0-loongarch64/
├── sqlite-jdbc-3.54.1.0.jar
│   └── org/sqlite/native/Linux/loongarch64/libsqlitejdbc.so
├── libsqlitejdbc.so
├── install.sh
└── README.md
```

验证原生库：

```bash
file libsqlitejdbc.so
# ELF 64-bit LSB shared object, LoongArch ...
```

### 8.5 从源码重新编译原生库

如果以后升级 `sqlite-jdbc` 版本，可以按下面步骤重新生成 loongarch64 库：

```bash
git clone --depth 1 --branch 3.54.1.0 https://github.com/xerial/sqlite-jdbc.git
cd sqlite-jdbc

export JAVA_HOME=/usr/lib/jvm/java-21-openjdk-loong64
make clean-native
make native OS_NAME=Linux OS_ARCH=loongarch64 \
    Default_CCFLAGS="-I$JAVA_HOME/include -Ilib/inc_linux -Os -fPIC \
    -fvisibility=hidden -Wno-error=implicit-function-declaration"
```

生成：

```text
src/main/resources/org/sqlite/native/Linux/loongarch64/libsqlitejdbc.so
```

把它加入驱动 jar：

```bash
mkdir -p /tmp/sqlite-patch/org/sqlite/native/Linux
cp -a src/main/resources/org/sqlite/native/Linux/loongarch64 \
      /tmp/sqlite-patch/org/sqlite/native/Linux/
cd /tmp/sqlite-patch
jar uf /path/to/sqlite-jdbc-3.54.1.0.jar \
      org/sqlite/native/Linux/loongarch64/libsqlitejdbc.so
```

> GCC 14 默认把隐式函数声明当作错误，Xerial 的 native 代码需要
> `-Wno-error=implicit-function-declaration`。
>
> 编译 JNI 头文件需要完整的 JDK（`javac` 和 `include/jni.h`），只装 JRE 会失败。

### 8.6 注意事项

- 这个驱动包是**独立于 deb** 的，deb 安装本身不会修改 DBeaver 的 Maven 驱动缓存。
- 如果 DBeaver 以后重新下载驱动，可能会覆盖 patched jar，重新执行 `install.sh` 即可。
- 没有把驱动直接塞进 deb 的 `maven-local`，是因为 DBeaver 默认先查远程 Maven 仓库、最后才查本地仓库；要让它开箱即用还需要改 DBeaver 的驱动仓库优先级，改动更大。
- 纯 Java 的 SQLJet 等实现只支持 SQLite 文件格式子集且停更多年，不适合作为 DBeaver 的完整 SQLite 驱动。

## 9. 发布到 GitHub Release

```bash
cd ~/workspace/dbeaver
git add -A
git commit -m "Add LoongArch64 support for DBeaver CE 26.3.1"
git tag 26.3.1-loongarch64
git push origin devel
git push origin 26.3.1-loongarch64

gh release create 26.3.1-loongarch64 \
  product/community/target/dbeaver-ce_26.3.1_loong64.deb \
  --repo <owner>/dbeaver \
  --title "DBeaver CE 26.3.1 - LoongArch64" \
  --notes "LoongArch64 build of DBeaver CE 26.3.1 ..."
```

如果 `gh` 通过代理上传大文件失败（常见错误 `proxyconnect tcp: connect: connection refused`），并且本机**可以直连** GitHub，可临时绕过代理上传：

```bash
TOKEN=$(gh auth token)
RELEASE_ID=<release id>
curl --noproxy '*' -X POST \
  -H "Authorization: Bearer $TOKEN" \
  -H "Content-Type: application/octet-stream" \
  --data-binary @dbeaver-ce_26.3.1_loong64.deb \
  "https://uploads.github.com/repos/<owner>/dbeaver/releases/$RELEASE_ID/assets?name=dbeaver-ce_26.3.1_loong64.deb"
```

然后发布草稿：

```bash
gh api -X PATCH repos/<owner>/dbeaver/releases/$RELEASE_ID -F draft=false
```

---

## 10. 验收清单

静态检查：

```bash
P=~/workspace/dbeaver/product/community/target/products/org.jkiss.dbeaver.core.product/linux/gtk/loongarch64/dbeaver

file $P/dbeaver | grep LoongArch
ls $P/plugins/org.eclipse.swt.gtk.linux.loongarch64_*.jar
ls $P/plugins/org.eclipse.core.filesystem.linux.loongarch64_*.jar
ls -d $P/plugins/org.eclipse.equinox.launcher.gtk.linux.loongarch64_*
grep osgi.requiredJavaVersion $P/dbeaver.ini
```

运行检查：

```bash
timeout 60 $P/dbeaver > /tmp/dbeaver-run.log 2>&1 || true
grep -E "OS: Linux|Java version|Finish initialization" /tmp/dbeaver-run.log
```

期望看到：

```text
OS: Linux 6.6.52-loong64 (loongarch64)
Java version: 21.0.8 by Loongnix (64bit)
Finish initialization
```

窗口检查：

```bash
DISPLAY=:0 xwininfo -root -tree | grep -i DBeaver
```

也可以直接使用配套脚本：

```bash
scripts/dbeaver-26.3.1/verify-dbeaver.sh /path/to/dbeaver
WITH_GUI=1 scripts/dbeaver-26.3.1/verify-dbeaver.sh /path/to/dbeaver
```

---

## 11. 常见问题

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `File .../lib/ct.sym does not exist` | Loongnix JDK 21 没带 `ct.sym` | 加 `-Dtycho.compiler.id=jdt`，或使用完整 JDK |
| `org.eclipse.equinox.spi ... could not be found` | 该 bundle 在 Eclipse 2025-12 不存在 | 从 `runtime.feature` 移除；补丁已处理 |
| `jcl.over.slf4j ... could not be found` | Git feature 依赖 2026 平台的 bundle | `-pl '!:org.jkiss.dbeaver.git.feature'` |
| `org.jkiss.dbeaver.ui.swt.windows ... filter is not applicable` | 单环境构建仍解析 Windows 模块 | 使用 OS 激活 profile；补丁已处理 |
| `org.jkiss.dbeaver.ext.wmi ... not found` | 单环境构建 feature 仍要求 WMI | 从 `db.ui.feature` 移除；补丁已处理 |
| `asDisabledDescriptor()` 找不到 | 2026 JFace API | 跳过 disabled 图标覆盖；补丁已处理 |
| `PointList` 不能 for-each | 旧 GEF 不实现 `Iterable` | 改为下标遍历；补丁已处理 |
| `setFilterExtensions` 参数不匹配 | 2026 SWT 增加了可变参数重载 | 改为 `new String[]{...}`；补丁已处理 |
| Tycho 卡在 `mirror.csclub.uwaterloo.ca` | p2 镜像慢/不可达 | 加 `-Declipse.p2.mirrors=false` |
| 启动报 Java 25 / class version 69 | 用了官方 Java 25 包 | 使用 Java 21 源码构建；不要直接替换官方 jar |
| SQLite 报 `No native library found ... os.arch=loongarch64` | 上游 sqlite-jdbc 没有 loongarch64 native | 安装第 8 节的 SQLite 驱动包 |

---

## 12. 已知限制

- 需要平台原生库的 JDBC 驱动可能没有 loongarch64 版本。SQLite 已通过额外驱动包解决，见第 8 节；DuckDB 等驱动仍需单独编译原生库。
- 自动更新到官方 DBeaver/Eclipse 更新站点预计不可用，因为官方站点没有 loongarch64 SWT 片段。
- 当前构建基于 Eclipse 2025-12/SWT 3.132。如果未来 Loongnix 提供更新的 loongarch64 SWT，可以同步升级 `<eclipse-version>`，并重新验证 SWT/JFace API。
- 本文的 `.deb` 是本地测试包，没有 GPG 签名。

---

## 附录 A：交付文件

```text
loong-apps/
├── docs/dbeaver-26.3.1-loong64-build.md
└── scripts/dbeaver-26.3.1/
    ├── loongarch64.patch
    └── verify-dbeaver.sh
```

`loongarch64.patch` 包含完整的源码修改和以下构建脚本：

- `tools/loongarch64/make-p2-repo.sh`
- `tools/loongarch64/build.sh`
- `tools/loongarch64/make-deb.sh`
- `docs/loongarch64.md`（DBeaver 仓库内的简版说明）

应用补丁后，直接执行：

```bash
tools/loongarch64/build.sh
tools/loongarch64/make-deb.sh
```

Release 中同时提供：

```text
dbeaver-ce_26.3.1_loong64.deb
sqlite-jdbc-3.54.1.0-loongarch64.tar.gz
```

SQLite 驱动包的安装方式见第 8 节。

即可完成从源码到 deb 的全部流程。
