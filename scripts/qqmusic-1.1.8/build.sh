#!/usr/bin/env bash
# Repack the official amd64 QQMusic 1.1.8 deb as a native loong64 deb.
#
# Requirements:
#   - Loongnix 25 / loong64 host with LATX x86_64 binfmt enabled (to run the
#     original Electron once and recover its encrypted JS sources)
#   - node/npm, npx @electron/asar, unzip, dpkg-deb, curl, python3
#   - an X display (the original app needs to start to expose its decryptor)
#
# Usage:
#   ./build.sh [path/to/qqmusic_1.1.8_amd64.deb]
#
# Environment overrides:
#   ELECTRON_ZIP  loong64 Electron zip (default: baidunetdisk 22.3.27 cache)
#   WORK          build directory (default: ./build)
#   INSPECT_PORT  Node inspector port used for decryption (default: 9330)
set -euo pipefail

ROOT=$(cd "$(dirname "$0")" && pwd)
SRC_DEB=${1:-$HOME/下载/qqmusic_1.1.8_amd64.deb}
ELECTRON_ZIP=${ELECTRON_ZIP:-$HOME/.cache/loong-apps/baidu-research/electron-v22.3.27-linux-loong64.zip}
WORK=${WORK:-$ROOT/build}
PORT=${INSPECT_PORT:-9330}

die() { echo "error: $*" >&2; exit 1; }
[ -f "$SRC_DEB" ] || die "source deb not found: $SRC_DEB"
[ -f "$ELECTRON_ZIP" ] || die "loong64 Electron zip not found: $ELECTRON_ZIP"
command -v latx-x86_64 >/dev/null || die "LATX not installed (need latx-x86_64 binfmt)"

echo "==> work dir: $WORK"
rm -rf "$WORK"
mkdir -p "$WORK"

echo "==> extract original deb"
dpkg-deb -x "$SRC_DEB" "$WORK/orig"
ORIG_APP=$WORK/orig/opt/qqmusic
[ -f "$ORIG_APP/resources/app.asar" ] || die "unexpected deb layout"

echo "==> extract app.asar"
npx --yes @electron/asar extract "$ORIG_APP/resources/app.asar" "$WORK/app-src" >/dev/null

echo "==> find encrypted sources"
mapfile -t ENCRYPTED < <(python3 - "$WORK/app-src" <<'PY'
import os, sys
root = sys.argv[1]
magic = bytes.fromhex('e7a3d286')
for dp, _, files in os.walk(root):
    for name in files:
        p = os.path.join(dp, name)
        try:
            with open(p, 'rb') as f:
                if f.read(4) == magic:
                    print(os.path.relpath(p, root))
        except OSError:
            pass
PY
)
[ ${#ENCRYPTED[@]} -gt 0 ] || die "no encrypted files found"
printf '    %s\n' "${ENCRYPTED[@]}"

echo "==> start original x86 app to use its decrypting fs layer"
setsid "$ORIG_APP/qqmusic" --no-sandbox --user-data-dir="$WORK/x86-profile" --inspect="$PORT" >"$WORK/x86.log" 2>&1 &
APP_PID=$!
cleanup() { kill -TERM -"$APP_PID" 2>/dev/null || true; }
trap cleanup EXIT

for _ in $(seq 1 60); do
  if curl -sf --max-time 1 "http://127.0.0.1:$PORT/json/list" >/dev/null; then break; fi
  sleep 1
done
curl -sf --max-time 2 "http://127.0.0.1:$PORT/json/list" >/dev/null || die "inspector did not start; see $WORK/x86.log"

echo "==> decrypt ${#ENCRYPTED[@]} files through the running app"
node "$ROOT/decrypt-app.js" \
  --port "$PORT" \
  --asar-file "$ORIG_APP/resources/app.asar" \
  --files "$(IFS=,; echo "${ENCRYPTED[*]}")" \
  --out "$WORK/decrypted"

for rel in "${ENCRYPTED[@]}"; do
  mkdir -p "$WORK/app-src/$(dirname "$rel")"
  cp -f "$WORK/decrypted/$rel" "$WORK/app-src/$rel"
done

cleanup
trap - EXIT
sleep 1

echo "==> apply Electron 22 compatibility patches"
node "$ROOT/patch-app.js" "$WORK/app-src"

if [ -d "$ROOT/vendor/@electron/remote" ]; then
  mkdir -p "$WORK/app-src/node_modules/@electron"
  cp -a "$ROOT/vendor/@electron/remote" "$WORK/app-src/node_modules/@electron/remote"
else
  echo "==> fetch @electron/remote"
  TMP=$(mktemp -d)
  (cd "$TMP" && npm pack @electron/remote@2.1.2 >/dev/null && tar xf electron-remote-*.tgz)
  mkdir -p "$WORK/app-src/node_modules/@electron"
  cp -a "$TMP/package" "$WORK/app-src/node_modules/@electron/remote"
  rm -rf "$TMP"
fi

echo "==> assemble loong64 app tree"
APP=$WORK/app
cp -a "$ORIG_APP" "$APP"
(
  cd "$APP"
  rm -rf qqmusic locales swiftshader chrome-sandbox crashpad_handler \
         chrome_100_percent.pak chrome_200_percent.pak resources.pak \
         icudtl.dat snapshot_blob.bin v8_context_snapshot.bin \
         libffmpeg.so libEGL.so libGLESv2.so libvk_swiftshader.so \
         vk_swiftshader_icd.json version
  unzip -oq "$ELECTRON_ZIP" -d "$APP"
  mv electron qqmusic
)

echo "==> repack app.asar (decrypted JS, unpack font-list)"
npx --yes @electron/asar pack "$WORK/app-src" "$APP/resources/app.asar" \
  --unpack-dir node_modules/font-list >/dev/null

echo "==> verify decrypted sources parse"
for rel in "${ENCRYPTED[@]}"; do
  case "$rel" in
    *.js) node --check "$WORK/app-src/$rel" >/dev/null ;;
  esac
done
if python3 - "$WORK/app-src" <<'PY'
import os, sys
magic = bytes.fromhex('e7a3d286')
for dp, _, files in os.walk(sys.argv[1]):
    for n in files:
        p = os.path.join(dp, n)
        with open(p, 'rb') as f:
            if f.read(4) == magic:
                print('still encrypted:', p); sys.exit(1)
PY
then :; else die "encrypted files remain in app-src"; fi

echo "==> build deb"
bash "$ROOT/package-deb.sh" "$APP" "$WORK/orig" "$WORK/out"

echo "==> done"
dpkg-deb -I "$WORK/out/qqmusic_1.1.8+loong64.2_loong64.deb" | sed -n '1,14p'
