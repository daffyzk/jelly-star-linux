#!/usr/bin/env bash
# set up the kernel source tree for the jelly star from public sources:
#   1. linux 7.3.3 from kernel.org (sha256 checked against kernel.org's signed list)
#   2. the zinwa q25 mt6789 port at a pinned commit (soc patches, base config, vendor drivers)
#   3. this repo's patches on top (kernel/patches, kernel/vendor-drivers)
# result: build/linux-7.3.3, ready for tools/build-kernel.sh. does not touch the phone.
# run again with --force to start over from a clean tree.
set -euo pipefail
top=$(cd "$(dirname "$0")/.." && pwd)
ver=7.3.3
zinwa_url=https://github.com/wolf109909/zinwa-q25-linux.git
zinwa_commit=ce9e3a4499b47393da6cb59ee96505d52fe92610
tp=$top/third_party
zinwa=$tp/zinwa-q25-linux
build=$top/build
ksrc=$build/linux-$ver

if [ "${1:-}" = --force ]; then rm -rf "$ksrc"; fi
if [ -e "$ksrc" ]; then
	echo "$ksrc exists; use --force to recreate it" >&2
	exit 1
fi
mkdir -p "$tp" "$build"

# 1. kernel tarball
tar=$tp/linux-$ver.tar.xz
if [ ! -f "$tar" ]; then
	curl -fL -o "$tar.part" "https://cdn.kernel.org/pub/linux/kernel/v7.x/linux-$ver.tar.xz"
	mv "$tar.part" "$tar"
fi
curl -fsSL -o "$tp/sha256sums.asc" https://cdn.kernel.org/pub/linux/kernel/v7.x/sha256sums.asc
if command -v gpg >/dev/null && gpg --verify "$tp/sha256sums.asc" 2>/dev/null; then
	echo "sha256sums.asc: good signature"
else
	echo "warning: could not verify the signature of sha256sums.asc (import the kernel.org" >&2
	echo "         autosigner key to check it: gpg --locate-keys autosigner@kernel.org)" >&2
fi
want=$(grep " linux-$ver.tar.xz\$" "$tp/sha256sums.asc" | cut -d' ' -f1)
have=$(sha256sum "$tar" | cut -d' ' -f1)
[ -n "$want" ] && [ "$want" = "$have" ] || { echo "linux-$ver.tar.xz: sha256 mismatch" >&2; exit 1; }
echo "linux-$ver.tar.xz: sha256 ok"

# 2. zinwa q25 port, pinned
if [ ! -d "$zinwa/.git" ]; then
	git clone --filter=blob:none --no-checkout "$zinwa_url" "$zinwa"
	git -C "$zinwa" sparse-checkout set patches cachyos drivers src
fi
git -C "$zinwa" fetch --quiet origin "$zinwa_commit" 2>/dev/null || true
git -C "$zinwa" checkout --quiet "$zinwa_commit"
echo "zinwa-q25-linux at $(git -C "$zinwa" rev-parse --short HEAD)"

# 3. tree: tarball, zinwa patches, ours
echo "unpacking linux-$ver"
tar -C "$build" -xf "$tar"
apply() {
	echo "  $(basename "$1")"
	patch -d "$ksrc" -p1 -s -N < "$1"
}
echo "zinwa patches:"
for p in "$zinwa"/patches/cachyos-7.3/*.patch "$zinwa"/patches/mt6789-soc/*.patch; do apply "$p"; done
echo "jelly star patches:"
for p in "$top"/kernel/patches/*.patch; do apply "$p"; done

# vendor drivers (connsys wi-fi/bt and their ccci helpers), built out of tree from
# drivers/misc/mediatek; their makefiles include $(ZINWA_DIR)/drivers/include
cp -a "$zinwa/drivers/mediatek" "$ksrc/drivers/misc/mediatek"
echo "vendor driver patches:"
for p in "$top"/kernel/vendor-drivers/*.patch; do apply "$p"; done

echo "done: $ksrc"
echo "next: tools/build-kernel.sh"
