#!/usr/bin/env bash
# Manually roll back an installed rtw89 upgrade from a backup directory.
# Usage: sudo ./rollback.sh /var/backups/rtw89-upgrade/<timestamp>
set -u
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

BACKUP=${1:-}
KREL=$(uname -r)
UPD=/lib/modules/$KREL/updates/rtw89
FW=/lib/firmware/rtw89/rtw8852b_fw-1.bin
IFACE=${IFACE:-wlp2s0}
CONN=${CONN:-HUAWEI-WWWGQ_5G}

if [ "$(id -u)" -ne 0 ]; then
    echo "must run as root" >&2
    exit 1
fi
if [ -z "$BACKUP" ] || [ ! -f "$BACKUP/firmware/rtw8852b_fw-1.bin" ]; then
    echo "usage: $0 /var/backups/rtw89-upgrade/<timestamp>" >&2
    exit 1
fi

nmcli radio wifi off >/dev/null 2>&1 || true
sleep 2
for m in rtw89_8852be rtw89_8852b rtw89_pci rtw89_core; do
    if lsmod | awk '{print $1}' | grep -qx "$m"; then
        rmmod "$m" || true
    fi
done
rm -rf "$UPD"
cp -a "$BACKUP/firmware/rtw8852b_fw-1.bin" "$FW"
if [ -d "$BACKUP/updates_rtw89" ]; then
    mkdir -p "$UPD"
    cp -a "$BACKUP/updates_rtw89/." "$UPD/"
fi
depmod -a "$KREL"
modprobe rtw89_8852be
nmcli radio wifi on >/dev/null 2>&1 || true
sleep 3
timeout 45 nmcli connection up "$CONN" >/dev/null 2>&1 || true
echo "rollback installed; current state:"
nmcli -t -f DEVICE,TYPE,STATE dev | grep wifi
