#!/usr/bin/env bash
# Package a loong64 Tailscale build into a Debian package.
#   package-deb.sh <tailscale-bin> <tailscaled-bin> <source-dir> <output-dir>
set -euo pipefail

TAILSCALE_BIN=$(readlink -f "$1")
TAILSCALED_BIN=$(readlink -f "$2")
SRC_DIR=$(cd "$3" && pwd)
OUT_DIR=$4

VERSION='1.107.0-dev20261217+loong64.1'
DEB_NAME="tailscale_${VERSION}_loong64.deb"
COMMIT='0d1977ca509a6d73b792a5a083b427fe9c505369'

for bin in "$TAILSCALE_BIN" "$TAILSCALED_BIN"; do
  [ -x "$bin" ] || { echo "error: not executable: $bin" >&2; exit 1; }
  file -b "$bin" | grep -q 'ELF 64-bit LSB executable, LoongArch' || {
    echo "error: not a LoongArch executable: $bin" >&2
    exit 1
  }
done

mkdir -p "$OUT_DIR"
PKG=$OUT_DIR/pkgroot
rm -rf "$PKG"
mkdir -p \
  "$PKG/DEBIAN" \
  "$PKG/usr/bin" \
  "$PKG/usr/sbin" \
  "$PKG/usr/lib/systemd/system" \
  "$PKG/usr/share/bash-completion/completions" \
  "$PKG/usr/share/fish/vendor_completions.d" \
  "$PKG/usr/share/zsh/site-functions" \
  "$PKG/etc/default"

install -m 0755 "$TAILSCALE_BIN" "$PKG/usr/bin/tailscale"
install -m 0755 "$TAILSCALED_BIN" "$PKG/usr/sbin/tailscaled"

# Systemd units. The local machine has no systemd-resolved; drop it from After=.
sed 's/ systemd-resolved\.service//' \
  "$SRC_DIR/cmd/tailscaled/tailscaled.service" > "$PKG/usr/lib/systemd/system/tailscaled.service"
chmod 0644 "$PKG/usr/lib/systemd/system/tailscaled.service"
install -m 0644 "$SRC_DIR/cmd/tailscaled/tailscale-online.target" \
  "$PKG/usr/lib/systemd/system/tailscale-online.target"
install -m 0644 "$SRC_DIR/cmd/tailscaled/tailscale-wait-online.service" \
  "$PKG/usr/lib/systemd/system/tailscale-wait-online.service"
install -m 0644 "$SRC_DIR/cmd/tailscaled/tailscaled.defaults" \
  "$PKG/etc/default/tailscaled"
echo '/etc/default/tailscaled' > "$PKG/DEBIAN/conffiles"

# Shell completions, generated from the freshly built CLI.
"$TAILSCALE_BIN" completion bash > "$PKG/usr/share/bash-completion/completions/tailscale"
"$TAILSCALE_BIN" completion fish > "$PKG/usr/share/fish/vendor_completions.d/tailscale.fish"
"$TAILSCALE_BIN" completion zsh > "$PKG/usr/share/zsh/site-functions/_tailscale"
chmod 0644 \
  "$PKG/usr/share/bash-completion/completions/tailscale" \
  "$PKG/usr/share/fish/vendor_completions.d/tailscale.fish" \
  "$PKG/usr/share/zsh/site-functions/_tailscale"

INSTALLED_SIZE=$(du -sk "$PKG" | cut -f1)

cat > "$PKG/DEBIAN/control" <<CONTROL
Package: tailscale
Version: $VERSION
Architecture: loong64
Maintainer: local loong64 port <noreply@localhost>
Installed-Size: $INSTALLED_SIZE
Depends: iptables
Recommends: iproute2
Section: net
Priority: optional
Homepage: https://tailscale.com
Description: Tailscale node agent and CLI (loong64 build from git main)
 Tailscale client and daemon built from upstream git revision
 $COMMIT with Go, statically linked for LoongArch64 (loong64).
CONTROL

cat > "$PKG/DEBIAN/preinst" <<'PREINST'
#!/bin/sh
set -e

# Migrate from the earlier hand-installed /opt/tailscale layout: remove only
# symlinks and the unit that point into /opt/tailscale so the packaged files
# and systemd unit can take over cleanly.
for link in \
  /usr/bin/tailscale \
  /usr/bin/tailscaled \
  /usr/sbin/tailscaled \
  /usr/share/bash-completion/completions/tailscale \
  /usr/share/fish/vendor_completions.d/tailscale.fish \
  /usr/share/zsh/site-functions/_tailscale; do
  if [ -L "$link" ]; then
    case "$(readlink "$link")" in
      /opt/tailscale/*) rm -f "$link" ;;
    esac
  fi
done

if [ -f /etc/systemd/system/tailscaled.service ] && \
   grep -q '/opt/tailscale/' /etc/systemd/system/tailscaled.service; then
  rm -f /etc/systemd/system/tailscaled.service
fi
PREINST

cat > "$PKG/DEBIAN/postinst" <<'POSTINST'
#!/bin/sh
set -e

if [ "$1" = "configure" ]; then
  if [ -x /usr/bin/systemctl ]; then
    systemctl daemon-reload >/dev/null 2>&1 || true
    systemctl enable tailscaled.service >/dev/null 2>&1 || true
  fi
  if [ -d /run/systemd/system ] && command -v deb-systemd-invoke >/dev/null 2>&1; then
    deb-systemd-invoke restart tailscaled.service >/dev/null 2>&1 || true
  elif [ -d /run/systemd/system ]; then
    systemctl restart tailscaled.service >/dev/null 2>&1 || true
  fi
fi
POSTINST

cat > "$PKG/DEBIAN/prerm" <<'PRERM'
#!/bin/sh
set -e

if [ "$1" = "remove" ] && [ -d /run/systemd/system ]; then
  if command -v deb-systemd-invoke >/dev/null 2>&1; then
    deb-systemd-invoke stop tailscaled.service >/dev/null 2>&1 || true
  else
    systemctl stop tailscaled.service >/dev/null 2>&1 || true
  fi
fi
PRERM

cat > "$PKG/DEBIAN/postrm" <<'POSTRM'
#!/bin/sh
set -e

if [ -d /run/systemd/system ]; then
  systemctl daemon-reload >/dev/null 2>&1 || true
fi
if [ "$1" = "purge" ]; then
  rm -rf /var/lib/tailscale /var/cache/tailscale
fi
POSTRM

chmod 0755 \
  "$PKG/DEBIAN/preinst" \
  "$PKG/DEBIAN/postinst" \
  "$PKG/DEBIAN/prerm" \
  "$PKG/DEBIAN/postrm"

# Every ELF in the package must be LoongArch.
while IFS= read -r -d '' f; do
  if file -b "$f" | grep -q ELF && ! file -b "$f" | grep -q 'LoongArch'; then
    echo "error: non-LoongArch ELF found in package: $f" >&2
    exit 1
  fi
done < <(find "$PKG" -type f -print0)

DEB="$OUT_DIR/$DEB_NAME"
dpkg-deb --build --root-owner-group "$PKG" "$DEB" >/dev/null
(cd "$OUT_DIR" && sha256sum "$DEB_NAME" > deb.sha256)
echo "built $DEB"
