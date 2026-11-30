# SourceGit 2026.25（loong64）原生打包完整指南

> 目标：在 **Loongnix GNU/Linux 25 / loongarch64**（dpkg 架构 `loong64`，新世界 ABI）上，从源码构建 SourceGit，并打出可安装、可运行的 `loong64` `.deb`。
>
> 本文**自包含**：第 5 节给出了全部配置与脚本内容。即使只拿到这一个 Markdown 文件，也可以照着从上游源码完成打包；最快路径见第 3 节（直接用已打补丁的 tag）。
>
> 文中命令已在 Loongnix 25 / loong64 环境验证：内核 `6.6.52-loong64`、glibc `2.41`、X11 图形环境。

---

## 0. 结论与版本矩阵

| 项目 | 值 |
| --- | --- |
| 应用版本 | SourceGit `2026.25` |
| 架构 | `loongarch64`，dpkg 架构 `loong64` |
| 目标 RID | `linux-loongarch64` |
| .NET SDK | `10.0.100` LoongArch64 社区构建（新世界 ABI） |
| NativeAOT | 该 RID 不可用，必须 `-p:DisableAOT=true` |
| SkiaSharp | `3.119.4`（nuget.org，含 `runtimes/linux-loongarch64`） |
| HarfBuzzSharp | `8.3.1.3`（nuget.org，含 `runtimes/linux-loongarch64`） |
| 产物 | `sourcegit_2026.25-1_loong64.deb` |
| deb SHA256 | `f3d1cffeba529d5874ce0b6ae0a410ef4bbe1a3b452cca25207073d1e63260b3` |
| 源码 tag | `v2026.25-loong64`（`forgequanta/sourcegit`） |
| 提交 | `753827f48ddc41fc5dfcf7da147ab9c5992cd699` |
| 默认渲染/窗口 | GLX → Software + 系统窗口边框（loong64） |
| Release | <https://github.com/forgequanta/sourcegit/releases/tag/v2026.25-loong64> |
| deb 直链 | <https://github.com/forgequanta/sourcegit/releases/download/v2026.25-loong64/sourcegit_2026.25-1_loong64.deb> |

安装：

```bash
sudo dpkg -i sourcegit_2026.25-1_loong64.deb
sourcegit
```

验证结果：`dpkg -s sourcegit` 显示 `Architecture: loong64`、`Version: 2026.25`；在 GUI 中启动后出现 `Repositories - Default` 窗口，`~/.cache/SourceGit/crashes/` 无新日志。

---

## 1. 为什么不能直接套用上游或其他 loong64 包

### 1.1 必须保持 ABI 一致：新世界 vs 旧世界

本机是新世界 LoongArch64：

```bash
uname -m                    # loongarch64
dpkg --print-architecture   # loong64
ldd --version | head -1     # glibc 2.41
readlink -f /lib64/ld.so.1  # 旧世界环境会指向兼容层，例如 .../ld-2.28.so
```

龙芯官网当前的 `.NET 10.0.115` 包是**旧世界 ABI**：

- apphost 的 interpreter 是 `/lib64/ld.so.1`
- 依赖 `GLIBC_2.27`、`GLIBC_2.2`、`GLIBC_2.3.2`
- 配合龙芯 NuGet 源里的旧世界 `libSkiaSharp.so` 可以启动，但**不能**加载 nuget.org 的新世界原生库

而 nuget.org 当前提供的 `linux-loongarch64` 原生库是**新世界 ABI**：

- interpreter 是 `/lib64/ld-linux-loongarch-lp64d.so.1`
- `readelf -V libSkiaSharp.so` 看到的是 `GLIBC_2.36`、`GLIBC_2.38`
- 本机 glibc 2.41 满足要求

**结论：本打包路线统一使用新世界 .NET SDK 10.0.100 + nuget.org 新世界原生库，不要混用官方 10.0.115 或龙芯 NuGet 源里的 SkiaSharp/HarfBuzz。**

### 1.2 Avalonia 11.3 的 pin 版本没有 loong64 原生库

Avalonia 11.3.22 固定依赖 SkiaSharp `2.88.9` / HarfBuzzSharp `8.3.1.1`，这两个版本的 nuget.org 包**没有** `runtimes/linux-loongarch64/native/*.so`；龙芯源里的同名包是旧世界构建，在 glibc 2.41 上会报：

```text
version `GLIBC_2.27' not found
version `GLIBC_2.2' not found
```

因此必须在 loong64 条件下把托管包和原生包同时覆盖为：

- `SkiaSharp` / `SkiaSharp.NativeAssets.Linux` = `3.119.4`
- `HarfBuzzSharp` / `HarfBuzzSharp.NativeAssets.Linux` = `8.3.1.3`

### 1.3 NativeAOT 不可用

`src/SourceGit.csproj` 默认 `PublishAot=true`，但 `linux-loongarch64` 没有可用 ILCompiler/NativeAOT 包。默认发布会缺少 apphost 和 `runtimeconfig.json`，所以发布命令必须加：

```bash
-p:DisableAOT=true
```

### 1.4 一个容易踩的 MSBuild 细节

`dotnet restore -r linux-loongarch64` 设置的是 **`RuntimeIdentifiers`（复数）**，不是 `RuntimeIdentifier`。条件写成：

```xml
Condition="'$(RuntimeIdentifier)' == 'linux-loongarch64'"
```

在 restore 阶段不会生效。正确写法见第 5.4 节，要同时检查两者。

### 1.5 LoongGPU 大窗口重绘

Loongnix 25 的 LoongGPU 下，Avalonia 自定义无边框窗口在最大化时会造成鼠标悬停/滚动重绘明显延迟。最终方案是：loong64 版本默认使用 **GLX → Software** 渲染，并强制使用**系统窗口边框**。正常使用时不需要任何额外环境变量。

诊断用覆盖项：`SOURCEGIT_USE_CUSTOM_WINDOW_FRAME=1` 可恢复无边框窗口，`SOURCEGIT_RENDER_MODE=software` 可强制 CPU renderer；两者都不建议在正常使用中启用。

---

## 2. 环境与依赖准备

### 2.1 系统包

```bash
sudo apt-get update
sudo apt-get install -y \
  git curl ca-certificates unzip tar \
  desktop-file-utils dpkg-dev xdg-utils \
  libx11-6 libice6 libsm6 libfontconfig1 libfreetype6 libicu76
```

> `libicu76` 对应 Loongnix 25；打包脚本的 `Depends` 会写成 `libicu | libicu78 | ... | libicu76 | ...`，因此其他 Debian loong64 版本只要装有脚本列表中的任一 ICU 版本即可。

### 2.2 安装新世界 .NET SDK 10.0.100

**不要使用龙芯官网的 10.0.115**，原因见第 1 节。

```bash
SDK_TAR=/tmp/dotnet-sdk-10.0.100-linux-loongarch64.tar.gz
SDK_URL=https://github.com/loongson/dotnet/releases/download/v10.0.100-loongarch64/dotnet-sdk-10.0.100-linux-loongarch64.tar.gz

curl -fL -o "$SDK_TAR" "$SDK_URL"
echo '9a63565104edc633a61e25b45bd1d0a16474510daed465cdcf5186c8ab983620  /tmp/dotnet-sdk-10.0.100-linux-loongarch64.tar.gz' | sha256sum -c -

sudo install -d -m 755 /opt/dotnet
sudo tar -xzf "$SDK_TAR" -C /opt/dotnet

/opt/dotnet/dotnet --version
/opt/dotnet/dotnet --info | grep -i rid
```

期望输出：

```text
10.0.100
RID: linux-loongarch64
```

后续命令建议先导出：

```bash
export DOTNET=/opt/dotnet/dotnet
```

---

## 3. 最快路径：使用已打补丁的 tag 构建

如果不需要手工改造上游源码，直接用本文对应的 fork tag 即可，所有补丁和脚本都已在仓库里。

```bash
git clone https://github.com/forgequanta/sourcegit.git
cd sourcegit

git fetch --tags origin
git checkout v2026.25-loong64
git submodule update --init --recursive

export DOTNET=/opt/dotnet/dotnet
./build/scripts/build.loong64.sh
RUNTIME=linux-loongarch64 ./build/scripts/package.linux.sh
```

完成后产物在：

```text
build/SourceGit/                        自包含发布目录
build/sourcegit_2026.25-1_loong64.deb   Debian 包
```

> `build.loong64.sh` 会自动执行 `dotnet publish`，不需要先手动 `dotnet restore`；如果网络异常，可先运行
> `dotnet restore src/SourceGit.csproj -r linux-loongarch64 --force` 再重试。

---

## 4. 验收

### 4.1 检查产物架构与依赖

```bash
file build/SourceGit/sourcegit
readelf -l build/SourceGit/sourcegit | grep -i interpreter
ldd build/SourceGit/libSkiaSharp.so | head -8
ldd build/SourceGit/libHarfBuzzSharp.so | head -8
dpkg-deb -I build/sourcegit_2026.25-1_loong64.deb | grep -E 'Architecture|Version|Depends'
```

预期要点：

- `file` 输出包含 `ELF 64-bit LSB pie executable, LoongArch`
- interpreter 为 `/lib64/ld-linux-loongarch-lp64d.so.1`
- 两个原生库都能解析到 `/lib/loongarch64-linux-gnu/libc.so.6`，没有 `not found`
- deb 的 `Architecture: loong64`

### 4.2 安装并运行

```bash
sudo dpkg -i build/sourcegit_2026.25-1_loong64.deb

dpkg -s sourcegit | grep -E 'Status|Version|Architecture'
ls -l /usr/bin/sourcegit
/usr/bin/sourcegit
```

预期：

- `/usr/bin/sourcegit -> ../../opt/sourcegit/sourcegit`
- 在 GUI 中出现 SourceGit 窗口
- 检查崩溃日志：

```bash
find ~/.cache/SourceGit/crashes -type f -name '*.log' -print
```

正常应无输出。该系统图形环境下可能出现的 `Xlib: sequence lost` 或 `libGL error` 警告不影响使用。

### 4.3 检查 loong64 运行时窗口配置

```bash
pid=$(pgrep -u "$USER" -x sourcegit | head -1)
grep -Ei 'libGLX_gsgpu|libGL\.so' /proc/$pid/maps | awk '{print $6}' | sort -u

wid=$(xwininfo -root -tree | grep 'sourcegit" "SourceGit"' | head -1 | awk '{print $1}')
xwininfo -id "$wid" | grep -E 'Width|Height'
jq '.UseSystemWindowFrame' ~/.config/SourceGit/preference.json
```

预期：

- 进程加载 `/usr/lib/loongarch64-linux-gnu/gsgpu/libGLX_gsgpu.so.0.0.0`（说明走 GLX）。
- 最大化窗口高度约 `990`、位置 `+0+36`，而不是占满 `1026` 且无边框；说明系统边框生效。
- `preference.json` 即使显示 `false`，实际窗口也应带系统边框（见第 5.3.1 节）。

卸载：

```bash
sudo dpkg -r sourcegit
```

---

## 5. 从上游源码完整改造（不依赖 fork tag）

下面内容等价于当前 `v2026.25-loong64` tag 对应的源码。按顺序做完即可得到第 3 节同样的构建能力。

### 5.0 获取源码

```bash
git clone https://github.com/forgequanta/sourcegit.git
cd sourcegit
git submodule update --init --recursive
```

> `depends/AvaloniaEdit` 是子模块，未初始化会在编译时报找不到 `AvaloniaEdit.TextMate.csproj`。

### 5.1 替换 `global.json`

写入完整内容：

```json
{
  "sdk": {
    "version": "10.0.100",
    "rollForward": "disable",
    "allowPrerelease": false
  }
}
```

> 上游原值是 `10.0.0`，SDK 10.0.100 会判为无效；固定的目的是防止误用旧世界 10.0.115。

### 5.2 新增仓库根目录 `NuGet.Config`

```xml
<?xml version="1.0" encoding="utf-8"?>
<configuration>
  <packageSources>
    <clear />
    <add key="nuget.org" value="https://api.nuget.org/v3/index.json" protocolVersion="3" />
  </packageSources>
</configuration>
```

> 只保留 nuget.org。不要添加 `https://nuget.loongnix.cn/v3/index.json`，它会提供旧世界 ABI 的 HarfBuzz/SkiaSharp 原生包，导致 `DllNotFoundException`。

### 5.3 修改 `src/SourceGit.csproj`

在 `ProjectReference Include="../depends/AvaloniaEdit/src/AvaloniaEdit.TextMate/AvaloniaEdit.TextMate.csproj"` 所在的 `ItemGroup` 之后、`<TrimmerRootAssembly ...>` 之前插入：

```xml
  <!-- LoongArch64 needs the native SkiaSharp assets from nuget.org, which are
       built against the new-world glibc ABI. Avalonia 11.3 pins SkiaSharp 2.88,
       whose upstream loongarch64 native library is not available. -->
  <ItemGroup Condition="$([System.String]::Copy('$(RuntimeIdentifier) $(RuntimeIdentifiers)').Contains('linux-loongarch64'))">
    <PackageReference Include="SkiaSharp" Version="3.119.4" />
    <PackageReference Include="SkiaSharp.NativeAssets.Linux" Version="3.119.4" />
    <PackageReference Include="HarfBuzzSharp" Version="8.3.1.3" />
    <PackageReference Include="HarfBuzzSharp.NativeAssets.Linux" Version="8.3.1.3" />
  </ItemGroup>
```

注意条件必须同时覆盖 `RuntimeIdentifier` 和 `RuntimeIdentifiers`，原因见第 1.4 节。

### 5.3.1 修改 `src/Native/Linux.cs` 和 `src/Native/OS.cs`（大窗口重绘修复）

把 `src/Native/Linux.cs` 中的 `SetupApp` 方法替换为以下内容：

```csharp
        public void SetupApp(AppBuilder builder)
        {
            var options = new X11PlatformOptions() { EnableIme = true };

            // LoongGPU's GLX path is fast enough when the window uses the
            // system frame. The frameless/custom frame makes large windows
            // repaint very slowly on Loongnix 25, so use the system frame by
            // default and keep the GLX -> Software fallback.
            if (RuntimeInformation.ProcessArchitecture == Architecture.LoongArch64)
            {
                options.RenderingMode = new[] { X11RenderingMode.Glx, X11RenderingMode.Software };
                if (!IsEnvFlagSet("SOURCEGIT_USE_CUSTOM_WINDOW_FRAME"))
                    OS.ForceSystemWindowFrame();
            }

            var useSoftware = false;
            var renderMode = Environment.GetEnvironmentVariable("SOURCEGIT_RENDER_MODE");
            if (!string.IsNullOrEmpty(renderMode))
                useSoftware = string.Equals(renderMode, "software", StringComparison.OrdinalIgnoreCase);

            var softwareRendering = Environment.GetEnvironmentVariable("SOURCEGIT_SOFTWARE_RENDERING");
            if (!string.IsNullOrEmpty(softwareRendering))
                useSoftware = IsEnvFlagSet("SOURCEGIT_SOFTWARE_RENDERING");

            if (useSoftware)
            {
                options.RenderingMode = new[] { X11RenderingMode.Software };
                options.UseRetainedFramebuffer = true;
            }

            builder.With(options);
        }
```

在同一个 `Linux` 类末尾（`GetXdgDirectory` 方法之后）加入：

```csharp
        private static bool IsEnvFlagSet(string name)
        {
            var value = Environment.GetEnvironmentVariable(name);
            return string.Equals(value, "1", StringComparison.Ordinal) ||
                   string.Equals(value, "true", StringComparison.OrdinalIgnoreCase);
        }
```

修改 `src/Native/OS.cs` 的 `UseSystemWindowFrame` 属性，并在类末尾增加强制开关：

```csharp
        public static bool UseSystemWindowFrame
        {
            get => OperatingSystem.IsLinux() && (_enableSystemWindowFrame || _forceSystemWindowFrame);
            set => _enableSystemWindowFrame = value;
        }

        public static void ForceSystemWindowFrame()
        {
            _forceSystemWindowFrame = true;
        }
```

```csharp
        private static bool _enableSystemWindowFrame = false;
        private static bool _forceSystemWindowFrame = false;
```

> 强制是因为旧 `preference.json` 里已有 `UseSystemWindowFrame: false`；如果只在启动时赋默认值，旧配置会把它覆盖回去。这样修改后，即使配置文件里是 `false`，loong64 仍使用系统边框；只有显式设置 `SOURCEGIT_USE_CUSTOM_WINDOW_FRAME=1` 才会恢复无边框窗口。

### 5.4 新增 `build/scripts/build.loong64.sh`

```bash
#!/usr/bin/env bash

# Build a self-contained linux-loongarch64 (loong64) publication with the
# native .NET 10 SDK. NativeAOT/ILCompiler is not available for loongarch64,
# so DisableAOT=true is required to produce the apphost + runtime files that
# the deb packaging script expects.

set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
cd "$ROOT"

DOTNET_BIN="${DOTNET:-}"
if [[ -z "$DOTNET_BIN" ]]; then
    if command -v dotnet >/dev/null 2>&1 && [[ "$(dotnet --version 2>/dev/null)" == "10.0.100" ]]; then
        DOTNET_BIN=dotnet
    elif [[ -x /opt/dotnet/dotnet ]]; then
        DOTNET_BIN=/opt/dotnet/dotnet
    else
        echo "error: .NET SDK 10.0.100 (linux-loongarch64) not found; set DOTNET=/path/to/dotnet" >&2
        exit 1
    fi
fi

sdk_version="$("$DOTNET_BIN" --version)"
if [[ "$sdk_version" != "10.0.100" ]]; then
    echo "error: this port needs .NET SDK 10.0.100 (new-world loongarch64 ABI), found $sdk_version" >&2
    echo "hint: install the community build from loongson-community/dotnet-unofficial-build" >&2
    exit 1
fi

DEST="$ROOT/build/SourceGit"
rm -rf "$DEST"

"$DOTNET_BIN" publish \
    -c Release \
    -r linux-loongarch64 \
    --self-contained true \
    -p:DisableAOT=true \
    -o "$DEST" \
    src/SourceGit.csproj

find "$DEST" -maxdepth 1 -type f \( -name '*.pdb' -o -name '*.dbg' \) -delete
mv "$DEST/SourceGit" "$DEST/sourcegit"

echo "Published loong64 payload to $DEST"
```

保存后：

```bash
chmod +x build/scripts/build.loong64.sh
```

> 脚本报错信息里的 `loongson-community/dotnet-unofficial-build` 只是来源提示；实际已验证可用的下载地址是第 2.2 节给出的 `github.com/loongson/dotnet/releases/download/v10.0.100-loongarch64/...`。

### 5.5 替换 `build/scripts/package.linux.sh`

上游脚本只识别 `linux-x64` / `linux-arm64`，并且会尝试构建 AppImage/RPM。loong64 只需 deb，使用下面完整内容：

```bash
#!/usr/bin/env bash

set -euo pipefail

# ICU versions to support (Debian has no virtual package, must list all)
# Format: array of version numbers
ICU_VERSIONS=( 78 77 76 74 72 71 70 69 68 67 66 65 63 )

arch=
appimage_arch=
target=
skip_appimage=false
case "$RUNTIME" in
    linux-x64)
        arch=amd64
        appimage_arch=x86_64
        target=x86_64;;
    linux-arm64)
        arch=arm64
        appimage_arch=arm_aarch64
        target=aarch64;;
    linux-loongarch64)
        # appimagetool is only available for x86_64 and rpm is not required
        # for this loong64 port: only the deb package is produced here.
        arch=loong64
        appimage_arch=loongarch64
        target=loongarch64
        skip_appimage=true;;
    *)
        echo "Unknown runtime $RUNTIME"
        exit 1;;
esac

VERSION="${VERSION:-$(cat VERSION)}"

APPIMAGETOOL_URL=https://github.com/AppImage/appimagetool/releases/download/continuous/appimagetool-x86_64.AppImage

cd build

rm -f SourceGit/{*.dbg,*.pdb}
chmod 755 -R SourceGit

if [[ "$skip_appimage" == false ]]; then
    if [[ ! -f "appimagetool" ]]; then
        curl --fail -o appimagetool -L "$APPIMAGETOOL_URL"
        chmod +x appimagetool
    fi

    rm -rf SourceGit.AppDir
    mkdir -p SourceGit.AppDir/opt SourceGit.AppDir/usr/share/{metainfo,applications}

    cp -r SourceGit SourceGit.AppDir/opt/sourcegit
    desktop-file-install resources/_common/applications/sourcegit.desktop --dir SourceGit.AppDir/usr/share/applications \
        --set-icon com.sourcegit_scm.SourceGit --set-key=Exec --set-value=AppRun
    mv SourceGit.AppDir/usr/share/applications/{sourcegit,com.sourcegit_scm.SourceGit}.desktop
    cp resources/_common/icons/sourcegit.png SourceGit.AppDir/com.sourcegit_scm.SourceGit.png
    ln -rsf SourceGit.AppDir/opt/sourcegit/sourcegit SourceGit.AppDir/AppRun
    ln -rsf SourceGit.AppDir/usr/share/applications/com.sourcegit_scm.SourceGit.desktop SourceGit.AppDir
    cp resources/appimage/sourcegit.appdata.xml SourceGit.AppDir/usr/share/metainfo/com.sourcegit_scm.SourceGit.appdata.xml

    ARCH="$appimage_arch" ./appimagetool -v \
        -u "gh-releases-zsync|sourcegit-org|sourcegit|latest|sourcegit-*.linux.$arch.AppImage.zsync" \
        SourceGit.AppDir "sourcegit-$VERSION.linux.$arch.AppImage"
fi

# Stage the deb payload in a temporary tree so the tracked control template
# in resources/deb is never modified by repeated local builds.
DEB_ROOT=deb-root
rm -rf "$DEB_ROOT"
mkdir -p "$DEB_ROOT/DEBIAN" "$DEB_ROOT/opt/sourcegit" "$DEB_ROOT/usr/bin" "$DEB_ROOT/usr/share"
cp -a resources/deb/DEBIAN "$DEB_ROOT/"
cp -a SourceGit/. "$DEB_ROOT/opt/sourcegit/"
ln -rsf "$DEB_ROOT/opt/sourcegit/sourcegit" "$DEB_ROOT/usr/bin/"
cp -r resources/_common/applications "$DEB_ROOT/usr/share"
cp -r resources/_common/icons "$DEB_ROOT/usr/share"

# Calculate installed size in KB
installed_size=$(du -sk "$DEB_ROOT" | cut -f1)

# Generate ICU dependencies string for Debian
# Debian lacks libicu virtual package, must list all versions with OR operator
icu_deps="libicu"
for v in "${ICU_VERSIONS[@]}"; do
    icu_deps+=" | libicu$v"
done

# loong64 builds link against SkiaSharp/HarfBuzz native libraries that need
# fontconfig and freetype at runtime.
extra_deps=
if [[ "$arch" == "loong64" ]]; then
    extra_deps=", libfontconfig1, libfreetype6"
fi

sed -i -e "s/^Version:.*/Version: $VERSION/" \
    -e "s/^Architecture:.*/Architecture: $arch/" \
    -e "s/^Installed-Size:.*/Installed-Size: $installed_size/" \
    -e "s/@ICU_DEPS@/$icu_deps$extra_deps/" \
    "$DEB_ROOT/DEBIAN/control"

# Build deb package with gzip compression
dpkg-deb -Zgzip --root-owner-group --build "$DEB_ROOT" "sourcegit_$VERSION-1_$arch.deb"

if [[ "$skip_appimage" == false ]]; then
    rpmbuild -bb --target="$target" resources/rpm/SPECS/build.spec --define "_topdir $(pwd)/resources/rpm" --define "_version $VERSION"
    mv "resources/rpm/RPMS/$target/sourcegit-$VERSION-1.$target.rpm" ./
fi

echo "Built build/sourcegit_$VERSION-1_$arch.deb"
```

保存后：

```bash
chmod +x build/scripts/package.linux.sh
```

关键点：

- `arch=loong64`：决定 deb 架构名。
- `skip_appimage=true`：loong64 不构建 AppImage/RPM。
- `cp -a SourceGit/.` 而不是 `cp -f SourceGit/*`：否则会跳过 `zh-Hans` 等本地化目录，报 `cp: 未指定 -r；略过目录`。
- `DEB_ROOT=deb-root`：只改暂存副本，不修改仓库里的 `resources/deb/DEBIAN/control` 模板。
- `extra_deps`：loong64 原生库额外需要 `libfontconfig1`、`libfreetype6`。

### 5.6 `build/resources/deb/DEBIAN/control` 模板

上游已有该文件，本文未修改其内容；脚本会在暂存副本上替换 `Version`、`Architecture`、`Installed-Size` 和 `@ICU_DEPS@`。模板内容如下，供缺失时补齐：

```text
Package: sourcegit
Version: 2025.10
Priority: optional
Depends: libx11-6, libice6, libsm6, @ICU_DEPS@, xdg-utils
Architecture: amd64
Installed-Size: 60440
Maintainer: longshuang@msn.cn
Description: Open-source & Free Git GUI Client
```

`postinst` / `preinst` / `prerm` 保持上游原样即可，本文没有改动。

### 5.7 `.gitignore` 追加一行

```text
build/deb-root/
```

避免打包暂存目录污染 `git status`。`build/*.deb` 上游已忽略。

### 5.8 构建

```bash
export DOTNET=/opt/dotnet/dotnet
./build/scripts/build.loong64.sh
RUNTIME=linux-loongarch64 ./build/scripts/package.linux.sh
```

然后按第 4 节验收。

---

## 6. 常见问题

| 现象 | 原因 | 处理 |
| --- | --- | --- |
| `version 'GLIBC_2.27' not found` 或 `GLIBC_2.2 not found` | 混用了旧世界原生库（龙芯 NuGet 源 / 官方 10.0.115 配套库） | 只用 nuget.org，SDK 固定 10.0.100，见第 2.2、5.2 节 |
| `Unable to load shared library 'libSkiaSharp'` | 原生库加载失败，常见是 ABI 不匹配 | `ldd build/SourceGit/libSkiaSharp.so` 查缺失；`readelf -V` 应看到 `GLIBC_2.36/2.38`，不应看到 `GLIBC_2.27` |
| `ld.so.1: cannot open shared object file` | apphost 用了旧世界 interpreter | 说明用了官方 10.0.115；换回 10.0.100，不要用 `patchelf` 硬改 |
| 发布目录没有 `SourceGit` 可执行文件和 `runtimeconfig.json` | AOT 路径生效了 | 必须加 `-p:DisableAOT=true`，脚本已包含 |
| 覆盖 SkiaSharp 后 restore 仍用 `2.88.9` | 条件只判断了 `RuntimeIdentifier`，而 restore 设的是 `RuntimeIdentifiers` | 用第 5.3 节同时判断两者的条件 |
| `cp: 未指定 -r；略过目录 'SourceGit/zh-Hans'` | 打包脚本用了 `cp -f SourceGit/*` | 改成 `cp -a SourceGit/.` |
| 编译时找不到 `AvaloniaEdit.TextMate.csproj` | 子模块未初始化 | `git submodule update --init --recursive` |
| `NU3005` 包签名警告 | 曾添加龙芯 NuGet 源 | 使用第 5.2 节的 `NuGet.Config` 只保留 nuget.org |
| 最大化窗口鼠标悬停/滚动很慢，缩小窗口就正常 | LoongGPU + Avalonia 自定义无边框窗口的大整窗重绘延迟 | loong64 默认启用系统窗口边框并保持 GLX，见第 1.5、5.3.1 节；不要用 `SOURCEGIT_USE_CUSTOM_WINDOW_FRAME=1` |

---

## 7. 可选：发布到 GitHub Release

```bash
cd sourcegit
gh release create v2026.25-loong64 \
  build/sourcegit_2026.25-1_loong64.deb \
  --target master \
  --title 'SourceGit 2026.25 for loong64' \
  --notes-file /path/to/release-notes.md
```

如果是更新已有 tag 和资产（例如修复运行期问题后重新发布），需要先强制移动 tag，再覆盖上传资产并更新说明：

```bash
cd sourcegit
git tag -f v2026.25-loong64
git push -f origin v2026.25-loong64

gh release upload v2026.25-loong64 \
  build/sourcegit_2026.25-1_loong64.deb \
  --clobber --repo forgequanta/sourcegit
gh release edit v2026.25-loong64 \
  --notes-file /path/to/release-notes.md \
  --repo forgequanta/sourcegit
sha256sum build/sourcegit_2026.25-1_loong64.deb
```

> 以上命令需要以已经登录 GitHub CLI 的用户执行。它只影响发布，不影响本地打包和安装。Release 说明中的 SHA256 必须与最后一条命令输出一致。

---

## 8. 文件校验汇总

| 文件 | SHA256 |
| --- | --- |
| `dotnet-sdk-10.0.100-linux-loongarch64.tar.gz` | `9a63565104edc633a61e25b45bd1d0a16474510daed465cdcf5186c8ab983620` |
| `sourcegit_2026.25-1_loong64.deb` | `f3d1cffeba529d5874ce0b6ae0a410ef4bbe1a3b452cca25207073d1e63260b3` |
