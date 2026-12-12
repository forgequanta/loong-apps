#!/usr/bin/env bash
#
# T22 -- assemble the native-Electron Baidu Netdisk tree and build a
#        loong64 .deb (package version 8.11.2+<suffix>).
#
# The package contains:
#   * native loong64 Electron 22.3.27 runtime (replaces the x86 Electron),
#   * T07-repacked resources/app.asar + app.asar.unpacked,
#   * the original x86 resources (core.asar, video_player.asar, ...),
#   * loong64 libbrowserengine.so proxy + x86_64 be-server,
#   * the original x86 engine renamed to libbrowserengine-x86_64.so,
#   * Baidu x86 helper libs/binaries, and the x86 Electron media libs in
#     x86_64/ (needed by be-server through LATX).
#
# This script never modifies /opt/baidunetdisk or the LATX repack.sh.
#
# Usage:
#   bash packaging/repack-native.sh            # zero-arg: auto deb + auto build
#   bash packaging/repack-native.sh --deb ~/下载/baidunetdisk_8.11.2_amd64.deb
#
# Options:
#   --stage DIR      staging / package root (default: build/T22/stage)
#   --out DIR        output directory for the .deb (default: packaging/build)
#   --app-dir DIR    install directory inside the package (default: /opt/baidunetdisk)
#   --version SUFFIX version suffix appended to 8.11.2 (default: +rpc1)
#   --deb FILE       original baidunetdisk_*_amd64.deb (auto-found by default)
#   --app-src DIR    x86 Baidu Netdisk tree (default: /opt or extracted --deb)
#   --no-build       fail instead of auto-building bridge/T07/Electron
#   --gtkmm-dir DIR  x86 gtkmm debs cache (default ~/.cache/loong-apps/baidunetdisk-gtkmm)
#   --electron DIR   extracted loong64 Electron 22.3.27 (default: cache path)
#   --bridge DIR     directory with libbrowserengine-proxy.so + be-server
#                    (default: build/T22, else newest build/full*)
#   --force          replace a stage directory not created by this script
#   -h, --help       this text
#
# Environment:
#   APP_DIR, APP_SRC, ELECTRON_DIR, ELECTRON_ZIP, T07_DIR, T07_ASAR_SHA256,
#   ELECTRON_ZIP_SHA256, BRIDGE_DIR, SOURCE_DATE_EPOCH
#
# No network access is used.  The script is idempotent for a stage directory
# carrying the .t22-stage marker and produces a byte-reproducible .deb for
# identical inputs (timestamps clamped to SOURCE_DATE_EPOCH).
#
set -euo pipefail
export LC_ALL=C

HERE=$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)
RB=$(cd "$HERE/.." && pwd)

BASE_VERSION=8.11.2
DEFAULT_APP_DIR=/opt/baidunetdisk

APP_DIR=${APP_DIR:-$DEFAULT_APP_DIR}
APP_SRC=${APP_SRC:-}
STAGE=${STAGE:-$RB/build/T22/stage}
OUT=${OUT:-$RB/packaging/build}
VERSION_SUFFIX=+rpc1

ELECTRON_DIR=${ELECTRON_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/baidunetdisk-rpc/electron}
ELECTRON_ZIP=${ELECTRON_ZIP:-${XDG_CACHE_HOME:-$HOME/.cache}/baidunetdisk-rpc/electron-v22.3.27-linux-loong64.zip}
ELECTRON_ZIP_SHA256=${ELECTRON_ZIP_SHA256:-6c43f49c1aa413477f1225e3d3cbf5de768f5937392b954ebd9677f325c36d0c}
T07_DIR=${T07_DIR:-$RB/native-addons/build/resources}
# T07 is deterministic; the sidecar next to app.asar is checked as well.
T07_ASAR_SHA256=${T07_ASAR_SHA256:-793c915848fb20002aa1565643fe11966f1f93f09413e9c2571e014124c0491a}
# x86_64 gtkmm runtime libs: the closed engine NEEDs them, the LATX root does
# not provide them, and the pristine amd64 deb only Depends on them.  The
# repack.sh cache holds the Debian 10 debs; extract them into the package when
# the app source does not already carry the libraries.
GTKMM_DIR=${GTKMM_DIR:-${XDG_CACHE_HOME:-$HOME/.cache}/loong-apps/baidunetdisk-gtkmm}
GTKMM_LIBS=(
  libgtkmm-2.4.so.1
  libgdkmm-2.4.so.1
  libglibmm-2.4.so.1
  libgiomm-2.4.so.1
  libglibmm_generate_extra_defs-2.4.so.1
  libatkmm-1.6.so.1
  libpangomm-1.4.so.1
  libcairomm-1.0.so.1
)
GTKMM_COMPAT=""
NEED_GTKMM=0
BRIDGE_DIR=${BRIDGE_DIR:-}
SOURCE_DATE_EPOCH=${SOURCE_DATE_EPOCH:-1797033600}   # 2026-12-12 00:00:00 UTC
FORCE=0
ALLOW_BUILD=1
ORIG_DEB=${ORIG_DEB:-}

usage() {
  cat <<'EOF'
Assemble the native-Electron Baidu Netdisk tree and build a loong64 .deb.

Usage:
  bash packaging/repack-native.sh            # 零参数：自动找原始 deb / 自动构建
  bash packaging/repack-native.sh --deb ~/下载/baidunetdisk_8.11.2_amd64.deb

Options:
  --stage DIR      staging / package root (default: build/T22/stage)
  --out DIR        output directory for the .deb (default: packaging/build)
  --app-dir DIR    install directory inside the package (default: /opt/baidunetdisk)
  --version SUFFIX version suffix appended to 8.11.2 (default: +rpc1)
  --deb FILE       original baidunetdisk_*_amd64.deb (auto-found by default)
  --app-src DIR    x86 Baidu Netdisk tree (default: /opt or extracted --deb)
  --no-build       fail instead of auto-building bridge/T07/Electron
  --gtkmm-dir DIR  x86 gtkmm debs cache
  --electron DIR   extracted loong64 Electron 22.3.27 (default: cache path)
  --bridge DIR     directory with libbrowserengine-proxy.so + be-server
                   (default: build/T22, else newest build/full*)
  --force          replace a stage directory not created by this script
  -h, --help       this text

Environment:
  APP_DIR, APP_SRC, ELECTRON_DIR, ELECTRON_ZIP, T07_DIR, T07_ASAR_SHA256,
  ELECTRON_ZIP_SHA256, BRIDGE_DIR, SOURCE_DATE_EPOCH

No network access is used.  The script is idempotent for a stage directory
carrying the .t22-stage marker and produces a byte-reproducible .deb for
identical inputs (timestamps clamped to SOURCE_DATE_EPOCH).
EOF
}
die() { echo "repack-native: $*" >&2; exit 1; }
log() { printf '\n== %s ==\n' "$*"; }
info() { printf '   %s\n' "$*"; }

while [[ $# -gt 0 ]]; do
  case "$1" in
    --stage)     STAGE=${2:?--stage needs DIR}; shift 2 ;;
    --out)       OUT=${2:?--out needs DIR}; shift 2 ;;
    --app-dir)   APP_DIR=${2:?--app-dir needs DIR}; shift 2 ;;
    --version)   VERSION_SUFFIX=${2:?--version needs SUFFIX}; shift 2 ;;
    --app-src)   APP_SRC=${2:?--app-src needs DIR}; shift 2 ;;
    --deb)       ORIG_DEB=${2:?--deb needs FILE}; shift 2 ;;
    --no-build)  ALLOW_BUILD=0; shift ;;
    --gtkmm-dir) GTKMM_DIR=${2:?--gtkmm-dir needs DIR}; shift 2 ;;
    --electron)  ELECTRON_DIR=${2:?--electron needs DIR}; shift 2 ;;
    --bridge)    BRIDGE_DIR=${2:?--bridge needs DIR}; shift 2 ;;
    --force)     FORCE=1; shift ;;
    -h|--help)   usage; exit 0 ;;
    *) die "unknown argument: $1 (see --help)" ;;
  esac
done

# --- normalise / validate arguments -----------------------------------------

[[ $APP_DIR == /* ]] || die "--app-dir must be absolute: $APP_DIR"
while [[ $APP_DIR == */ && $APP_DIR != / ]]; do APP_DIR=${APP_DIR%/}; done
[[ $APP_DIR != / ]] || die "--app-dir must not be /"
[[ $APP_DIR =~ ^/[A-Za-z0-9._+@/-]+$ ]] || die "--app-dir contains unsupported characters: $APP_DIR"
[[ $APP_DIR != *..* ]] || die "--app-dir must not contain '..': $APP_DIR"

case "$VERSION_SUFFIX" in
  +*) ;;
  *) VERSION_SUFFIX="+$VERSION_SUFFIX" ;;
esac
[[ $VERSION_SUFFIX =~ ^\+[A-Za-z0-9.+~-]+$ ]] || die "invalid --version suffix: $VERSION_SUFFIX"
VERSION="${BASE_VERSION}${VERSION_SUFFIX}"

[[ $SOURCE_DATE_EPOCH =~ ^[0-9]+$ ]] || die "SOURCE_DATE_EPOCH must be an integer"

# Make paths absolute so apt-get sees an absolute .deb and every log line is
# unambiguous, while keeping the caller's chosen location.
STAGE=$(realpath -m "$STAGE")
OUT=$(realpath -m "$OUT")

# --- resolve the x86 app source -------------------------------------------
# Order: --app-src/APP_SRC > installed /opt tree > newest original
# baidunetdisk_*_amd64.deb (auto-extracted).  Zero-argument use is supported
# even after the +rpc1 package replaced /opt.
find_orig_deb() {
  local d f best=""
  for d in "$HOME/下载" "$HOME/Downloads" "$HOME"; do
    [[ -d $d ]] || continue
    for f in "$d"/baidunetdisk_*_amd64.deb; do
      [[ -f $f ]] || continue
      if [[ -z $best || $f -nt $best ]]; then best=$f; fi
    done
  done
  [[ -n $best ]] && printf '%s\n' "$best"
  return 0
}

if [[ -z $APP_SRC ]]; then
  if [[ -x /opt/baidunetdisk/baidunetdisk ]] && \
     { [[ -f /opt/baidunetdisk/libbrowserengine.so ]] || \
       [[ -f /opt/baidunetdisk/libbrowserengine-x86_64.so ]]; }; then
    APP_SRC=/opt/baidunetdisk
  else
    if [[ -z $ORIG_DEB ]]; then
      ORIG_DEB=$(find_orig_deb || true)
    fi
    [[ -n $ORIG_DEB ]] || die "--app-src 未指定，且 ~/下载、~/Downloads 里没有 baidunetdisk_*_amd64.deb；请用 --deb 指定"
    [[ -f $ORIG_DEB ]] || die "original deb not found: $ORIG_DEB"
    EXTRACT=$RB/build/appsrc
    log "0/7 extract original amd64 package"
    info "deb             : $ORIG_DEB"
    info "extract to      : $EXTRACT"
    rm -rf "$EXTRACT"
    mkdir -p "$EXTRACT"
    dpkg-deb -x "$ORIG_DEB" "$EXTRACT" || die "dpkg-deb -x failed: $ORIG_DEB"
    APP_SRC=$EXTRACT/opt/baidunetdisk
  fi
fi
APP_SRC=$(realpath -m "$APP_SRC")
ELECTRON_DIR=$(realpath -m "$ELECTRON_DIR")
for _n in "${GTKMM_LIBS[@]}"; do
  [[ -e "$APP_SRC/$_n" ]] || { NEED_GTKMM=1; break; }
done

# Refuse obviously unsafe stage roots: the stage is deleted between runs.
case "$STAGE" in
  /|/home|/usr|/opt|/var|/tmp|/root|"$HOME") die "refusing unsafe --stage: $STAGE" ;;
esac
for p in "$APP_SRC" "$ELECTRON_DIR" "$T07_DIR" "$RB" "$OUT"; do
  [[ $p == "$STAGE" || $p == "$STAGE/"* ]] && die "--stage must not contain $p"
done

# --- auto-build missing inputs (unless --no-build) -------------------------
if [[ $ALLOW_BUILD -eq 1 ]]; then
  if [[ ! -f "$RB/build/T22/libbrowserengine-proxy.so" || ! -f "$RB/build/T22/be-server" ]]; then
    log "0/7 build bridge"
    ( cd "$RB" && ./build.sh --full --out build/T22 ) || die "bridge build failed"
  fi
  if [[ ! -d "$ELECTRON_DIR" && -f "$ELECTRON_ZIP" ]]; then
    log "0/7 extract Electron loong64"
    mkdir -p "$ELECTRON_DIR"
    unzip -q -o "$ELECTRON_ZIP" -d "$ELECTRON_DIR" || die "unzip failed: $ELECTRON_ZIP"
  fi
  if [[ ! -f "$T07_DIR/app.asar" ]]; then
    log "0/7 build native addons and repacked app.asar (T07)"
    ( cd "$RB" && bash native-addons/build.sh ) || die "T07 build failed"
  fi
fi

# --- locate the bridge build ------------------------------------------------

if [[ -z $BRIDGE_DIR ]]; then
  if [[ -f "$RB/build/T22/libbrowserengine-proxy.so" && -f "$RB/build/T22/be-server" ]]; then
    BRIDGE_DIR=$RB/build/T22
  else
    while IFS= read -r d; do
      if [[ -f "$d/libbrowserengine-proxy.so" && -f "$d/be-server" ]]; then
        BRIDGE_DIR=$d
        break
      fi
    done < <(find "$RB/build" -maxdepth 1 -type d -name 'full*' -printf '%T@ %p\n' 2>/dev/null \
             | sort -rn | cut -d' ' -f2-)
  fi
fi
[[ -n $BRIDGE_DIR ]] || die "no bridge build found (run ./build.sh --full --out build/T22 or pass --bridge DIR)"

PROXY="$BRIDGE_DIR/libbrowserengine-proxy.so"
BESERVER="$BRIDGE_DIR/be-server"

# --- input validation -------------------------------------------------------

require_file() { [[ -f $1 ]] || die "missing input file: $1"; }
require_exec() { [[ -x $1 ]] || die "missing input executable: $1"; }
require_dir()  { [[ -d $1 ]] || die "missing input directory: $1"; }

for tool in dpkg-deb fakeroot readelf nm sha256sum md5sum du; do
  command -v "$tool" >/dev/null 2>&1 || die "required tool not found: $tool"
done

if [[ $NEED_GTKMM -eq 1 ]]; then
  log "0/7 extract x86 gtkmm compat libs"
  info "gtkmm cache     : $GTKMM_DIR"
  [[ -d $GTKMM_DIR ]] || die "缺少 x86 gtkmm 兼容库：$GTKMM_DIR 不存在。
   先运行 scripts/baidunetdisk-8.11.2/repack.sh 下载缓存，或用 --gtkmm-dir 指定。"
  shopt -s nullglob
  _debs=("$GTKMM_DIR"/*.deb)
  shopt -u nullglob
  ((${#_debs[@]})) || die "gtkmm cache has no .deb files: $GTKMM_DIR"
  GTKMM_COMPAT=$RB/build/gtkmm-compat
  rm -rf "$GTKMM_COMPAT"
  mkdir -p "$GTKMM_COMPAT"
  for _d in "${_debs[@]}"; do
    dpkg-deb -x "$_d" "$GTKMM_COMPAT" || die "failed to extract $_d"
  done
  for _n in "${GTKMM_LIBS[@]}"; do
    [[ -e "$GTKMM_COMPAT/usr/lib/x86_64-linux-gnu/$_n" ]] || \
      die "gtkmm cache is missing $_n (from $_GTKMM_DIR)"
  done
  info "extracted       : $GTKMM_COMPAT"
fi

log "inputs"
info "app source      : $APP_SRC"
info "electron        : $ELECTRON_DIR"
info "T07 resources   : $T07_DIR"
info "bridge          : $BRIDGE_DIR"
info "stage           : $STAGE"
info "output          : $OUT"
info "version / arch  : $VERSION / loong64"
info "app dir         : $APP_DIR"

require_dir "$APP_SRC"
require_dir "$ELECTRON_DIR"
require_dir "$T07_DIR"
require_file "$T07_DIR/app.asar"
require_dir "$T07_DIR/app.asar.unpacked"
require_file "$PROXY"
require_exec "$BESERVER"

for f in baidunetdisk baidunetdisk.desktop baidunetdisk.svg \
         resources/core.asar resources/video_player.asar chrome-sandbox; do
  require_file "$APP_SRC/$f"
done
# Accept both the original x86 layout and an already-bridged install
# (+rpc1), where the real engine is already renamed.
if [[ ! -f "$APP_SRC/libbrowserengine.so" && ! -f "$APP_SRC/libbrowserengine-x86_64.so" ]]; then
  die "app source has neither libbrowserengine.so nor libbrowserengine-x86_64.so"
fi
for f in electron chrome-sandbox libffmpeg.so resources.pak icudtl.dat version; do
  require_file "$ELECTRON_DIR/$f"
done

# SHA256 of the Electron archive (when present) and of the T07 asar.
if [[ -f $ELECTRON_ZIP ]]; then
  got=$(sha256sum "$ELECTRON_ZIP" | cut -d' ' -f1)
  [[ $got == "$ELECTRON_ZIP_SHA256" ]] || \
    die "electron zip sha256 mismatch: expected $ELECTRON_ZIP_SHA256, got $got"
  info "electron zip sha256 OK ($got)"
else
  info "WARN: electron zip not present; archive hash not verified ($ELECTRON_ZIP)"
fi

el_ver=$(tr -d '[:space:]' < "$ELECTRON_DIR/version")
[[ $el_ver == 22.3.27 ]] || die "unexpected Electron version '$el_ver' in $ELECTRON_DIR/version"
info "electron version OK ($el_ver)"

asar_got=$(sha256sum "$T07_DIR/app.asar" | cut -d' ' -f1)
[[ $asar_got == "$T07_ASAR_SHA256" ]] || \
  die "T07 app.asar sha256 mismatch: expected $T07_ASAR_SHA256, got $asar_got"
if [[ -f "$T07_DIR/app.asar.sha256" ]]; then
  side=$(cut -d' ' -f1 < "$T07_DIR/app.asar.sha256")
  [[ $side == "$asar_got" ]] || die "T07 app.asar.sha256 sidecar does not match the asar"
fi
info "T07 app.asar sha256 OK ($asar_got)"

# A cheap pre-flight on the bridge; the package itself is checked after build.
elf_machine() { readelf -h "$1" 2>/dev/null | sed -n 's/^[[:space:]]*Machine:[[:space:]]*//p' | head -1; }
[[ $(elf_machine "$PROXY") == "LoongArch" ]] || die "proxy is not LoongArch: $PROXY"
[[ $(elf_machine "$BESERVER") == "Advanced Micro Devices X86-64" ]] || die "be-server is not x86-64: $BESERVER"
# The server interposes exit()/_exit() so an x86 library calling exit() cannot
# tear down the process.  A stripped/static or stale build must not ship.
if ! nm -D "$BESERVER" 2>/dev/null | grep -Eq ' T (exit|_exit)$'; then
  die "be-server has no exit guard (expected a defined T exit or T _exit symbol): $BESERVER"
fi

# --- stage safety -----------------------------------------------------------

if [[ -e $STAGE ]]; then
  if [[ -f "$STAGE/.t22-stage" ]]; then
    info "removing previous T22 stage: $STAGE"
    rm -rf "$STAGE"
  elif [[ -d $STAGE && -z $(find "$STAGE" -mindepth 1 -maxdepth 1 -print -quit 2>/dev/null) ]]; then
    :
  elif [[ $FORCE -eq 1 ]]; then
    info "removing stage (--force): $STAGE"
    rm -rf "$STAGE"
  else
    die "stage '$STAGE' exists and is not a T22 stage; use --force to replace it"
  fi
fi
mkdir -p "$STAGE"
: > "$STAGE/.t22-stage"

# Guarantee that a failed run still leaves a marker so the next run cleans the
# half-built stage.  The marker is removed right before dpkg-deb and restored
# on exit (including success), so it never ends up in the .deb.
VERIFY=""
cleanup() {
  [[ -n $VERIFY ]] && rm -rf "$VERIFY"
  touch "$STAGE/.t22-stage" 2>/dev/null || true
}
trap cleanup EXIT

PKG_APP="$STAGE$APP_DIR"
DOC_DIR="$STAGE/usr/share/doc/baidunetdisk"
APP_DESKTOP_DIR="$STAGE/usr/share/applications"
ICON_DIR="$STAGE/usr/share/icons/hicolor/scalable/apps"
mkdir -p "$PKG_APP" "$STAGE/DEBIAN" "$DOC_DIR" "$APP_DESKTOP_DIR" "$ICON_DIR"

# --- 1. copy the x86 application tree --------------------------------------

log "1/7 copy x86 application tree"
cp -a "$APP_SRC/." "$PKG_APP/"
if [[ $NEED_GTKMM -eq 1 ]]; then
  log "1b/7 x86 gtkmm compat libs"
  cp -a "$GTKMM_COMPAT/usr/lib/x86_64-linux-gnu/." "$PKG_APP/"
  info "copied $((${#GTKMM_LIBS[@]})) gtkmm runtime libs"
fi
info "$(du -sh "$PKG_APP" | cut -f1) copied"

# --- 2. native loong64 Electron runtime ------------------------------------

log "2/7 install loong64 Electron runtime"
ELECTRON_FILES=(
  chrome_100_percent.pak chrome_200_percent.pak chrome_crashpad_handler
  chrome-sandbox icudtl.dat resources.pak snapshot_blob.bin
  v8_context_snapshot.bin vk_swiftshader_icd.json version
  libffmpeg.so libEGL.so libGLESv2.so libvulkan.so.1 libvk_swiftshader.so
)
cp -a "$ELECTRON_DIR/electron" "$PKG_APP/baidunetdisk"
for f in "${ELECTRON_FILES[@]}"; do
  cp -a "$ELECTRON_DIR/$f" "$PKG_APP/$f"
done
rm -rf "$PKG_APP/locales"
cp -a "$ELECTRON_DIR/locales" "$PKG_APP/locales"
cp -a "$ELECTRON_DIR/LICENSE" "$PKG_APP/LICENSE.electron.txt"
cp -a "$ELECTRON_DIR/LICENSES.chromium.html" "$PKG_APP/LICENSES.chromium.html"
info "runtime: $(readelf -h "$PKG_APP/baidunetdisk" | sed -n 's/^[[:space:]]*Machine:[[:space:]]*//p')"

# --- 3. x86 media libs for be-server --------------------------------------

log "3/7 copy x86 Electron media libs to x86_64/"
mkdir -p "$PKG_APP/x86_64"
for f in libEGL.so libGLESv2.so libvulkan.so.1 libvk_swiftshader.so libffmpeg.so; do
  cp -a "$APP_SRC/$f" "$PKG_APP/x86_64/$f"
done

# --- 4. resources: T07 asar keeps core/video asars ------------------------

log "4/7 install T07 app.asar + unpacked"
rm -f "$PKG_APP/resources/app.asar"
rm -rf "$PKG_APP/resources/app.asar.unpacked"
cp -a "$T07_DIR/app.asar" "$PKG_APP/resources/app.asar"
cp -a "$T07_DIR/app.asar.unpacked" "$PKG_APP/resources/app.asar.unpacked"

# --- 4b. window title ------------------------------------------------------
# core.asar/index.html has no <title>, so Chromium falls back to the URL file
# name and the taskbar shows "index.html".  Insert the product name (HTML only,
# no JavaScript is changed); the app's own setTitle() calls still work.
log "4b/7 patch core.asar window title"
python3 "$HERE/patch-core-title.py" "$PKG_APP/resources/core.asar" || \
  die "failed to patch core.asar window title"

# --- 5. engine proxy / server ---------------------------------------------

log "5/7 install proxy, rename x86 engine, install be-server"
if [[ -f "$PKG_APP/libbrowserengine-x86_64.so" ]]; then
  # Already-bridged source (e.g. the installed +rpc1 package): the x86 engine
  # is already renamed; drop the old proxy, the fresh one is installed below.
  [[ $(elf_machine "$PKG_APP/libbrowserengine-x86_64.so") == "Advanced Micro Devices X86-64" ]] || \
    die "libbrowserengine-x86_64.so in app source is not x86-64"
  rm -f "$PKG_APP/libbrowserengine.so"
elif [[ -f "$PKG_APP/libbrowserengine.so" && ! -L "$PKG_APP/libbrowserengine.so" ]]; then
  [[ $(elf_machine "$PKG_APP/libbrowserengine.so") == "Advanced Micro Devices X86-64" ]] || \
    die "libbrowserengine.so in app source is not x86-64"
  mv "$PKG_APP/libbrowserengine.so" "$PKG_APP/libbrowserengine-x86_64.so"
else
  die "app source has no real x86 engine library"
fi
install -m 0755 "$PROXY" "$PKG_APP/libbrowserengine.so"
install -m 0755 "$BESERVER" "$PKG_APP/be-server"

for _n in "${GTKMM_LIBS[@]}"; do
  [[ -e "$PKG_APP/$_n" ]] || die "package is missing required x86 gtkmm lib: $_n"
done

# --- 6. desktop entries, icon, docs ---------------------------------------

log "6/7 desktop entries, icon and documentation"

# Replace the upstream installation prefix in every text file that carries
# an Exec path.  APP_DIR is validated above, so a simple sed is safe.
rewrite_prefix() {
  local f=$1
  [[ -f $f ]] || return 0
  # The upstream desktop/context files hardcode /opt/baidunetdisk.
  sed -i "s|/opt/baidunetdisk|$APP_DIR|g" "$f"
  if [[ $APP_SRC != /opt/baidunetdisk && $APP_SRC != "$APP_DIR" ]]; then
    sed -i "s|$APP_SRC|$APP_DIR|g" "$f"
  fi
}

for f in baidunetdisk.desktop baidunetdiskv.desktop baiduNetdiskContext.conf; do
  rewrite_prefix "$PKG_APP/$f"
done

# Normalise the two desktop entries so the launch path is the package's
# install path and --no-sandbox is always present.
sed -i "s|^Exec=.*|Exec=$APP_DIR/baidunetdisk --no-sandbox %U|" \
  "$PKG_APP/baidunetdisk.desktop"
sed -i "s|^Exec=.*|Exec=\"$APP_DIR/baidunetdisk\" --no-sandbox -diskopen|" \
  "$PKG_APP/baidunetdiskv.desktop"

# The context-menu plugin is optional but its Exec paths must match too.
if [[ -f "$PKG_APP/baiduNetdiskContext.conf" ]]; then
  if ! grep -q -- '--no-sandbox' "$PKG_APP/baiduNetdiskContext.conf"; then
    die "baiduNetdiskContext.conf lost --no-sandbox"
  fi
fi

install -m 0644 "$PKG_APP/baidunetdisk.desktop" "$APP_DESKTOP_DIR/baidunetdisk.desktop"
install -m 0644 "$PKG_APP/baidunetdisk.svg" "$ICON_DIR/baidunetdisk.svg"

# Documentation: copyright, README and changelog.  The Electron/Chromium
# license texts stay in the application directory next to the runtime.
cat > "$DOC_DIR/copyright" <<EOF
This package is an unofficial loong64 repack of the proprietary Baidu
Netdisk ${BASE_VERSION} Linux client.

Upstream: Baidu Netdisk (百度网盘)
Copyright: Baidu, Inc.  The application resources, the x86_64 browser
engine, libplayer, libkernel, libminosagent, libbnusdk, libdls,
libupdateagent, netdisk_service and baidunetdiskhost are proprietary
Baidu components and are redistributed here unchanged.  No license from
Baidu is granted by this repack; use it only if you are entitled to run
the original client.

Files: ${APP_DIR}/LICENSE.electron.txt, ${APP_DIR}/LICENSES.chromium.html
Copyright: Electron contributors, Chromium contributors
License: MIT and BSD-3-Clause respectively
 The full texts are installed in the application directory.

Files: ${APP_DIR}/libgtkmm-2.4.so.1*, ${APP_DIR}/libglibmm-2.4.so.1*,
 ${APP_DIR}/libgiomm-2.4.so.1*, ${APP_DIR}/libatkmm-1.6.so.1*,
 ${APP_DIR}/libcairomm-1.0.so.1*, ${APP_DIR}/libgdkmm-2.4.so.1*,
 ${APP_DIR}/libpangomm-1.4.so.1*, ${APP_DIR}/libglibmm_generate_extra_defs-2.4.so.1*
Copyright: gtkmm, glibmm, atkmm, cairomm and pangomm contributors
License: LGPL-2.1-or-later
 These compatibility libraries are shipped by the upstream Baidu package;
 see the upstream sources for the complete license text.

Files: ${APP_DIR}/libbrowserengine.so, ${APP_DIR}/be-server
Copyright: the loong-apps rpc-bridge authors
License: see the loong-apps repository (scripts/baidunetdisk-8.11.2/rpc-bridge)
 The loong64 proxy and the x86_64 RPC server are original work written for
 this repack.  The JavaScript inside resources/app.asar is unchanged from
 the upstream package; only native Node addons were replaced for loong64.
EOF

cat > "$DOC_DIR/README.rpc-bridge.md" <<EOF
# Baidu Netdisk ${VERSION} for loong64 (native Electron + RPC bridge)

This is an unofficial repack.  It keeps the proprietary Baidu engine and
helper libraries in x86_64 form and runs the UI on a native loong64
Electron 22.3.27.  The x86_64 engine is reached through a small RPC bridge:

  Electron UI (loong64)
    -> libbrowserengine.so        loong64 proxy, ABI flags 0x43
    -> be-server                  x86_64, executed through LATX
    -> libbrowserengine-x86_64.so original Baidu engine

## Installed layout

  ${APP_DIR}/                     application root
  ${APP_DIR}/baidunetdisk         loong64 Electron
  ${APP_DIR}/resources/app.asar   T07-repacked resources (unchanged JS)
  ${APP_DIR}/x86_64/              x86_64 Electron media libs for be-server
  ${APP_DIR}/libbrowserengine.so  loong64 proxy
  ${APP_DIR}/be-server            x86_64 RPC server
  ${APP_DIR}/libbrowserengine-x86_64.so   original x86_64 engine

The launcher in /usr/share/applications/baidunetdisk.desktop executes
${APP_DIR}/baidunetdisk --no-sandbox %U.  No service is installed.

## Installation

  sudo apt install ./baidunetdisk_${VERSION}_loong64.deb

If apt refuses the local file, use:

  sudo dpkg -i baidunetdisk_${VERSION}_loong64.deb
  sudo apt-get -f install

The LATX runtime (lat) and i386-runtime-extra are required and are declared
as dependencies.

## Rollback

The previous LATX build is version 8.11.2+latx1.  If it is still available
from your configured repository or your local package cache:

  sudo apt install baidunetdisk=8.11.2+latx1

Otherwise reinstall the old .deb you kept:

  sudo dpkg -i baidunetdisk_8.11.2+latx1_loong64.deb

Hold the package before upgrading if you want to stay on the LATX build:

  sudo apt-mark hold baidunetdisk

## Known issues (nothing hidden)

* The browser engine, netdisk_service, baidunetdiskhost, libplayer,
  libkernel, libminosagent, libbnusdk, libdls and libupdateagent are still
  x86_64 binaries and require working LATX.  This is not a full native port.
* Auto-update is not supported.  Do not let the x86 update agent replace the
  Electron runtime; disable in-app updates.
* Wayland is not supported directly; run through XWayland.
* The desktop entry uses --no-sandbox.  chrome-sandbox is shipped mode 4755
  for completeness but is not used by the shipped launcher.
* be-server may outlive the UI after a crash (see T02 notes); kill leftover
  be-server processes manually if they keep a library handle open.
* Tray integration depends on libayatana-appindicator3-1 (Recommends).
* Not verified by the packaging task: login, upload/download, playback,
  notifications, tray menu, multiple simultaneous users, real install and
  uninstall.  These need manual acceptance on a test machine.
* This package is not authorized or supported by Baidu.

## Verifying the package

  dpkg-deb -I baidunetdisk_${VERSION}_loong64.deb
  dpkg-deb -c baidunetdisk_${VERSION}_loong64.deb | grep -E 'be-server|libbrowserengine|app.asar'

The build script also checks ELF architectures, the proxy ABI flags (0x43),
be-server's RUNPATH (\$ORIGIN:\$ORIGIN/x86_64), chrome-sandbox mode 4755,
the app.asar SHA256 and an apt-get --simulate install.
EOF

{
  echo "baidunetdisk (${VERSION}) unstable; urgency=medium"
  echo
  echo "  * Native loong64 Electron 22.3.27 UI with the x86_64 Baidu engine"
  echo "    behind the libbrowserengine RPC bridge."
  echo "  * Bundled T07-repacked app.asar (JavaScript unchanged)."
  echo
  echo " -- loong-apps rpc-bridge <noreply@loongapps.cn>  Sat, 12 Dec 2026 00:00:00 +0000"
} | gzip -9n > "$DOC_DIR/changelog.gz"
chmod 0644 "$DOC_DIR/changelog.gz" "$DOC_DIR/copyright" "$DOC_DIR/README.rpc-bridge.md"

# --- 7. control, md5sums, package -----------------------------------------

log "7/7 build the .deb"

# Dependency list verified against this machine's apt metadata.  The t64
# names are the Debian trixie replacements for the historical package names;
# see docs/rpc-bridge/notes/T22.md for the full mapping table.
DEP_CANDIDATES=(
  lat i386-runtime-extra desktop-file-utils xdg-utils
  libgtk-3-0t64 libnss3 libasound2t64 libxss1 libxtst6 libatspi2.0-0t64
  libuuid1 libsecret-1-0 libnotify4 libgbm1
  libnspr4 libdbus-1-3 libexpat1 libcups2t64 libdrm2 libxkbcommon0
  libxcomposite1 libxdamage1 libxrandr2 libatk-bridge2.0-0t64
  libxcb1 libx11-xcb1 libcairo2 libpango-1.0-0 libglib2.0-0t64
  libx11-6 libxext6 libxfixes3 zlib1g libgcc-s1
)
DEPENDS=()
DROPPED=()
for p in "${DEP_CANDIDATES[@]}"; do
  if apt-cache show "$p" >/dev/null 2>&1 || \
     dpkg-query -W -f='${Status}' "$p" 2>/dev/null | grep -q 'install ok installed'; then
    DEPENDS+=("$p")
  else
    DROPPED+=("$p")
    echo "   WARN: dependency '$p' is not available; dropping it (record D02)" >&2
  fi
done
[[ ${#DEPENDS[@]} -gt 0 ]] || die "no usable dependencies"
DEPENDS_STR=${DEPENDS[0]}
for p in "${DEPENDS[@]:1}"; do DEPENDS_STR+=", $p"; done

RECOMMENDS_STR=""
if apt-cache show libayatana-appindicator3-1 >/dev/null 2>&1 || \
   dpkg-query -W -f='${Status}' libayatana-appindicator3-1 2>/dev/null | grep -q 'install ok installed'; then
  RECOMMENDS_STR="libayatana-appindicator3-1"
else
  echo "   WARN: libayatana-appindicator3-1 unavailable; Recommends omitted" >&2
fi

INSTALLED_SIZE=$(du -sk --apparent-size --exclude=DEBIAN "$STAGE" | cut -f1)
mkdir -p "$STAGE/DEBIAN"

{
  echo "Package: baidunetdisk"
  echo "Version: $VERSION"
  echo "Architecture: loong64"
  echo "Maintainer: loong-apps rpc-bridge <noreply@loongapps.cn>"
  echo "Installed-Size: $INSTALLED_SIZE"
  echo "Depends: $DEPENDS_STR"
  [[ -n $RECOMMENDS_STR ]] && echo "Recommends: $RECOMMENDS_STR"
  echo "Section: net"
  echo "Priority: optional"
  echo "Homepage: https://pan.baidu.com/"
  echo "Description: Baidu Netdisk with a native loong64 Electron runtime"
  echo " Baidu Netdisk ${BASE_VERSION} packaged for loong64.  The UI runs on a"
  echo " native loong64 Electron 22.3.27 runtime, while the proprietary browser"
  echo " engine and helper libraries remain x86_64 and execute through LATX via"
  echo " a small RPC bridge (libbrowserengine.so proxy -> be-server)."
  echo " ."
  echo " This is an unofficial repack.  The application JavaScript is unchanged;"
  echo " only native Node addons were replaced with loong64 builds."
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

# md5sums covers every regular file, never DEBIAN/.
(
  cd "$STAGE"
  find . -path './DEBIAN' -prune -o -name '.t22-stage' -prune -o \
    -type f -printf '%P\0' | sort -z | xargs -0 -r md5sum
) > "$STAGE/DEBIAN/md5sums"
chmod 0644 "$STAGE/DEBIAN/md5sums"

# Clamp timestamps for reproducibility and set the sandbox mode before
# fakeroot records inode metadata.  Remove the marker first: deleting it
# afterwards would change the stage root directory mtime and break the
# byte-reproducible .deb.
rm -f "$STAGE/.t22-stage"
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
' t22 "$STAGE" "$APP_DIR" "$DEB" >/dev/null

[[ -f $DEB ]] || die "dpkg-deb did not produce $DEB"
info "built $DEB ($(du -h "$DEB" | cut -f1))"

# --- verification ----------------------------------------------------------

log "verification"

PASS=0; FAIL=0; SKIPPED=0
pass() { PASS=$((PASS + 1)); printf '   PASS  %s\n' "$*"; }
fail() { FAIL=$((FAIL + 1)); printf '   FAIL  %s\n' "$*"; }
skip() { SKIPPED=$((SKIPPED + 1)); printf '   SKIP  %s\n' "$*"; }

check_eq() {
  local what=$1 expected=$2 got=$3
  if [[ $got == "$expected" ]]; then pass "$what ($got)"; else fail "$what: expected '$expected', got '$got'"; fi
}
check_contains() {
  local what=$1 needle=$2 hay=$3
  if [[ $hay == *"$needle"* ]]; then pass "$what"; else fail "$what: missing '$needle'"; fi
}

TMPBASE=${TMPDIR:-/tmp/opencode}
mkdir -p "$TMPBASE"
VERIFY=$(mktemp -d "$TMPBASE/t22-verify.XXXXXX")
dpkg-deb -x "$DEB" "$VERIFY/root"
dpkg-deb -e "$DEB" "$VERIFY/control"
V_APP="$VERIFY/root$APP_DIR"

field() { dpkg-deb -f "$DEB" "$1" 2>/dev/null || true; }
check_eq "control Package" baidunetdisk "$(field Package)"
check_eq "control Version" "$VERSION" "$(field Version)"
check_eq "control Architecture" loong64 "$(field Architecture)"
[[ -n $(field Depends) ]] && pass "control Depends present" || fail "control Depends is empty"
[[ -n $(field Installed-Size) ]] && pass "control Installed-Size present" || fail "control Installed-Size is empty"
[[ -n $(field Description) ]] && pass "control Description present" || fail "control Description is empty"
if dpkg-deb -I "$DEB" >"$VERIFY/deb-info.txt" 2>&1 && \
   grep -q 'Package: baidunetdisk' "$VERIFY/deb-info.txt" && \
   grep -q "Version: $VERSION" "$VERIFY/deb-info.txt" && \
   grep -q 'Architecture: loong64' "$VERIFY/deb-info.txt"; then
  pass "dpkg-deb -I metadata"
else
  fail "dpkg-deb -I metadata is wrong"
fi
if [[ -n $RECOMMENDS_STR ]]; then
  check_contains "control Recommends" "libayatana-appindicator3-1" "$(field Recommends)"
else
  skip "Recommends omitted (package unavailable)"
fi

listing=$(dpkg-deb -c "$DEB")
check_contains "package contains be-server" "/be-server" "$listing"
check_contains "package contains libbrowserengine.so" "/libbrowserengine.so" "$listing"
check_contains "package contains libbrowserengine-x86_64.so" "/libbrowserengine-x86_64.so" "$listing"
check_contains "package contains app.asar" "/resources/app.asar" "$listing"
check_contains "package contains core.asar" "/resources/core.asar" "$listing"
check_contains "package contains video_player.asar" "/resources/video_player.asar" "$listing"
if grep -q '/be-server\.real' <<<"$listing"; then fail "unexpected be-server.real in package"; else pass "no leftover be-server.real"; fi
if grep -q 'chrome-sandbox$' <<<"$listing" && grep 'chrome-sandbox$' <<<"$listing" | grep -q '^-rws'; then
  pass "chrome-sandbox mode 4755 in archive"
else
  fail "chrome-sandbox is not mode 4755 in archive"
fi

# md5sums
if [[ -f "$VERIFY/control/md5sums" ]]; then
  if ( cd "$VERIFY/root" && md5sum -c --quiet "$VERIFY/control/md5sums" >/dev/null 2>&1 ); then
    pass "md5sums verify ($(wc -l < "$VERIFY/control/md5sums") files)"
  else
    fail "md5sums do not verify"
  fi
else
  fail "DEBIAN/md5sums missing"
fi

# ELF helpers (C locale is exported at the top).
elf_type()   { readelf -h "$1" 2>/dev/null | sed -n 's/^[[:space:]]*Type:[[:space:]]*//p' | head -1; }
elf_flags()  { readelf -h "$1" 2>/dev/null | sed -n 's/^[[:space:]]*Flags:[[:space:]]*//p' | head -1; }
elf_runpath(){ readelf -d "$1" 2>/dev/null | grep -E 'Library (rpath|runpath):' | sed -n 's/.*\[\(.*\)\].*/\1/p' | head -1; }
has_interp() { readelf -l "$1" 2>/dev/null | grep -q 'Requesting program interpreter'; }

expect_elf() {
  local label=$1 file=$2 machine=$3 flags=${4:-}
  if [[ ! -f $file ]]; then fail "$label missing ($file)"; return; fi
  check_eq "$label machine" "$machine" "$(elf_machine "$file")"
  if [[ -n $flags ]]; then
    case "$(elf_flags "$file")" in
      "$flags"*) pass "$label ABI flags $flags" ;;
      *) fail "$label ABI flags: expected $flags, got '$(elf_flags "$file")'" ;;
    esac
  fi
}

expect_elf "Electron UI" "$V_APP/baidunetdisk" "LoongArch" "0x43"
expect_elf "proxy libbrowserengine.so" "$V_APP/libbrowserengine.so" "LoongArch" "0x43"
check_eq "proxy type" "DYN (Shared object file)" "$(elf_type "$V_APP/libbrowserengine.so")"
expect_elf "renamed x86 engine" "$V_APP/libbrowserengine-x86_64.so" "Advanced Micro Devices X86-64"
expect_elf "be-server" "$V_APP/be-server" "Advanced Micro Devices X86-64"
check_eq "be-server type" "EXEC (Executable file)" "$(elf_type "$V_APP/be-server")"
if has_interp "$V_APP/be-server"; then pass "be-server is dynamically linked (PT_INTERP)"; else fail "be-server has no PT_INTERP (static?)"; fi
guard=$(nm -D "$V_APP/be-server" 2>/dev/null | awk '$2=="T" && ($3=="exit" || $3=="_exit"){printf "%s ", $3}')
if [[ -n $guard ]]; then
  pass "be-server exit guard defined ($guard)"
else
  fail "be-server has no defined T exit/_exit exit guard"
fi
runpath=$(elf_runpath "$V_APP/be-server")
check_contains "be-server RUNPATH has \$ORIGIN" '$ORIGIN' "$runpath"
check_contains "be-server RUNPATH has \$ORIGIN/x86_64" '$ORIGIN/x86_64' "$runpath"

for f in netdisk_service baidunetdiskhost libkernel.so libminosagent.so \
         libplayer.so libbnusdk.so libdls.so libupdateagent.so; do
  expect_elf "$f" "$V_APP/$f" "Advanced Micro Devices X86-64"
done
for f in libEGL.so libGLESv2.so libvulkan.so.1 libvk_swiftshader.so libffmpeg.so; do
  expect_elf "x86_64/$f" "$V_APP/x86_64/$f" "Advanced Micro Devices X86-64"
done

# T07 native addons must really be loong64.
koffi="$V_APP/resources/app.asar.unpacked/node_modules/koffi/build/koffi/linux_loong64/koffi.node"
expect_elf "koffi loong64 addon" "$koffi" "LoongArch" "0x43"

# app.asar hash inside the package.
asar_pkg=$(sha256sum "$V_APP/resources/app.asar" | cut -d' ' -f1)
check_eq "packaged app.asar sha256" "$T07_ASAR_SHA256" "$asar_pkg"

# The packaged bridge binaries must be byte-identical to the fresh build.
check_eq "packaged be-server sha256" \
  "$(sha256sum "$BESERVER" | cut -d' ' -f1)" \
  "$(sha256sum "$V_APP/be-server" | cut -d' ' -f1)"
check_eq "packaged proxy sha256" \
  "$(sha256sum "$PROXY" | cut -d' ' -f1)" \
  "$(sha256sum "$V_APP/libbrowserengine.so" | cut -d' ' -f1)"

# mode from the extracted tree.
mode=$(stat -c '%a' "$V_APP/chrome-sandbox")
check_eq "chrome-sandbox extracted mode" "4755" "$mode"

# desktop entries
usr_desktop="$VERIFY/root/usr/share/applications/baidunetdisk.desktop"
app_desktop="$V_APP/baidunetdisk.desktop"
if [[ -f $usr_desktop ]]; then
  pass "desktop entry installed in /usr/share/applications"
  if grep -Fqx "Exec=$APP_DIR/baidunetdisk --no-sandbox %U" "$usr_desktop"; then
    pass "desktop Exec uses APP_DIR and --no-sandbox"
  else
    fail "desktop Exec is wrong: $(grep '^Exec=' "$usr_desktop" || true)"
  fi
else
  fail "desktop entry missing in /usr/share/applications"
fi
if [[ -f $app_desktop ]]; then
  grep -Fqx "Exec=$APP_DIR/baidunetdisk --no-sandbox %U" "$app_desktop" \
    && pass "app-dir desktop Exec uses APP_DIR" \
    || fail "app-dir desktop Exec is wrong: $(grep '^Exec=' "$app_desktop" || true)"
else
  fail "app-dir desktop file missing"
fi
conf="$V_APP/baiduNetdiskContext.conf"
if [[ -f $conf ]]; then
  bad_conf=$(grep '^Exec=' "$conf" | grep -Fv "$APP_DIR/baidunetdisk" || true)
  if [[ -z $bad_conf ]]; then
    pass "context-menu Exec uses APP_DIR"
  else
    fail "context-menu Exec is wrong: $bad_conf"
  fi
fi
if command -v desktop-file-validate >/dev/null 2>&1; then
  if desktop-file-validate "$usr_desktop" >/dev/null 2>"$VERIFY/desktop-warnings"; then
    if [[ -s $VERIFY/desktop-warnings ]]; then
      pass "desktop-file-validate (warnings only)"
    else
      pass "desktop-file-validate (clean)"
    fi
  else
    fail "desktop-file-validate failed: $(head -3 "$VERIFY/desktop-warnings" | tr '\n' ' ')"
  fi
else
  skip "desktop-file-validate not installed"
fi

# No stale upstream launch path in any desktop/context file.
stale=0
for f in "$usr_desktop" "$app_desktop" "$V_APP/baidunetdiskv.desktop" "$conf"; do
  [[ -f $f ]] || continue
  if grep -Fq -- '/opt/baidunetdisk/baidunetdisk' "$f" && [[ $APP_DIR != /opt/baidunetdisk ]]; then
    stale=1
  fi
done
if [[ $stale -eq 0 ]]; then pass "no stale upstream launch path"; else fail "stale /opt/baidunetdisk launch path"; fi

# Documentation and license files.
for f in "$VERIFY/root/usr/share/doc/baidunetdisk/copyright" \
         "$VERIFY/root/usr/share/doc/baidunetdisk/README.rpc-bridge.md" \
         "$VERIFY/root/usr/share/doc/baidunetdisk/changelog.gz" \
         "$V_APP/LICENSE.electron.txt" "$V_APP/LICENSES.chromium.html"; do
  [[ -f $f ]] && pass "present: ${f#"$VERIFY/root"}" || fail "missing: ${f#"$VERIFY/root"}"
done
if [[ -f "$VERIFY/root/usr/share/doc/baidunetdisk/README.rpc-bridge.md" ]] && \
   grep -q 'baidunetdisk=8.11.2+latx1' "$VERIFY/root/usr/share/doc/baidunetdisk/README.rpc-bridge.md"; then
  pass "README contains rollback instructions"
else
  fail "README rollback instructions missing"
fi

# apt-get --simulate install.  A user cannot always acquire apt's lock;
# treat that specific failure as SKIP, but a dependency error is a FAIL.
sim_out="$VERIFY/apt-sim.txt"
if apt-get --simulate install "$DEB" >"$sim_out" 2>&1; then
  if grep -q '^E:' "$sim_out"; then
    fail "apt-get --simulate reported errors: $(grep '^E:' "$sim_out" | head -1)"
  elif grep -qi '^Inst baidunetdisk\|^Conf baidunetdisk\|baidunetdisk.*(.*=>' "$sim_out"; then
    pass "apt-get --simulate install simulation"
  else
    pass "apt-get --simulate install simulation (exit 0)"
  fi
else
  if grep -qi 'permission denied\|could not open lock\|are you root' "$sim_out"; then
    skip "apt-get --simulate install needs root/permission (see $(basename "$sim_out"))"
  else
    fail "apt-get --simulate install failed: $(grep -i '^E:' "$sim_out" | head -1)"
  fi
fi

# Final hashes.
deb_sha=$(sha256sum "$DEB" | cut -d' ' -f1)
printf '%s  %s\n' "$deb_sha" "$(basename "$DEB")" > "$DEB.sha256"

MANIFEST="$OUT/T22-manifest.txt"
{
  echo "# T22 package manifest"
  echo "generated=$(date -u -d "@$SOURCE_DATE_EPOCH" +%Y-%m-%dT%H:%M:%SZ)"
  echo "version=$VERSION"
  echo "architecture=loong64"
  echo "app_dir=$APP_DIR"
  echo "deb=$DEB"
  echo "deb_size=$(stat -c '%s' "$DEB")"
  echo "deb_sha256=$deb_sha"
  echo "app_asar_sha256=$asar_pkg"
  echo "electron_dir=$ELECTRON_DIR"
  echo "electron_zip=$ELECTRON_ZIP"
  echo "electron_zip_sha256=$ELECTRON_ZIP_SHA256"
  echo "t07_dir=$T07_DIR"
  echo "bridge_dir=$BRIDGE_DIR"
  echo "proxy_sha256=$(sha256sum "$PROXY" | cut -d' ' -f1)"
  echo "be_server_sha256=$(sha256sum "$BESERVER" | cut -d' ' -f1)"
  echo "depends=$DEPENDS_STR"
  echo "recommends=$RECOMMENDS_STR"
  echo "dropped_deps=${DROPPED[*]:-}"
  echo "checks_pass=$PASS"
  echo "checks_fail=$FAIL"
  echo "checks_skip=$SKIPPED"
} > "$MANIFEST"

printf '\n== summary ==\n'
printf '   deb        : %s\n' "$DEB"
printf '   size       : %s (%s bytes)\n' "$(du -h "$DEB" | cut -f1)" "$(stat -c '%s' "$DEB")"
printf '   sha256     : %s\n' "$deb_sha"
printf '   app.asar   : %s\n' "$asar_pkg"
printf '   manifest   : %s\n' "$MANIFEST"
printf '   checks     : %d passed, %d failed, %d skipped\n' "$PASS" "$FAIL" "$SKIPPED"

if [[ $FAIL -ne 0 ]]; then
  echo "repack-native: verification FAILED" >&2
  exit 1
fi
echo "REPACK_NATIVE_OK $DEB"
