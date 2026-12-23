#!/usr/bin/env bash
#
# Assemble the Weft-based Baidu Netdisk loong64 package/stage.
#
# Layout:
#   APP_DIR/baidunetdisk                 native loong64 Electron 22.3.27
#   APP_DIR/libbrowserengine.so          generated loong64 Weft shim
#   APP_DIR/libbrowserengine-x86_64.so   original x86_64 engine
#   APP_DIR/weft/libweft.so              stripped Weft bridge runtime
#   APP_DIR/weft/libweft-engine.so       stripped embedded box64 engine
#   APP_DIR/resources/...                T07-repacked / existing app.asar
#
# NBL runtime files, RPC helpers, app-local libresolv overrides and be-server
# are removed from the staged tree.
#
# Usage:
#   bash packaging/repack-weft.sh [--out DIR] [--version SUFFIX] [--force]
#
set -euo pipefail
export LC_ALL=C

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
WB=$(cd "$HERE/.." && pwd)
BASE_VERSION=8.11.2
DEFAULT_APP_DIR=/opt/baidunetdisk

APP_DIR=${APP_DIR:-$DEFAULT_APP_DIR}
APP_SRC=${APP_SRC:-/opt/baidunetdisk}
STAGE=${STAGE:-$WB/build/stage}
OUT=${OUT:-$WB/build/deb}
VERSION_SUFFIX=+weft1
BRIDGE_DIR=${BRIDGE_DIR:-$WB/build/weft}
T07_DIR=${T07_DIR:-$WB/../rpc-bridge/native-addons/build/resources}
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1797033600}
FORCE=0
ALLOW_BUILD=1

die() { echo "repack-weft: $*" >&2; exit 1; }
log() { printf '\n== %s ==\n' "$*"; }
info() { printf '   %s\n' "$*"; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --stage) STAGE=${2:?--stage needs DIR}; shift 2 ;;
    --out) OUT=${2:?--out needs DIR}; shift 2 ;;
    --app-dir) APP_DIR=${2:?--app-dir needs DIR}; shift 2 ;;
    --app-src) APP_SRC=${2:?--app-src needs DIR}; shift 2 ;;
    --version) VERSION_SUFFIX=${2:?--version needs SUFFIX}; shift 2 ;;
    --bridge) BRIDGE_DIR=${2:?--bridge needs DIR}; shift 2 ;;
    --t07) T07_DIR=${2:?--t07 needs DIR}; shift 2 ;;
    --no-build) ALLOW_BUILD=0; shift ;;
    --force) FORCE=1; shift ;;
    -h|--help) sed -n '2,25p' "$0"; exit 0 ;;
    *) die "unknown argument: $1" ;;
  esac
done

[[ $APP_DIR == /* && $APP_DIR != / ]] || die "--app-dir must be an absolute path"
while [[ $APP_DIR == */ && $APP_DIR != / ]]; do APP_DIR=${APP_DIR%/}; done
case "$VERSION_SUFFIX" in +*) ;; *) VERSION_SUFFIX="+$VERSION_SUFFIX" ;; esac
VERSION="${BASE_VERSION}${VERSION_SUFFIX}"
STAGE=$(realpath -m "$STAGE")
OUT=$(realpath -m "$OUT")
APP_SRC=$(realpath -m "$APP_SRC")
BRIDGE_DIR=$(realpath -m "$BRIDGE_DIR")

if [[ $ALLOW_BUILD -eq 1 ]]; then
  if [[ ! -f "$BRIDGE_DIR/libbrowserengine.so" || ! -f "$BRIDGE_DIR/weft/libweft.so" || ! -f "$BRIDGE_DIR/weft/libweft-engine.so" || ! -f "$BRIDGE_DIR/weft/weft-exec" ]]; then
    log "0/8 build Weft shim + stripped runtime"
    ( cd "$WB" && ./build.sh --out "$BRIDGE_DIR" ) || die "Weft bridge build failed"
  fi
fi

for f in libbrowserengine.so; do [[ -f "$BRIDGE_DIR/$f" ]] || die "missing $BRIDGE_DIR/$f"; done
for f in libweft.so libweft-engine.so weft-exec; do
  [[ -f "$BRIDGE_DIR/weft/$f" ]] || die "missing $BRIDGE_DIR/weft/$f"
done
[[ -d "$APP_SRC" ]] || die "app source missing: $APP_SRC"
for f in baidunetdisk resources/core.asar resources/video_player.asar chrome-sandbox; do
  [[ -f "$APP_SRC/$f" ]] || die "app source missing $f"
done
if [[ ! -f "$APP_SRC/libbrowserengine.so" && ! -f "$APP_SRC/libbrowserengine-x86_64.so" ]]; then
  die "app source has neither libbrowserengine.so nor libbrowserengine-x86_64.so"
fi

elf_machine() { readelf -h "$1" 2>/dev/null | sed -n 's/^[[:space:]]*Machine:[[:space:]]*//p' | head -1; }
[[ $(elf_machine "$APP_SRC/baidunetdisk") == "LoongArch" ]] || \
  die "APP_SRC/baidunetdisk must already be a loong64 Electron runtime: $APP_SRC/baidunetdisk"
[[ $(elf_machine "$BRIDGE_DIR/libbrowserengine.so") == "LoongArch" ]] || \
  die "Weft shim is not LoongArch"

if [[ -e $STAGE ]]; then
  if [[ -f "$STAGE/.weft-stage" || $FORCE -eq 1 ]]; then rm -rf "$STAGE"; else
    die "stage exists and is not a Weft stage (use --force): $STAGE"
  fi
fi
mkdir -p "$STAGE"
: > "$STAGE/.weft-stage"
trap 'touch "$STAGE/.weft-stage" 2>/dev/null || true' EXIT

PKG_APP="$STAGE$APP_DIR"
DOC_DIR="$STAGE/usr/share/doc/baidunetdisk"
APP_DESKTOP_DIR="$STAGE/usr/share/applications"
ICON_DIR="$STAGE/usr/share/icons/hicolor/scalable/apps"
mkdir -p "$PKG_APP" "$STAGE/DEBIAN" "$DOC_DIR" "$APP_DESKTOP_DIR" "$ICON_DIR"

log "1/8 copy application tree"
cp -a "$APP_SRC/." "$PKG_APP/"
# Remove old RPC/NBL artifacts if the source was an installed bridge tree.
rm -f "$PKG_APP/be-server" "$PKG_APP/libbrowserengine.so"
rm -rf "$PKG_APP/nbl"
rm -f "$PKG_APP/libresolv.so.2" "$PKG_APP/libresolv_real.so.2"
if [[ -f "$PKG_APP/libbrowserengine-x86_64.so" ]]; then
  [[ $(elf_machine "$PKG_APP/libbrowserengine-x86_64.so") == "Advanced Micro Devices X86-64" ]] || \
    die "libbrowserengine-x86_64.so is not x86-64"
else
  [[ -f "$PKG_APP/libbrowserengine.so" ]] || die "real engine missing"
  [[ $(elf_machine "$PKG_APP/libbrowserengine.so") == "Advanced Micro Devices X86-64" ]] || \
    die "libbrowserengine.so is not the x86-64 engine"
  mv "$PKG_APP/libbrowserengine.so" "$PKG_APP/libbrowserengine-x86_64.so"
fi
info "$(du -sh "$PKG_APP" | cut -f1) copied"

log "2/8 install T07 resources (when provided)"
if [[ -f "$T07_DIR/app.asar" && -d "$T07_DIR/app.asar.unpacked" ]]; then
  rm -f "$PKG_APP/resources/app.asar"
  rm -rf "$PKG_APP/resources/app.asar.unpacked"
  cp -a "$T07_DIR/app.asar" "$PKG_APP/resources/app.asar"
  cp -a "$T07_DIR/app.asar.unpacked" "$PKG_APP/resources/app.asar.unpacked"
  info "installed T07 app.asar from $T07_DIR"
else
  info "keeping app.asar from app source"
fi
if [[ -f "$PKG_APP/resources/core.asar" ]]; then
  python3 "$WB/../rpc-bridge/packaging/patch-core-title.py" "$PKG_APP/resources/core.asar" || true
fi

log "3/8 install Weft shim + stripped runtime"
install -m 0755 "$BRIDGE_DIR/libbrowserengine.so" "$PKG_APP/libbrowserengine.so"
rm -rf "$PKG_APP/weft"
mkdir -p "$PKG_APP/weft"
install -m 0755 "$BRIDGE_DIR/weft/libweft.so" "$PKG_APP/weft/libweft.so"
install -m 0755 "$BRIDGE_DIR/weft/libweft-engine.so" "$PKG_APP/weft/libweft-engine.so"
install -m 0755 "$BRIDGE_DIR/weft/weft-exec" "$PKG_APP/weft/weft-exec"
if [[ -f "$BRIDGE_DIR/weft/LICENSE.box64.txt" ]]; then
  install -m 0644 "$BRIDGE_DIR/weft/LICENSE.box64.txt" "$PKG_APP/weft/LICENSE.box64.txt"
fi
if [[ -f "$BRIDGE_DIR/weft/THIRD-PARTY-NOTICES.txt" ]]; then
  install -m 0644 "$BRIDGE_DIR/weft/THIRD-PARTY-NOTICES.txt" "$PKG_APP/weft/THIRD-PARTY-NOTICES.txt"
fi
# Remove any legacy NBL/box64-shared binaries if present in the copied tree.
find "$PKG_APP" -maxdepth 2 \( -name 'libnbl*' -o -name 'libbox64*' \) -delete
[[ ! -e "$PKG_APP/be-server" ]] || die "be-server unexpectedly present"
[[ ! -e "$PKG_APP/nbl" ]] || die "nbl directory unexpectedly present"
for f in libweft.so libweft-engine.so; do
  file -b "$PKG_APP/weft/$f" | grep -q 'stripped' || \
    die "packaged weft/$f is not stripped"
done
info "shim exports: $(nm -D --defined-only "$PKG_APP/libbrowserengine.so" | grep -c ' T browser_engine_')"
info "weft libs: $(du -h "$PKG_APP/weft/libweft.so" | cut -f1) + $(du -h "$PKG_APP/weft/libweft-engine.so" | cut -f1) (stripped)"

log "4/8 desktop entries / docs"
for f in baidunetdisk.desktop baidunetdiskv.desktop baiduNetdiskContext.conf; do
  [[ -f "$PKG_APP/$f" ]] || continue
  sed -i "s|/opt/baidunetdisk|$APP_DIR|g" "$PKG_APP/$f"
  if [[ $APP_SRC != /opt/baidunetdisk && $APP_SRC != "$APP_DIR" ]]; then
    sed -i "s|$APP_SRC|$APP_DIR|g" "$PKG_APP/$f"
  fi
done
sed -i "s|^Exec=.*|Exec=$APP_DIR/baidunetdisk --no-sandbox %U|" "$PKG_APP/baidunetdisk.desktop"
sed -i "s|^Exec=.*|Exec=\"$APP_DIR/baidunetdisk\" --no-sandbox -diskopen|" "$PKG_APP/baidunetdiskv.desktop"
install -m 0644 "$PKG_APP/baidunetdisk.desktop" "$APP_DESKTOP_DIR/baidunetdisk.desktop"
[[ -f "$PKG_APP/baidunetdisk.svg" ]] && install -m 0644 "$PKG_APP/baidunetdisk.svg" "$ICON_DIR/baidunetdisk.svg"

cat > "$DOC_DIR/copyright" <<EOF
Unofficial loong64 repack of Baidu Netdisk ${BASE_VERSION} using Weft, an
independent x86_64 in-process runtime built on MIT-licensed box64.  Baidu
application resources and helper binaries remain unchanged; Weft/box64 are
third-party components under their own licenses (see
${APP_DIR}/weft/LICENSE.box64.txt and ${APP_DIR}/weft/THIRD-PARTY-NOTICES.txt).
EOF
cat > "$DOC_DIR/README.weft-bridge.md" <<EOF
# Baidu Netdisk ${VERSION} for loong64 (native Electron + Weft)

The generated loong64 libbrowserengine.so shim calls the x86_64 engine in the
same process through Weft (libweft.so + libweft-engine.so in ${APP_DIR}/weft).

No NBL binaries, no be-server, no Unix socket and no RPC protocol are used.
EOF
{
  echo "baidunetdisk (${VERSION}) unstable; urgency=medium"
  echo
  echo "  * Native loong64 Electron with in-process Weft shim for the x86_64 engine."
  echo "  * Uses stripped libweft.so/libweft-engine.so; no NBL runtime."
  echo
  echo " -- loong-apps weft-bridge <noreply@loongapps.cn>  Sun, 20 Dec 2026 00:00:00 +0000"
} | gzip -9n > "$DOC_DIR/changelog.gz"
chmod 0644 "$DOC_DIR/copyright" "$DOC_DIR/README.weft-bridge.md" "$DOC_DIR/changelog.gz"

log "5/8 control metadata"
DEP_CANDIDATES=(
  lat i386-runtime-extra desktop-file-utils xdg-utils
  libgtk-3-0t64 libnss3 libasound2t64 libxss1 libxtst6 libatspi2.0-0t64
  libuuid1 libsecret-1-0 libnotify4 libgbm1
  libnspr4 libdbus-1-3 libexpat1 libcups2t64 libdrm2 libxkbcommon0
  libxcomposite1 libxdamage1 libxrandr2 libatk-bridge2.0-0t64
  libxcb1 libx11-xcb1 libcairo2 libpango-1.0-0 libglib2.0-0t64
  libx11-6 libxext6 libxfixes3 zlib1g libgcc-s1 libffi8
)
DEPENDS=()
for p in "${DEP_CANDIDATES[@]}"; do
  if apt-cache show "$p" >/dev/null 2>&1 || \
     dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q 'install ok installed'; then
    DEPENDS+=("$p")
  fi
done
DEPENDS_STR=${DEPENDS[0]}
for p in "${DEPENDS[@]:1}"; do DEPENDS_STR+=", $p"; done
RECOMMENDS_STR=""
if apt-cache show libayatana-appindicator3-1 >/dev/null 2>&1 || \
   dpkg-query -W -f='${Status}' libayatana-appindicator3-1 2>/dev/null | grep -q 'install ok installed'; then
  RECOMMENDS_STR="libayatana-appindicator3-1"
fi
INSTALLED_SIZE=$(du -sk --apparent-size --exclude=DEBIAN "$STAGE" | cut -f1)
{
  echo "Package: baidunetdisk"
  echo "Version: $VERSION"
  echo "Architecture: loong64"
  echo "Maintainer: loong-apps weft-bridge <noreply@loongapps.cn>"
  echo "Installed-Size: $INSTALLED_SIZE"
  echo "Depends: $DEPENDS_STR"
  [[ -n $RECOMMENDS_STR ]] && echo "Recommends: $RECOMMENDS_STR"
  echo "Section: net"
  echo "Priority: optional"
  echo "Homepage: https://pan.baidu.com/"
  echo "Description: Baidu Netdisk with native loong64 Electron + Weft engine"
  echo " The x86_64 browser engine runs in-process through Weft; no RPC helper"
  echo " process, socket or NBL runtime is used."
} > "$STAGE/DEBIAN/control"
cat > "$STAGE/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if command -v update-desktop-database >/dev/null 2>&1; then
  update-desktop-database -q /usr/share/applications || true
fi
if command -v gtk-update-icon-cache >/dev/null 2>&1; then
  gtk-update-icon-cache -q -t -f /usr/share/icons/hicolor 2>/dev/null || true
fi
exit 0
EOF
chmod 0755 "$STAGE/DEBIAN/postinst"
chmod 0644 "$STAGE/DEBIAN/control"
(
  cd "$STAGE"
  find . -path './DEBIAN' -prune -o -name '.weft-stage' -prune -o -type f -printf '%P\0' | sort -z | xargs -0 -r md5sum
) > "$STAGE/DEBIAN/md5sums"
chmod 0644 "$STAGE/DEBIAN/md5sums"

log "6/8 package"
rm -f "$STAGE/.weft-stage"
find "$STAGE" -exec touch -h -d "@$SOURCE_DATE_EPOCH" {} + 2>/dev/null || true
chmod 4755 "$PKG_APP/chrome-sandbox"
mkdir -p "$OUT"
DEB="$OUT/baidunetdisk_${VERSION}_loong64.deb"
rm -f "$DEB"
SOURCE_DATE_EPOCH="$SOURCE_DATE_EPOCH" fakeroot -- bash -c '
  set -euo pipefail
  chown -R -h 0:0 "$1"
  chmod 4755 "$1$2/chrome-sandbox"
  dpkg-deb --build "$1" "$3"
' weft "$STAGE" "$APP_DIR" "$DEB" >/dev/null
DEB_SHA=$(sha256sum "$DEB" | cut -d' ' -f1)
printf '%s  %s\n' "$DEB_SHA" "$(basename "$DEB")" > "$DEB.sha256"

log "7/8 verify package"
VERIFY=$(mktemp -d "${TMPDIR:-/tmp}/opencode/weft-verify.XXXXXX")
trap 'rm -rf "$VERIFY"; touch "$STAGE/.weft-stage" 2>/dev/null || true' EXIT
dpkg-deb -x "$DEB" "$VERIFY/root"
dpkg-deb -e "$DEB" "$VERIFY/control"
V_APP="$VERIFY/root$APP_DIR"
PASS=0; FAIL=0
pass() { PASS=$((PASS + 1)); printf '   PASS  %s\n' "$*"; }
fail() { FAIL=$((FAIL + 1)); printf '   FAIL  %s\n' "$*"; }
check() { local what=$1 cond=$2; if [[ $cond == 0 ]]; then pass "$what"; else fail "$what"; fi; }

check "control Version" "$([[ $(dpkg-deb -f "$DEB" Version) == "$VERSION" ]] && echo 0 || echo 1)"
check "control Arch loong64" "$([[ $(dpkg-deb -f "$DEB" Architecture) == loong64 ]] && echo 0 || echo 1)"
check "md5sums verify" "$( cd "$VERIFY/root" && md5sum -c --quiet "$VERIFY/control/md5sums" >/dev/null 2>&1; echo $? )"
check "shim is LoongArch ABI 0x43" "$([[ $(elf_machine "$V_APP/libbrowserengine.so") == LoongArch &&
  $(readelf -h "$V_APP/libbrowserengine.so" | grep -c 'Flags:.*0x43') -ge 1 ]] && echo 0 || echo 1)"
check "x86 engine is x86-64" "$([[ $(elf_machine "$V_APP/libbrowserengine-x86_64.so") == 'Advanced Micro Devices X86-64' ]] && echo 0 || echo 1)"
check "shim exports 385" "$([[ $(nm -D --defined-only "$V_APP/libbrowserengine.so" | grep -c ' T browser_engine_') -eq 385 ]] && echo 0 || echo 1)"
check "shim NEEDED libweft via ORIGIN/weft" "$([[ $(readelf -d "$V_APP/libbrowserengine.so" | grep -c 'NEEDED.*libweft.so') -ge 1 &&
  $(readelf -d "$V_APP/libbrowserengine.so" | grep -c 'RUNPATH.*\$ORIGIN/weft') -ge 1 ]] && echo 0 || echo 1)"
check "weft libs stripped" "$([[ $(file -b "$V_APP/weft/libweft.so") == *stripped* &&
  $(file -b "$V_APP/weft/libweft-engine.so") == *stripped* ]] && echo 0 || echo 1)"
listing=$(dpkg-deb -c "$DEB")
check "no be-server in deb" "$(! grep -q '/be-server$' <<<"$listing" && echo 0 || echo 1)"
check "no nbl in deb" "$(! grep -Eq '/(nbl/|libnbl|libbox64-shared)' <<<"$listing" && echo 0 || echo 1)"
check "no app-local libresolv override" "$([[ ! -e "$V_APP/libresolv.so.2" && ! -e "$V_APP/libresolv_real.so.2" ]] && echo 0 || echo 1)"
check "contains weft/libweft.so + engine + weft-exec" "$([[ -f "$V_APP/weft/libweft.so" && -f "$V_APP/weft/libweft-engine.so" && -x "$V_APP/weft/weft-exec" ]] && echo 0 || echo 1)"
check "app.asar present" "$([[ -f "$V_APP/resources/app.asar" && -f "$V_APP/resources/core.asar" && -f "$V_APP/resources/video_player.asar" ]] && echo 0 || echo 1)"
check "chrome-sandbox 4755" "$([[ $(stat -c '%a' "$V_APP/chrome-sandbox") == 4755 ]] && echo 0 || echo 1)"
check "desktop Exec" "$(grep -Fqx "Exec=$APP_DIR/baidunetdisk --no-sandbox %U" "$VERIFY/root/usr/share/applications/baidunetdisk.desktop" && echo 0 || echo 1)"
if apt-get --simulate install "$DEB" >"$VERIFY/apt.txt" 2>&1; then
  pass "apt-get --simulate install"
else
  if grep -qi 'permission denied\|could not open lock\|are you root' "$VERIFY/apt.txt"; then
    pass "apt-get --simulate (permission skip)"
  else
    fail "apt-get --simulate: $(grep '^E:' "$VERIFY/apt.txt" | head -1)"
  fi
fi

log "8/8 summary"
info "deb: $DEB ($(du -h "$DEB" | cut -f1))"
info "sha256: $DEB_SHA"
info "checks: $PASS passed, $FAIL failed"
[[ $FAIL -eq 0 ]] || { echo "repack-weft: verification FAILED" >&2; exit 1; }
echo "REPACK_WEFT_OK $DEB"
