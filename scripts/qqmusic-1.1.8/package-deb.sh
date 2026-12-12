#!/usr/bin/env bash
# Assemble a loong64 deb from the migrated app tree.
#   package-deb.sh <app-dir> <original-deb-root> <output-dir>
set -euo pipefail

APP_DIR=$(cd "$1" && pwd)
SRC_ROOT=$(cd "$2" && pwd)
OUT_DIR=$3
ROOT=$(cd "$(dirname "$0")" && pwd)
mkdir -p "$OUT_DIR"

PKG=$OUT_DIR/pkgroot
rm -rf "$PKG"
mkdir -p "$PKG/DEBIAN" "$PKG/opt" "$PKG/usr"
cp -a "$APP_DIR" "$PKG/opt/qqmusic"
chmod 4755 "$PKG/opt/qqmusic/chrome-sandbox"

# Desktop entry, icons and docs come from the official package.
cp -a "$SRC_ROOT/usr/." "$PKG/usr/"
DESKTOP=$PKG/usr/share/applications/qqmusic.desktop
# Electron sandboxing is unreliable in user namespaces on this target.
sed -i 's#^Exec=/opt/qqmusic/qqmusic %U#Exec=/opt/qqmusic/qqmusic --no-sandbox %U#' "$DESKTOP"

cat > "$PKG/DEBIAN/control" <<'CONTROL'
Package: qqmusic
Version: 1.1.8+loong64.2
Architecture: loong64
Maintainer: local loong64 port <noreply@localhost>
Installed-Size: 300000
Depends: xdg-utils, libgtk-3-0t64, libnss3, libasound2t64, libxss1, libxtst6, libatspi2.0-0t64, libuuid1, libsecret-1-0, libnotify4, libgbm1, libnspr4, libdbus-1-3, libexpat1, libcups2t64, libdrm2, libxkbcommon0, libxcomposite1, libxdamage1, libxrandr2, libatk-bridge2.0-0t64, libxcb1, libx11-xcb1, libcairo2, libpango-1.0-0, libglib2.0-0t64, libx11-6, libxext6, libxfixes3, zlib1g, libgcc-s1, libayatana-appindicator3-1
Section: sound
Priority: optional
Description: Tencent QQMusic 1.1.8 (native LoongArch port based on Electron 22)
 Tencent QQMusic desktop client, repacked from the official amd64 deb
 with decrypted application sources and a native loong64 Electron 22 runtime.
CONTROL

cat > "$PKG/DEBIAN/postinst" <<'POSTINST'
#!/bin/bash
ln -sf '/opt/qqmusic/qqmusic' '/usr/bin/qqmusic'
chmod 4755 '/opt/qqmusic/chrome-sandbox' || true
update-desktop-database /usr/share/applications || true
POSTINST
cat > "$PKG/DEBIAN/postrm" <<'POSTRM'
#!/bin/bash
rm -f '/usr/bin/qqmusic'
POSTRM
chmod 755 "$PKG/DEBIAN/postinst" "$PKG/DEBIAN/postrm"

# Architecture assertions: every ELF in the package must be LoongArch.
if find "$PKG" -type f -exec sh -c 'file -b "$1" | grep -q ELF && file -b "$1" | grep -qv LoongArch' _ {} \; | grep -q .; then
  echo "error: non-LoongArch ELF found in package" >&2
  exit 1
fi

DEB="$OUT_DIR/qqmusic_1.1.8+loong64.2_loong64.deb"
dpkg-deb --build --root-owner-group "$PKG" "$DEB" >/dev/null
echo "built $DEB"
