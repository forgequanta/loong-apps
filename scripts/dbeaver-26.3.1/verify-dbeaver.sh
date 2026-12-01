#!/usr/bin/env sh
#
# Static (and optional GUI) verification of the LoongArch64 DBeaver build.
#
# Usage:
#   scripts/dbeaver-26.3.1/verify-dbeaver.sh [product-dir]
#
# By default the product is taken from the DBeaver source tree:
#   product/community/target/products/org.jkiss.dbeaver.core.product/linux/gtk/loongarch64/dbeaver
#
# Set WITH_GUI=1 to also start DBeaver for a few seconds and check that the
# workbench reaches "Finish initialization".

set -eu

SCRIPT_DIR=$(cd "$(dirname "$0")" && pwd)
WORKSPACE_ROOT=$(cd "$SCRIPT_DIR/../.." && pwd)
PRODUCT=${1:-"$WORKSPACE_ROOT/../dbeaver/product/community/target/products/org.jkiss.dbeaver.core.product/linux/gtk/loongarch64/dbeaver"}

fail() {
    echo "FAIL: $*" >&2
    exit 1
}

[ -x "$PRODUCT/dbeaver" ] || fail "product not found: $PRODUCT"

echo "1/5 executable"
file "$PRODUCT/dbeaver" | grep -q "LoongArch" || fail "dbeaver is not a LoongArch ELF"
echo "    $(file "$PRODUCT/dbeaver")"

echo "2/5 SWT native fragment"
SWT_JAR=$(ls "$PRODUCT"/plugins/org.eclipse.swt.gtk.linux.loongarch64_*.jar 2>/dev/null | head -n 1) ||
    fail "missing org.eclipse.swt.gtk.linux.loongarch64"
unzip -l "$SWT_JAR" | grep -q "libswt-gtk-.*\.so" || fail "SWT fragment has no libswt-gtk*.so"
echo "    $(basename "$SWT_JAR")"

echo "3/5 filesystem and launcher fragments"
ls "$PRODUCT"/plugins/org.eclipse.core.filesystem.linux.loongarch64_*.jar >/dev/null 2>&1 ||
    fail "missing core.filesystem loongarch64 fragment"
ls -d "$PRODUCT"/plugins/org.eclipse.equinox.launcher.gtk.linux.loongarch64_* >/dev/null 2>&1 ||
    fail "missing equinox launcher loongarch64 fragment"
echo "    ok"

echo "4/5 dbeaver.ini"
grep -q "osgi.requiredJavaVersion=21" "$PRODUCT/dbeaver.ini" || fail "dbeaver.ini does not require Java 21"
echo "    $(grep "osgi.requiredJavaVersion" "$PRODUCT/dbeaver.ini")"

echo "5/5 runtime data / optional GUI"
if [ "${WITH_GUI:-0}" = "1" ]; then
    [ -n "${DISPLAY:-}" ] || fail "WITH_GUI=1 but DISPLAY is not set"
    LOG=$(mktemp "${TMPDIR:-/tmp}/dbeaver-verify.XXXXXX.log")
    timeout 60 "$PRODUCT/dbeaver" >"$LOG" 2>&1 || true
    grep -q "Finish initialization" "$LOG" || { tail -40 "$LOG"; fail "workbench did not finish initialization"; }
    grep -q "OS: Linux .*loongarch64" "$LOG" || fail "DBeaver did not report a loongarch64 OS"
    grep -q "Java version: 21" "$LOG" || fail "DBeaver did not use Java 21"
    echo "    workbench initialized; log: $LOG"
else
    echo "    skipped (set WITH_GUI=1 to start the GUI)"
fi

echo "OK"
