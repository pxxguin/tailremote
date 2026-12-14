#!/usr/bin/env bash
# Build a TailRemote .deb for Ubuntu / Debian (GNOME, KDE and other Wayland desktops).
#
#   VERSION=2.0.0 linux/packaging/debian/build-deb.sh [out-dir]
#
# Needs: cmake ninja-build pkg-config gcc libwayland-dev wayland-protocols
#        libpipewire-0.3-dev libsystemd-dev dpkg-dev python3 (esbuild/nodejs optional)
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$SCRIPT_DIR/../../.." && pwd)"
OUT_DIR="$(mkdir -p "${1:-$ROOT/dist}" && cd "${1:-$ROOT/dist}" && pwd)"
VERSION="${VERSION:-$(sed -n 's/^ *set(TAILREMOTE_VERSION "\(.*\)")/\1/p' "$ROOT/linux/CMakeLists.txt" | head -n1)}"
DEB_VERSION="${VERSION//-/\~}-1"
ARCH="$(dpkg --print-architecture)"
WORK="$(mktemp -d)"
trap 'rm -rf "$WORK"' EXIT

BUILD="$WORK/build"
PKG="$WORK/pkg"

cmake -S "$ROOT/linux" -B "$BUILD" -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DTAILREMOTE_VERSION="$VERSION"
cmake --build "$BUILD"
ctest --test-dir "$BUILD" --output-on-failure

if ! grep -q 'TAILREMOTE_HAS_PORTAL=1' "$BUILD/build.ninja"; then
    echo "error: portal backend not enabled; install libpipewire-0.3-dev and libsystemd-dev" >&2
    exit 1
fi

install -Dm755 "$BUILD/tailremote" "$PKG/usr/bin/tailremote"
strip --strip-all -R .comment -R .note.gnu.gold-version -R .note.ABI-tag "$PKG/usr/bin/tailremote"
install -Dm644 "$ROOT/linux/packaging/tailremote-host.service" \
    "$PKG/usr/lib/systemd/user/tailremote-host.service"
install -Dm644 "$ROOT/linux/packaging/tailremote.desktop" \
    "$PKG/usr/share/applications/tailremote.desktop"
install -dm755 "$PKG/usr/share/tailremote/web"
cp -a "$ROOT/web/." "$PKG/usr/share/tailremote/web/"
python3 "$ROOT/scripts/minify-web.py" "$PKG/usr/share/tailremote/web"
install -dm755 "$PKG/usr/share/icons/hicolor/scalable/apps" "$PKG/usr/share/icons/hicolor/180x180/apps"
ln -s /usr/share/tailremote/web/icon.svg "$PKG/usr/share/icons/hicolor/scalable/apps/tailremote.svg"
ln -s /usr/share/tailremote/web/icon-180.png "$PKG/usr/share/icons/hicolor/180x180/apps/tailremote.png"
install -Dm644 "$ROOT/LICENSE" "$PKG/usr/share/doc/tailremote/copyright"

# Shared-library dependencies straight from the binary.
mkdir -p "$WORK/shlib/debian"
printf 'Source: tailremote\n\nPackage: tailremote\nArchitecture: any\n' > "$WORK/shlib/debian/control"
SHLIBS="$(cd "$WORK/shlib" && dpkg-shlibdeps -O "$PKG/usr/bin/tailremote" | sed -n 's/^shlibs:Depends=//p')"

INSTALLED_KB="$(du -sk "$PKG" | cut -f1)"
install -dm755 "$PKG/DEBIAN"
cat > "$PKG/DEBIAN/control" <<EOF
Package: tailremote
Version: $DEB_VERSION
Architecture: $ARCH
Maintainer: TailRemote <https://github.com/LewisOrton/tailremote>
Installed-Size: $INSTALLED_KB
Depends: $SHLIBS, libva2, libva-drm2, xdg-desktop-portal, wl-clipboard
Recommends: xdg-desktop-portal-gnome | xdg-desktop-portal-kde, intel-media-va-driver | mesa-va-drivers, libgbm1, libcairo2, libpangocairo-1.0-0, libnotify-bin
Suggests: tailscale, ufw
Section: net
Priority: optional
Homepage: https://tailremote.com
Description: Native remote desktop host over Tailscale
 Pure-C11 remote desktop host that streams the Wayland desktop as hardware
 H.264/HEVC over P2P WebRTC to any browser on your tailnet or LAN.
 .
 On GNOME (Ubuntu), KDE and other desktops without wlroots screen capture,
 the screen and remote input go through xdg-desktop-portal; the first
 connection asks once for permission and later sessions are restored.
EOF
install -m755 "$SCRIPT_DIR/postinst" "$PKG/DEBIAN/postinst"

DEB="$OUT_DIR/tailremote_${DEB_VERSION}_${ARCH}.deb"
dpkg-deb --root-owner-group -Zxz -b "$PKG" "$DEB"
ls -lh "$DEB"
