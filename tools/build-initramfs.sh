#!/usr/bin/env bash
# fetch and build what the initramfs needs, into out/initramfs:
#   - alpine busybox-static, busybox-extras (telnetd, udhcpd) and musl, each package checked
#     against alpine's APKINDEX (size, control sha1, data sha256) by tools/alpine-fetch.py
#   - our small freestanding helpers (i2cprobe, gpioset, peek, reboot-bootloader)
# needs: clang, ld.lld, curl. does not touch the phone.
set -euo pipefail
top=$(cd "$(dirname "$0")/.." && pwd)
o=$top/out/initramfs
mkdir -p "$o/dl"

if [ ! -f "$o/dl/data/bin/busybox.static" ]; then
	base=https://dl-cdn.alpinelinux.org/alpine/latest-stable/main/aarch64
	curl -fsSL -o "$o/dl/APKINDEX.tar.gz" "$base/APKINDEX.tar.gz"
	tar -C "$o/dl" -xzf "$o/dl/APKINDEX.tar.gz" APKINDEX
	for p in busybox-static busybox-extras musl; do
		python3 "$top/tools/alpine-fetch.py" "$o/dl/APKINDEX" "$p" "$o/dl"
	done
fi

cc=(clang --target=aarch64-linux-gnu -ffreestanding -fno-builtin -nostdlib -static -O2 -fno-stack-protector -fuse-ld=lld)
for t in i2cprobe gpioset peek reboot-bootloader; do
	"${cc[@]}" -o "$o/$t" "$top/initramfs/$t.c"
done
ls -l "$o"
