#!/bin/bash
# 企业微信 5.x（Windows x86）+ Wine 一键安装/修复
#
# 前提（不满足会直接报错）：
#   1. Wine 已安装，`wine` / `wineboot` / `winecfg` 在 PATH 中；
#   2. 已下载 Windows 版企业微信安装包（.exe）。
#
# 用法（用桌面用户运行，不要用 root）：
#   ./install.sh /path/to/WeCom_5.0.16.6016.exe
#   ./install.sh --prefix "$HOME/.wine-wecom" /path/to/WeCom_*.exe
#
# 可选参数：
#   -p, --prefix PATH    Wine 前缀，默认 $WINEPREFIX 或 $HOME/.wine-wecom
#   -f, --force          已安装时强制重新运行安装器
#       --no-launch      安装/修复后不自动启动
#       --no-menu        不创建/修复 KDE/Wine 菜单入口
#
# 这个脚本把以下修复收在一个入口里：
#   - 静默安装（/S，已验证）；失败时用 7z 解开安装包兜底
#   - 中文 OTF 字体、FontSubstitutes/FontLink、Symbola、省略号字体
#   - riched30 + riched20=native,builtin（聊天输入框）
#   - Windows 版本 win10
#   - 关闭 minidump/crashpad 崩溃转储器（避免 CPU 被 dump 进程占满）
#   - 只保留一个“企业微信”菜单入口 + 卸载入口，清理重复项
#   - 自动启动并检查主进程是否出现
set -euo pipefail

DIR=$(cd "$(dirname "$0")" && pwd)
PREFIX="${WINEPREFIX:-$HOME/.wine-wecom}"
FORCE=0
LAUNCH=1
MENU=1
INSTALLER=""

die() { echo "ERROR: $*" >&2; exit 1; }
info() { echo "==> $*"; }
warn() { echo "WARN: $*" >&2; }

usage() {
    cat <<'EOF'
企业微信 5.x（Windows x86）+ Wine 一键安装/修复

前提：
  1. Wine 已安装，wine / wineboot / winecfg 在 PATH 中
  2. 已下载 Windows 版企业微信安装包（.exe）

用法（用桌面用户运行，不要用 root）：
  ./install.sh /path/to/WeCom_5.0.16.6016.exe
  ./install.sh --prefix "$HOME/.wine-wecom" /path/to/WeCom_*.exe

可选：
  -p, --prefix PATH    Wine 前缀，默认 $WINEPREFIX 或 $HOME/.wine-wecom
  -f, --force          已安装时强制重新运行安装器
      --no-launch      安装/修复后不自动启动
      --no-menu        不创建/修复 KDE/Wine 菜单入口
      -h, --help       显示帮助
EOF
}

while [ $# -gt 0 ]; do
    case "$1" in
        -p|--prefix) [ $# -ge 2 ] || die "$1 需要参数"; PREFIX="$2"; shift 2 ;;
        -f|--force) FORCE=1; shift ;;
        --no-launch) LAUNCH=0; shift ;;
        --no-menu) MENU=0; shift ;;
        -h|--help) usage; exit 0 ;;
        --) shift; break ;;
        -*) die "未知参数：$1（--help 查看用法）" ;;
        *) [ -z "$INSTALLER" ] || die "只能指定一个安装包"; INSTALLER="$1"; shift ;;
    esac
done

[ -n "$INSTALLER" ] || { usage; exit 1; }
[ -f "$INSTALLER" ] || die "安装包不存在：$INSTALLER"
INSTALLER=$(readlink -f "$INSTALLER")

if [ "$(id -u)" -eq 0 ]; then
    die "请用桌面用户运行，不要用 root。Wine 前缀会变成 root 所有。"
fi

for cmd in wine wineboot winecfg python3; do
    command -v "$cmd" >/dev/null || die "找不到 $cmd，请先按 docs/wine-10-loong64-build.md 安装 Wine"
done

ensure_deps() {
    local pkgs=()
    command -v 7z >/dev/null || pkgs+=(7zip)
    command -v cabextract >/dev/null || pkgs+=(cabextract)
    command -v curl >/dev/null || pkgs+=(curl)
    python3 -c 'import fontTools' >/dev/null 2>&1 || pkgs+=(python3-fonttools)
    [ -f /usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc ] || pkgs+=(fonts-noto-cjk)
    [ -f /usr/share/fonts/truetype/ancient-scripts/Symbola_hint.ttf ] || pkgs+=(fonts-symbola)

    if [ ${#pkgs[@]} -gt 0 ]; then
        command -v sudo >/dev/null || die "缺少依赖 ${pkgs[*]}，且没有 sudo，请手动安装"
        info "安装依赖：${pkgs[*]}（可能需要输入 sudo 密码）"
        sudo apt-get update || die "apt-get update 失败"
        sudo apt-get install -y "${pkgs[@]}" || die "依赖安装失败"
    fi

    python3 -c 'import fontTools' >/dev/null 2>&1 || die "python3-fonttools 安装后仍不可用"
    [ -f /usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc ] || die "fonts-noto-cjk 安装后仍不可用"

    if ! command -v winetricks >/dev/null 2>&1; then
        command -v curl >/dev/null || die "缺少 winetricks，且没有 curl 可下载"
        info "下载 winetricks 到 ~/.local/bin ..."
        mkdir -p "$HOME/.local/bin"
        curl -fsSL https://raw.githubusercontent.com/Winetricks/winetricks/master/src/winetricks \
            -o "$HOME/.local/bin/winetricks" || die "winetricks 下载失败"
        chmod +x "$HOME/.local/bin/winetricks"
        export PATH="$HOME/.local/bin:$PATH"
    fi
    command -v winetricks >/dev/null || die "winetricks 不可用"
    command -v cabextract >/dev/null || die "cabextract 不可用"
}

# 已运行的企业微信会锁住安装目录
if pgrep -f 'WXWork\.exe' >/dev/null 2>&1; then
    die "企业微信正在运行，请先退出后再执行安装/修复。"
fi

# 前缀需要约 5 GiB；安装包解压也需要空间
mkdir -p "$PREFIX"
PREFIX=$(readlink -f "$PREFIX")
AVAIL_KB=$(df -Pk "$PREFIX" | awk 'NR==2 {print $4}')
[ "${AVAIL_KB:-0}" -ge $((6 * 1024 * 1024)) ] || \
    die "Wine 前缀所在分区空间不足 6 GiB（当前 ${AVAIL_KB} KiB）"

# Wine 和前缀检查通过后再安装依赖，避免用户先等 sudo/下载
ensure_deps

export WINEPREFIX="$PREFIX"
export WINEDEBUG="${WINEDEBUG:--all}"
export LANG="${LANG:-zh_CN.UTF-8}"
export XMODIFIERS="${XMODIFIERS:-@im=fcitx}"
export GTK_IM_MODULE="${GTK_IM_MODULE:-fcitx}"
export QT_IM_MODULE="${QT_IM_MODULE:-fcitx}"

find_app() {
    local base
    for base in "Program Files (x86)" "Program Files"; do
        if [ -f "$PREFIX/drive_c/$base/WXWork/WXWork.exe" ]; then
            APP_DIR="$PREFIX/drive_c/$base/WXWork"
            APP_WIN='C:\'"$base"'\WXWork\WXWork.exe'
            return 0
        fi
    done
    return 1
}

info "Wine 前缀：$PREFIX"
if [ ! -d "$PREFIX/drive_c" ] || [ "$FORCE" -eq 1 ]; then
    info "初始化 Wine 前缀 ..."
    wineboot -u >/dev/null 2>&1 || true
fi

info "安装/修复字体与 RichEdit（可能下载 riched30，稍等）..."
WINEPREFIX="$PREFIX" "$DIR/setup-fonts.sh"

info "修复 Windows 版本为 win10 ..."
timeout 20 winecfg -v win10 >/dev/null 2>&1 || true
wine reg add 'HKCU\Software\Wine' /v Version /d win10 /f >/dev/null 2>&1 || true

if [ -f "$PREFIX/drive_c/Program Files (x86)/WXWork/WXWork.exe" ] && [ "$FORCE" -eq 0 ]; then
    info "检测到已安装企业微信，跳过安装器。"
elif [ -f "$PREFIX/drive_c/Program Files/WXWork/WXWork.exe" ] && [ "$FORCE" -eq 0 ]; then
    info "检测到已安装企业微信，跳过安装器。"
else
    info "静默安装企业微信：$INSTALLER"
    # 已验证 /S 在 /home 前缀下可正常安装；失败时走 7z 兜底。
    set +e
    timeout 600 wine "$INSTALLER" /S >/tmp/wecom-installer.log 2>&1
    rc=$?
    set -e
    find_app || true

    if ! find_app; then
        warn "静默安装未生成 WXWork.exe（exit=$rc），尝试 7z 解包兜底 ..."
        command -v 7z >/dev/null || die "静默安装失败，且缺少 7z 无法兜底"
        STAGE=$(mktemp -d)
        trap 'rm -rf "$STAGE"' EXIT
        7z x -y "$INSTALLER" -o"$STAGE" >/dev/null
        for base in "Program Files (x86)" "Program Files"; do
            TARGET="$PREFIX/drive_c/$base/WXWork"
            mkdir -p "$TARGET"
            if [ -f "$STAGE/WXWork.exe" ]; then
                cp -a "$STAGE/WXWork.exe" "$TARGET/"
                for d in "$STAGE"/5.*; do [ -d "$d" ] && cp -a "$d" "$TARGET/"; done
                [ -f "$STAGE/Uninstall.exe" ] && cp -a "$STAGE/Uninstall.exe" "$TARGET/"
            fi
            # 兼容 7z 解出的 "$PROGRAMFILES/..." 结构
            find "$STAGE" -maxdepth 2 -type d \( -name 'WXWork' -o -name '*PROGRAMFILES*' \) -print0 2>/dev/null |
                while IFS= read -r -d '' d; do
                    if [ -d "$d/WXWork" ]; then cp -a "$d/WXWork/." "$TARGET/"; fi
                done
            find_app && break
        done
        find_app || die "安装失败：仍未找到 WXWork.exe，请检查安装包。"
    fi
fi

find_app || die "找不到 WXWork.exe"
info "安装目录：$APP_DIR"

info "关闭崩溃转储器（minidump/crashpad）..."
find "$APP_DIR" \( -iname 'minidump*.exe' -o -iname 'crashpad_handler.exe' \) -print0 2>/dev/null |
    while IFS= read -r -d '' f; do
        [ -e "$f" ] && mv "$f" "$f.disabled"
    done

# 清理重复菜单来源：只保留顶层 Start Menu lnk + 卸载 lnk
info "清理重复的 Wine 快捷方式 ..."
rm -f "$PREFIX/drive_c/ProgramData/Microsoft/Windows/Start Menu/Programs/企业微信/企业微信.lnk" 2>/dev/null || true
rm -f "$PREFIX/drive_c/users/Public/Desktop/企业微信.lnk" 2>/dev/null || true

# ---------- 启动器 ----------
LAUNCHER_DIR="${XDG_BIN_HOME:-$HOME/.local/bin}"
LAUNCHER="$LAUNCHER_DIR/wecom"
if ! mkdir -p "$LAUNCHER_DIR" 2>/dev/null || [ ! -w "$LAUNCHER_DIR" ]; then
    LAUNCHER_DIR="$HOME/bin"
    LAUNCHER="$LAUNCHER_DIR/wecom"
    mkdir -p "$LAUNCHER_DIR" || die "无法创建启动器目录：$LAUNCHER_DIR"
fi
install -m755 "$DIR/wecom" "$LAUNCHER"
if [ "$PREFIX" != "$HOME/.wine-wecom" ]; then
    sed -i "s|^export WINEPREFIX=.*|export WINEPREFIX=\"$PREFIX\"|" "$LAUNCHER"
fi
info "启动器：$LAUNCHER"

# ---------- 菜单 ----------
if [ "$MENU" -eq 1 ]; then
    APPS="$HOME/.local/share/applications"
    DIRS="$HOME/.local/share/desktop-directories"
    MENUS="$HOME/.config/menus/applications-merged"
    mkdir -p "$APPS/wine" "$DIRS" "$MENUS"

    # winemenubuilder 会按 Windows 开始菜单生成 wine/Programs/<目录>/<程序>.desktop，
    # 与下面的手工入口重名，导致 Wine 菜单里出现两个“企业微信”。
    # 统一清掉嵌套子树，只保留 Wine 顶层的“企业微信 / 卸载企业微信”。
    rm -rf "$APPS/wine/Programs"
    rm -f "$MENUS"/wine-Programs-*.menu
    rm -f "$DIRS"/wine-Programs*.directory

    # 把“卸载企业微信”快捷方式提到开始菜单根，避免 winemenubuilder 再生成嵌套子菜单
    STARTMENU="$PREFIX/drive_c/ProgramData/Microsoft/Windows/Start Menu"
    if [ -f "$STARTMENU/Programs/企业微信/卸载企业微信.lnk" ]; then
        mv -f "$STARTMENU/Programs/企业微信/卸载企业微信.lnk" \
              "$STARTMENU/卸载企业微信.lnk"
        rmdir "$STARTMENU/Programs/企业微信" "$STARTMENU/Programs" 2>/dev/null || true
    fi

    cat > "$DIRS/wine-wine.directory" <<'EOF'
[Desktop Entry]
Type=Directory
Name=Wine
Icon=wine
EOF
    cat > "$APPS/wine/企业微信.desktop" <<EOF
[Desktop Entry]
Name=企业微信
Exec=$LAUNCHER
Type=Application
StartupNotify=true
Icon=wecom
StartupWMClass=wxwork.exe
EOF
    cat > "$APPS/wine/卸载企业微信.desktop" <<EOF
[Desktop Entry]
Name=卸载企业微信
Exec=env WINEPREFIX="$PREFIX" wine uninstaller
Type=Application
Icon=wine-uninstaller
EOF
    # 每个入口一个 .menu，与 winemenubuilder 的产物同名同结构，
    # 避免两者合并时同一条目被 Include 两次
    for entry in "企业微信" "卸载企业微信"; do
        cat > "$MENUS/wine-$entry.menu" <<EOF
<!DOCTYPE Menu PUBLIC "-//freedesktop//DTD Menu 1.0//EN"
"http://www.freedesktop.org/standards/menu-spec/menu-1.0.dtd">
<Menu>
  <Name>Applications</Name>
  <Menu>
    <Name>wine-wine</Name>
    <Directory>wine-wine.directory</Directory>
    <Include><Filename>wine-$entry.desktop</Filename></Include>
  </Menu>
</Menu>
EOF
    done

    # 图标：安装器/winemenubuilder 通常会生成 AF03_WXWork.0.png
    ICON=$(find "$HOME/.local/share/icons" -name 'AF03_WXWork.0.png' 2>/dev/null | sort -V | tail -1)
    if [ -n "$ICON" ]; then
        mkdir -p "$HOME/.local/share/icons/hicolor/256x256/apps"
        cp -f "$ICON" "$HOME/.local/share/icons/hicolor/256x256/apps/wecom.png"
    fi

    command -v update-desktop-database >/dev/null && \
        update-desktop-database "$APPS" >/dev/null 2>&1 || true
    if command -v kbuildsycoca6 >/dev/null; then
        XDG_MENU_PREFIX=plasma- kbuildsycoca6 --noincremental >/dev/null 2>&1 || \
            warn "KDE 菜单缓存重建失败；重新登录桌面后即可看到入口。"
    fi
fi

if [ "$LAUNCH" -eq 1 ]; then
    # 原生 wineserver 下残留的临时 profile 会导致启动直接失败
    find "$PREFIX/drive_c/users" -maxdepth 4 -type d -name 'temp_profile_*' \
        -exec rm -rf {} + 2>/dev/null || true
    info "启动企业微信 ..."
    nohup "$LAUNCHER" >/tmp/wecom-run.log 2>&1 &
    sleep 45
    if pgrep -f 'WXWork\.exe' >/dev/null 2>&1; then
        info "企业微信主进程已启动。"
        if command -v xdotool >/dev/null; then
            if xdotool search --class wxwork >/dev/null 2>&1; then
                info "窗口已出现；首次登录请在手机端确认。"
            fi
        fi
    else
        warn "未检测到 WXWork.exe，请查看 /tmp/wecom-run.log"
    fi
fi

cat <<EOF

完成。

启动方式：
  $LAUNCHER
  或应用菜单中的“企业微信”

如菜单未刷新，重新登录桌面或执行：
  XDG_MENU_PREFIX=plasma- kbuildsycoca6 --noincremental

EOF
