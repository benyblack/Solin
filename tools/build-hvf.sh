#!/bin/sh
set -eu

if [ "$(uname -s)-$(uname -m)" != Darwin-arm64 ]; then
    echo "The native HVF build requires an Apple silicon Mac." >&2
    exit 1
fi

root=$(CDPATH= cd -- "$(dirname "$0")/.." && pwd)
prefix=$(brew --prefix)
python=$prefix/bin/python3
if [ ! -x "$python" ] || ! command -v ninja >/dev/null ||
   ! pkg-config --exists glib-2.0 pixman-1 libjpeg libpng slirp ||
   [ ! -f "$prefix/opt/dtc/include/libfdt.h" ]; then
    echo "Install the build dependencies with brew install python pkgconf ninja glib pixman jpeg-turbo libpng dtc libslirp." >&2
    exit 1
fi

version=10.0.16
sha256=6b7fb4f4b68a5c499daf711ef5f73e6a0577f050ab95d49377459e67bbb41812
destination=${SOLIN_HVF_INSTALL_DIR:-"$HOME/Library/Application Support/Solin"}
mkdir -p "$destination"
work=$(mktemp -d)
pending=
cleanup() {
    rm -rf "$work"
    if [ -n "$pending" ]; then rm -f "$pending"; fi
}
trap cleanup EXIT
trap 'exit 1' HUP INT TERM

archive=qemu-$version.tar.xz
cd "$work"
curl --fail --location --silent --show-error --retry 2 -o "$archive" "https://download.qemu.org/$archive"
printf '%s  %s\n' "$sha256" "$archive" | shasum -a 256 -c
tar -xf "$archive"
patch -d "qemu-$version" -p1 < "$root/tools/qemu-vnc-refresh.patch"
mkdir build
cd build
../qemu-$version/configure --python="$python" --target-list=aarch64-softmmu \
    --without-default-features --disable-download --disable-install-blobs --disable-docs \
    --disable-tcg --enable-hvf --enable-cocoa --enable-vnc --enable-vnc-jpeg --enable-png --enable-pixman \
    --enable-slirp --enable-fdt=system --extra-cflags="-I$prefix/opt/dtc/include" --extra-ldflags="-L$prefix/opt/dtc/lib"
ninja qemu-system-aarch64
codesign --verify qemu-system-aarch64
mkdir -p "$destination/keymaps"
install -m 644 "../qemu-$version/pc-bios/keymaps/en-us" "$destination/keymaps/en-us"
pending=$(mktemp "$destination/.qemu.XXXXXX")
install -m 755 qemu-system-aarch64 "$pending"
mv "$pending" "$destination/qemu-system-aarch64"
pending=
printf 'Installed the Solin HVF emulator at %s/qemu-system-aarch64\n' "$destination"
