#!/bin/bash
# 修复 Wine/CEF 下的中文显示：
#   1. 从系统 Noto CJK OTC 抽取单语言 OTF，改名为 Source Han Sans/Serif CN；
#   2. 安装到 Wine 前缀并导入字体注册表（HKLM Fonts / FontSubstitutes / FontLink）；
#   3. 安装 riched30，并设置 riched20=native,builtin（修聊天输入框中文方框）。
#
# 用法（用桌面用户运行，不要用 root）：
#   WINEPREFIX=$HOME/.wine-wecom ./setup-fonts.sh
#
# 依赖由 install.sh 的 ensure_deps 负责；本脚本只被 install.sh 调用。
# 单独运行前需先安装 python3-fonttools、fonts-noto-cjk、winetricks。
set -euo pipefail

DIR=$(cd "$(dirname "$0")" && pwd)
PREFIX="${WINEPREFIX:-$HOME/.wine-wecom}"
FONTS="$PREFIX/drive_c/windows/Fonts"

[ -d "$PREFIX/drive_c" ] || { echo "Wine 前缀不存在：$PREFIX" >&2; exit 1; }
command -v wine >/dev/null || { echo "找不到 wine" >&2; exit 1; }
[ -d "$FONTS" ] || { echo "找不到 $FONTS" >&2; exit 1; }

if [ "$(id -u)" -eq 0 ]; then
    echo "警告：建议用桌面用户运行，否则字体文件会归 root 所有。" >&2
fi

TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

python3 - "$TMP" <<'PY'
import os
import sys
from fontTools.ttLib import TTCollection

outdir = sys.argv[1]
jobs = [
    ('/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc',
     'Noto Sans CJK SC', 'Source Han Sans CN', 'Regular',
     'SourceHanSansCN-Regular.otf', 'SourceHanSansCN-Regular'),
    ('/usr/share/fonts/opentype/noto/NotoSansCJK-Bold.ttc',
     'Noto Sans CJK SC', 'Source Han Sans CN', 'Bold',
     'SourceHanSansCN-Bold.otf', 'SourceHanSansCN-Bold'),
    ('/usr/share/fonts/opentype/noto/NotoSerifCJK-Regular.ttc',
     'Noto Serif CJK SC', 'Source Han Serif CN', 'Regular',
     'SourceHanSerifCN-Regular.otf', 'SourceHanSerifCN-Regular'),
    ('/usr/share/fonts/opentype/noto/NotoSerifCJK-Bold.ttc',
     'Noto Serif CJK SC', 'Source Han Serif CN', 'Bold',
     'SourceHanSerifCN-Bold.otf', 'SourceHanSerifCN-Bold'),
]

for src, want, family, style, filename, psname in jobs:
    if not os.path.isfile(src):
        raise SystemExit(f'缺少字体集合：{src}')
    collection = TTCollection(src)
    chosen = None
    for font in collection.fonts:
        name = font['name']
        current = name.getDebugName(1)
        if current in (want, f'{want} {style}'):
            chosen = font
            break
    if chosen is None:
        raise SystemExit(f'{src} 中找不到 {want} {style}')
    name = chosen['name']
    for record in list(name.names):
        nid = record.nameID
        if nid in (1, 16):
            value = family
        elif nid == 2:
            value = style
        elif nid == 4:
            value = family if style == 'Regular' else f'{family} {style}'
        elif nid == 6:
            value = psname
        elif nid == 17:
            value = style
        elif nid == 3:
            value = f'{psname};{style};1.0'
        else:
            continue
        name.setName(value, nid, record.platformID, record.platEncID, record.langID)
    chosen.save(os.path.join(outdir, filename))
    print('generated', filename)
PY

install -m644 "$TMP"/SourceHanSansCN-*.otf "$TMP"/SourceHanSerifCN-*.otf "$FONTS"/
echo "已安装 OTF 字体到 $FONTS"

wine reg import "$DIR/fonts-install.reg"
wine reg import "$DIR/fonts-replacements.reg"

# 企业微信自带的 tencent_W7_subset0307.ttf（family: TencentSans W7）只有
# 117 个字形，不含 U+2026 省略号。预览截断时会显示成“□□□”。
# 把它替换成 Source Han Sans CN，省略号就恢复成正常的“...”。
for n in 'TencentSans W7'; do
    wine reg add 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\FontSubstitutes' /v "$n" /d 'Source Han Sans CN' /f >/dev/null
    wine reg add 'HKCU\Software\Wine\Fonts\Replacements' /v "$n" /d 'Source Han Sans CN' /f >/dev/null
done

# 符号/emoji 回退字体。Noto Color Emoji 是位图彩色字体，Wine 10 支持不好；
# 用带轮廓的 Symbola 更稳。
SYMBOL=/usr/share/fonts/truetype/ancient-scripts/Symbola_hint.ttf
if [ -f "$SYMBOL" ]; then
    install -m644 "$SYMBOL" "$FONTS/Symbola.ttf"
    wine reg add 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\Fonts' /v 'Symbola (TrueType)' /d 'Symbola.ttf' /f >/dev/null
    for n in 'Segoe UI Emoji' 'Segoe UI Symbol' 'Apple Color Emoji'; do
        wine reg add 'HKLM\Software\Microsoft\Windows NT\CurrentVersion\FontSubstitutes' /v "$n" /d 'Symbola' /f >/dev/null
        wine reg add 'HKCU\Software\Wine\Fonts\Replacements' /v "$n" /d 'Symbola' /f >/dev/null
    done
else
    echo "提示：未找到 Symbola，跳过 emoji/符号字体配置。" >&2
fi

if command -v winetricks >/dev/null; then
    WINETRICKS_DOWNLOADER="${WINETRICKS_DOWNLOADER:-curl}" winetricks -q riched30
fi
wine reg add 'HKCU\Software\Wine\DllOverrides' /v '*riched20' /d 'native,builtin' /f >/dev/null

echo "完成。重新启动企业微信生效。"
