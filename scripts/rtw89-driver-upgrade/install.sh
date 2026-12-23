#!/usr/bin/env bash
# Install the prepared rtw89 modules + firmware, reload the driver over the
# currently connected WiFi, and roll back automatically if the network does not
# come back. Must run as root; intended to be started detached (systemd-run),
# because bringing the WiFi down drops the current SSH/agent connection.
#
# Usage: sudo ./install.sh
# Env overrides: ARTIFACTS=/path/to/artifacts LOGDIR=/tmp/opencode/rtw89-upgrade
set -u
export PATH=/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

KREL=$(uname -r)
KDIR=/lib/modules/$KREL/build
ARTIFACTS=${ARTIFACTS:-/tmp/opencode/rtw89-upgrade/artifacts}
LOGDIR=${LOGDIR:-/tmp/opencode/rtw89-upgrade}
LOG=$LOGDIR/install.log
STATUS=$LOGDIR/status
STAMP=$(date +%Y%m%d-%H%M%S)
BACKUP=/var/backups/rtw89-upgrade/$STAMP
UPD=/lib/modules/$KREL/updates/rtw89
FW=/lib/firmware/rtw89/rtw8852b_fw-1.bin
IFACE=${IFACE:-}
CONN=${CONN:-}

mkdir -p "$LOGDIR"
: >>"$LOG"
exec >>"$LOG" 2>&1

say() { echo "[$(date '+%F %T')] $*"; }
state() { echo "$*" >"$STATUS.tmp"; mv "$STATUS.tmp" "$STATUS"; }

if [ "$(id -u)" -ne 0 ]; then
    say "must run as root"
    exit 1
fi
if [ ! -f "$KDIR/Makefile" ]; then
    say "missing kernel headers at $KDIR"
    state "failed: missing kernel headers"
    exit 1
fi

mkdir -p "$ARTIFACTS/modules" "$ARTIFACTS/firmware" "$BACKUP/firmware"
ART_FW=$ARTIFACTS/firmware/rtw8852b_fw-1.bin
if [ ! -f "$ART_FW" ] || ! ls "$ARTIFACTS/modules"/rtw89_*.ko >/dev/null 2>&1; then
    say "artifacts missing under $ARTIFACTS (run build.sh first)"
    state "failed: artifacts missing"
    exit 1
fi
for m in "$ARTIFACTS/modules"/rtw89_*.ko; do
    grep -aq "vermagic=$KREL " "$m" || {
        say "bad vermagic in $m (expected $KREL)"
        state "failed: vermagic mismatch"
        exit 1
    }
done

if [ -z "$IFACE" ]; then
    IFACE=$(nmcli -t -f DEVICE,TYPE,STATE dev | awk -F: '$2=="wifi" && $3=="connected"{print $1; exit}')
fi
if [ -z "$IFACE" ]; then
    say "no connected WiFi device found"
    state "failed: no connected wifi device"
    exit 1
fi
if [ -z "$CONN" ]; then
    CONN=$(nmcli -t -f GENERAL.CONNECTION dev show "$IFACE" | cut -d: -f2-)
fi
say "wifi interface=$IFACE connection=$CONN kernel=$KREL"

check_net() {
    local st gw
    st=$(nmcli -t -f GENERAL.STATE dev show "$IFACE" 2>/dev/null | cut -d: -f2)
    case "$st" in 100*) ;; *) return 1 ;; esac
    ip -4 addr show dev "$IFACE" 2>/dev/null | grep -q 'inet ' || return 1
    gw=$(ip -4 route show default dev "$IFACE" 2>/dev/null | awk '{print $3; exit}')
    [ -n "$gw" ] || return 1
    ping -I "$IFACE" -c1 -W2 "$gw" >/dev/null 2>&1
}

wait_conn() {
    local timeout_s=${1:-120} deadline
    nmcli radio wifi on >/dev/null 2>&1 || true
    # give the interface time to probe and NetworkManager autoconnect
    for _ in $(seq 1 10); do
        if nmcli -t -f DEVICE,TYPE dev 2>/dev/null | grep -qx "$IFACE:wifi"; then
            break
        fi
        sleep 1
    done
    for _ in 1 2 3 4 5; do
        check_net && return 0
        sleep 2
    done
    say "autoconnect did not finish, explicitly raising connection $CONN"
    timeout 45 nmcli connection up "$CONN" >/dev/null 2>&1 || true
    deadline=$((SECONDS + timeout_s))
    while [ "$SECONDS" -lt "$deadline" ]; do
        check_net && return 0
        sleep 2
    done
    return 1
}

stop_wifi() {
    say "radio off"
    nmcli radio wifi off >/dev/null 2>&1 || true
    sleep 2
}

unload_rtw89() {
    local m
    for m in rtw89_8852be rtw89_8852b rtw89_pci rtw89_core; do
        if lsmod | awk '{print $1}' | grep -qx "$m"; then
            say "rmmod $m"
            rmmod "$m" || return 1
        fi
    done
    return 0
}

rollback() {
    say "ROLLBACK: restoring original firmware and modules"
    state "rolling_back"
    stop_wifi
    unload_rtw89 || true
    rm -rf "$UPD"
    cp -a "$BACKUP/firmware/rtw8852b_fw-1.bin" "$FW" || true
    if [ -d "$BACKUP/updates_rtw89" ]; then
        mkdir -p "$UPD"
        cp -a "$BACKUP/updates_rtw89/." "$UPD/" || true
    fi
    depmod -a "$KREL" || true
    modprobe rtw89_8852be || true
    if wait_conn 120; then
        say "rollback restored network"
        state "rolled_back_connected backup=$BACKUP"
    else
        say "ROLLBACK FAILED: network still down; backup at $BACKUP"
        state "rollback_failed backup=$BACKUP"
    fi
}

state "starting"
say "backup to $BACKUP"
cp -a "$FW" "$BACKUP/firmware/rtw8852b_fw-1.bin"
if [ -d "$UPD" ]; then
    mkdir -p "$BACKUP/updates_rtw89"
    cp -a "$UPD/." "$BACKUP/updates_rtw89/"
fi
sha256sum "$FW" "$ART_FW" | sed 's/^/  /'

state "unloading_old_driver"
stop_wifi
if ! unload_rtw89; then
    say "failed to unload old rtw89 modules"
    # nothing was replaced on disk yet
    wait_conn 90 || true
    state "failed: could not unload old modules"
    exit 1
fi

state "installing_files"
mkdir -p "$UPD"
cp -a "$ARTIFACTS/modules"/rtw89_*.ko "$UPD/" || { rollback; exit 1; }
cp -a "$ART_FW" "$FW" || { rollback; exit 1; }
depmod -a "$KREL" || { rollback; exit 1; }

state "loading_new_driver"
say "modprobe rtw89_8852be"
modprobe rtw89_8852be || { rollback; exit 1; }
say "loaded modules:"
lsmod | grep rtw89 | sed 's/^/  /'

state "waiting_for_network"
if wait_conn 120; then
    say "network restored on $IFACE ($CONN)"
    say "dmesg tail:"
    dmesg 2>/dev/null | tail -40 | sed 's/^/  /'
    state "success $STAMP backup=$BACKUP"
    # keep running briefly so NetworkManager/tailscale settle before exit
    sleep 10
else
    say "network did not recover within timeout"
    rollback
fi
