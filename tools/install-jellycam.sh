#!/bin/bash
# build and install jellycam, our camera app (apps/jellycam), on the phone. install-rootfs.sh
# puts its source in /usr/src/jellycam; this installs the build dependencies, builds it there and
# installs it to /usr/local. runs on the phone as root, with internet access:
#   tools/jssh.sh 'bash -s' < tools/install-jellycam.sh
# to update an installed phone from this repo first:
#   tar -C apps -cf - jellycam | tools/jssh.sh 'rm -rf /usr/src/jellycam; tar -C /usr/src -xf -'
set -euo pipefail
say() { printf '==> %s\n' "$*"; }
src=/usr/src/jellycam
[ -f "$src/meson.build" ] || { echo "no source in $src (see the comment at the top)" >&2; exit 1; }

say "build dependencies"
pacman -S --noconfirm --needed base-devel meson gtk4 libepoxy libjpeg-turbo libdrm ffmpeg libpulse

say "build"
cd "$src"
if [ -d build ]; then
	meson setup --reconfigure --prefix=/usr/local build
else
	meson setup --prefix=/usr/local build
fi
ninja -C build

say "install"
ninja -C build install
update-desktop-database /usr/local/share/applications 2>/dev/null || true
say "done: Jellycam is in the app drawer"
