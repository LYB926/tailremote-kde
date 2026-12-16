#!/usr/bin/env bash
set -euo pipefail

# Build universal portable .tar.gz and Debian/Ubuntu .deb packages for tailremote-kde.
# Usage:
#   package-linux.sh --binary <path/to/tailremote> --version <ver> --arch <x86_64|aarch64> \
#                    --out-dir <dir> [--deb] [--tarball]

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
BINARY=""
VERSION=""
ARCH="$(uname -m)"
OUT_DIR="dist"
MAKE_DEB=0
MAKE_TARBALL=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --binary)  BINARY="$2"; shift 2 ;;
        --version) VERSION="$2"; shift 2 ;;
        --arch)    ARCH="$2"; shift 2 ;;
        --out-dir) OUT_DIR="$2"; shift 2 ;;
        --deb)     MAKE_DEB=1; shift ;;
        --tarball) MAKE_TARBALL=1; shift ;;
        *) echo "Unknown argument: $1" >&2; exit 1 ;;
    esac
done

if [[ -z "$BINARY" || ! -f "$BINARY" || -z "$VERSION" ]]; then
    echo "Usage: $0 --binary <tailremote> --version <ver> [--arch x86_64|aarch64] [--out-dir dist] [--deb] [--tarball]" >&2
    exit 1
fi
if [[ $MAKE_DEB -eq 0 && $MAKE_TARBALL -eq 0 ]]; then
    MAKE_DEB=1
    MAKE_TARBALL=1
fi

mkdir -p "$OUT_DIR"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

STAGE="$WORK/stage"
mkdir -p \
    "$STAGE/usr/bin" \
    "$STAGE/usr/lib/systemd/user" \
    "$STAGE/usr/share/tailremote/web" \
    "$STAGE/usr/share/applications" \
    "$STAGE/usr/share/icons/hicolor/scalable/apps" \
    "$STAGE/usr/share/icons/hicolor/180x180/apps" \
    "$STAGE/usr/share/licenses/tailremote-kde"

install -m755 "$BINARY" "$STAGE/usr/bin/tailremote"
strip --strip-all -R .comment -R .note.gnu.gold-version -R .note.ABI-tag "$STAGE/usr/bin/tailremote" || true

install -m644 "$ROOT_DIR/linux/packaging/tailremote-host.service" \
    "$STAGE/usr/lib/systemd/user/tailremote-host.service"
install -m755 "$ROOT_DIR/linux/packaging/waybar-tailremote.sh" \
    "$STAGE/usr/share/tailremote/waybar-tailremote.sh"
install -m644 "$ROOT_DIR/linux/packaging/99-tailremote-uinput.rules" \
    "$STAGE/usr/share/tailremote/99-tailremote-uinput.rules"
install -m644 "$ROOT_DIR/linux/packaging/tailremote.desktop" \
    "$STAGE/usr/share/applications/tailremote.desktop"
cp -a "$ROOT_DIR/web/." "$STAGE/usr/share/tailremote/web/"
python3 "$ROOT_DIR/scripts/minify-web.py" "$STAGE/usr/share/tailremote/web"

ln -sf /usr/share/tailremote/web/icon.svg \
    "$STAGE/usr/share/icons/hicolor/scalable/apps/tailremote.svg"
ln -sf /usr/share/tailremote/web/icon-180.png \
    "$STAGE/usr/share/icons/hicolor/180x180/apps/tailremote.png"
if [[ -f "$ROOT_DIR/LICENSE" ]]; then
    install -m644 "$ROOT_DIR/LICENSE" "$STAGE/usr/share/licenses/tailremote-kde/LICENSE"
fi

if [[ $MAKE_TARBALL -eq 1 ]]; then
    TAR_NAME="tailremote-kde-${VERSION}-linux-${ARCH}"
    TAR_ROOT="$WORK/${TAR_NAME}"
    mkdir -p "$TAR_ROOT"
    cp -a "$STAGE/usr/." "$TAR_ROOT/"

    cat > "$TAR_ROOT/install.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
SRC="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
PREFIX="${PREFIX:-/usr}"
if [[ $EUID -ne 0 ]]; then
    echo "Please run with sudo: sudo ./install.sh" >&2
    exit 1
fi
install -Dm755 "$SRC/bin/tailremote" "${PREFIX}/bin/tailremote"
install -Dm644 "$SRC/lib/systemd/user/tailremote-host.service" "${PREFIX}/lib/systemd/user/tailremote-host.service"
install -Dm644 "$SRC/share/applications/tailremote.desktop" "${PREFIX}/share/applications/tailremote.desktop"
install -Dm644 "$SRC/share/tailremote/99-tailremote-uinput.rules" "${PREFIX}/share/tailremote/99-tailremote-uinput.rules"
install -Dm755 "$SRC/share/tailremote/waybar-tailremote.sh" "${PREFIX}/share/tailremote/waybar-tailremote.sh"
rm -rf "${PREFIX}/share/tailremote/web"
mkdir -p "${PREFIX}/share/tailremote/web"
cp -a "$SRC/share/tailremote/web/." "${PREFIX}/share/tailremote/web/"
install -dm755 "${PREFIX}/share/icons/hicolor/scalable/apps" "${PREFIX}/share/icons/hicolor/180x180/apps"
ln -sf "${PREFIX}/share/tailremote/web/icon.svg" "${PREFIX}/share/icons/hicolor/scalable/apps/tailremote.svg"
ln -sf "${PREFIX}/share/tailremote/web/icon-180.png" "${PREFIX}/share/icons/hicolor/180x180/apps/tailremote.png"
if [[ "${PREFIX}" != "/usr" ]]; then
    sed -i "s|/usr/bin/tailremote|${PREFIX}/bin/tailremote|g" \
        "${PREFIX}/lib/systemd/user/tailremote-host.service" \
        "${PREFIX}/share/applications/tailremote.desktop"
fi
cat <<'MSG'
TailRemote KDE installed!

Next steps (as your desktop user, without sudo):
  1. Pre-authorize KDE ScreenCast/RemoteDesktop portal once:
       tailremote authorize
  2. (Recommended for lockscreen unlock & virtual monitors) Enable /dev/uinput access:
       sudo install -Dm644 /usr/share/tailremote/99-tailremote-uinput.rules /etc/udev/rules.d/99-tailremote-uinput.rules
       sudo udevadm control --reload-rules && sudo udevadm trigger /dev/uinput
       sudo usermod -aG input "$USER"   # then re-login
  3. Enable background service:
       systemctl --user daemon-reload
       systemctl --user enable --now tailremote-host.service
MSG
EOF
    chmod 755 "$TAR_ROOT/install.sh"

    cat > "$TAR_ROOT/uninstall.sh" <<'EOF'
#!/usr/bin/env bash
set -euo pipefail
PREFIX="${PREFIX:-/usr}"
if [[ $EUID -ne 0 ]]; then
    echo "Please run with sudo: sudo ./uninstall.sh" >&2
    exit 1
fi
rm -f "${PREFIX}/bin/tailremote" \
      "${PREFIX}/lib/systemd/user/tailremote-host.service" \
      "${PREFIX}/share/applications/tailremote.desktop" \
      "${PREFIX}/share/icons/hicolor/scalable/apps/tailremote.svg" \
      "${PREFIX}/share/icons/hicolor/180x180/apps/tailremote.png"
rm -rf "${PREFIX}/share/tailremote" "${PREFIX}/share/licenses/tailremote-kde"
echo "TailRemote KDE uninstalled."
EOF
    chmod 755 "$TAR_ROOT/uninstall.sh"

    tar -C "$WORK" -czf "$OUT_DIR/${TAR_NAME}.tar.gz" "$TAR_NAME"
    echo "Created $OUT_DIR/${TAR_NAME}.tar.gz"
fi

if [[ $MAKE_DEB -eq 1 ]]; then
    case "$ARCH" in
        x86_64|amd64)  DEB_ARCH="amd64" ;;
        aarch64|arm64) DEB_ARCH="arm64" ;;
        *) echo "Unsupported Debian arch: $ARCH" >&2; exit 1 ;;
    esac

    # Ensure valid Debian version (starts with digit; '-' -> '~' for pre-releases)
    DEB_VER="${VERSION//-/\~}"
    if [[ ! "$DEB_VER" =~ ^[0-9] ]]; then
        DEB_VER="0.${DEB_VER}"
    fi

    DEB_ROOT="$WORK/deb"
    mkdir -p "$DEB_ROOT/DEBIAN"
    cp -a "$STAGE/." "$DEB_ROOT/"

    DEPS="libc6 (>= 2.38), libwayland-client0, libpipewire-0.3-0t64 | libpipewire-0.3-0, libdbus-1-3, wl-clipboard, curl"
    if ldd "$STAGE/usr/bin/tailremote" | grep -q 'libei\.so'; then
        DEPS="${DEPS}, libei1"
    fi
    if ldd "$STAGE/usr/bin/tailremote" | grep -q 'libssl\.so'; then
        DEPS="${DEPS}, libssl3t64 | libssl3"
    fi

    INSTALLED_KB="$(du -sk "$DEB_ROOT/usr" | awk '{print $1}')"

    cat > "$DEB_ROOT/DEBIAN/control" <<EOF
Package: tailremote-kde
Version: ${DEB_VER}
Section: net
Priority: optional
Architecture: ${DEB_ARCH}
Installed-Size: ${INSTALLED_KB}
Provides: tailremote
Conflicts: tailremote
Depends: ${DEPS}
Recommends: xdg-desktop-portal-kde, libkscreen-bin | kscreen, libnotify-bin
Maintainer: tailremote-kde contributors <noreply@github.com>
Homepage: https://github.com/LYB926/tailremote-kde
Description: Pure-C11 remote desktop host for KDE Plasma 6 Wayland & Hyprland
 TailRemote is a zero-client, hardware-accelerated WebRTC remote desktop host
 over Tailscale. This package includes first-class KDE Plasma 6 Wayland support
 (XDG ScreenCast/RemoteDesktop Portal, PipeWire DMA-BUF, uinput/libei input,
 Plasma StatusNotifierItem tray, kdeglobals theme sync, and virtual displays).
EOF

    cat > "$DEB_ROOT/DEBIAN/postinst" <<'EOF'
#!/bin/sh
set -e
if [ "$1" = "configure" ]; then
    echo ""
    echo "==> TailRemote KDE installed."
    echo "==> Run as your desktop user (without sudo):"
    echo "      tailremote authorize"
    echo "      systemctl --user daemon-reload"
    echo "      systemctl --user enable --now tailremote-host.service"
    echo "==> Optional (for KDE lockscreen unlock & virtual displays via /dev/uinput):"
    echo "      sudo install -Dm644 /usr/share/tailremote/99-tailremote-uinput.rules /etc/udev/rules.d/99-tailremote-uinput.rules"
    echo "      sudo udevadm control --reload-rules && sudo udevadm trigger /dev/uinput"
    echo "      sudo usermod -aG input \"\$USER\"   # then re-login"
    echo ""
fi
exit 0
EOF
    chmod 755 "$DEB_ROOT/DEBIAN/postinst"

    DEB_OUT="$OUT_DIR/tailremote-kde_${DEB_VER}_${DEB_ARCH}.deb"
    dpkg-deb --build --root-owner-group "$DEB_ROOT" "$DEB_OUT"
    echo "Created $DEB_OUT"
fi
