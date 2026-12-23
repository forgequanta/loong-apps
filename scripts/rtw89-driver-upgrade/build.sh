#!/usr/bin/env bash
# Build the rtw89 modules against the running kernel without root.
#
# Base:     Linux 6.6.166 (linux-6.6.y stable) rtw89 driver, which carries
#           the 6.6.y backported fixes after 6.6.52.
# Patch:    rtw89_leave_ps_mode() before chanctx changes (upstream 97eee380fd73).
# Firmware: linux-firmware rtw8852b_fw-1.bin 0.29.29.15 (from 0.29.29.8).
#
# Usage: ./build.sh
# Artifacts go to $WORK/artifacts/{modules,firmware}; $WORK is /tmp/opencode/rtw89-upgrade by default.
set -euo pipefail

HERE=$(cd "$(dirname "$0")" && pwd)
KREL=$(uname -r)
KDIR=/lib/modules/$KREL/build
WORK=${WORK:-/tmp/opencode/rtw89-upgrade}
ART=$WORK/artifacts
BRANCH=${BRANCH:-linux-6.6.y}
TAG=${TAG:-v6.6.166}
FW_URL=${FW_URL:-https://git.kernel.org/pub/scm/linux/kernel/git/firmware/linux-firmware.git/plain/rtw89/rtw8852b_fw-1.bin}

mkdir -p "$WORK" "$ART/modules" "$ART/firmware"

if [ ! -f "$KDIR/Makefile" ]; then
    echo "kernel headers for $KREL not found at $KDIR" >&2
    exit 1
fi

if [ ! -d "$WORK/linux/.git" ]; then
    # Sparse partial clone: only fetch the rtw89 directory.
    git clone --depth 1 --filter=blob:none --sparse --branch "$BRANCH" \
        https://github.com/gregkh/linux.git "$WORK/linux"
    git -C "$WORK/linux" sparse-checkout set drivers/net/wireless/realtek/rtw89
fi
if [ -n "$TAG" ] && git -C "$WORK/linux" rev-parse --verify --quiet "refs/tags/$TAG" >/dev/null 2>&1; then
    git -C "$WORK/linux" -c advice.detachedHead=false checkout -q "$TAG"
fi
git -C "$WORK/linux" log -1 --format='source: %H %s'

rm -rf "$WORK/src"
mkdir -p "$WORK/src"
cp -a "$WORK/linux/drivers/net/wireless/realtek/rtw89/." "$WORK/src/"
patch -p1 -d "$WORK/src" < "$HERE/patches/0001-rtw89-leave-ps-mode-before-chanctx.patch"

make -C "$KDIR" M="$WORK/src" modules -j"$(nproc)"

rm -f "$ART/modules/"*.ko
cp "$WORK/src"/rtw89_*.ko "$ART/modules/"
# Drop debug sections to keep the same footprint as distribution modules.
for f in "$ART/modules"/*.ko; do
    strip --strip-debug "$f" 2>/dev/null || true
    grep -aq "vermagic=$KREL " "$f" || { echo "bad vermagic in $f" >&2; exit 1; }
done

curl -fsSL --max-time 60 "$FW_URL" -o "$ART/firmware/rtw8852b_fw-1.bin"
python3 - "$ART/firmware/rtw8852b_fw-1.bin" <<'PY'
import struct, sys
d = open(sys.argv[1], 'rb').read(16)
w = struct.unpack('<4I', d)
v = [(w[1] >> (8 * i)) & 0xff for i in range(4)]
print("firmware version: %d.%d.%d.%d" % tuple(v))
if tuple(v) < (0, 29, 29, 15):
    raise SystemExit("firmware is older than expected 0.29.29.15")
PY

echo "artifacts ready in $ART"
ls -lh "$ART/modules" "$ART/firmware"
