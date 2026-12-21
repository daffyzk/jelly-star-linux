#!/usr/bin/env bash
# build our stand-in libraries for the vpud android root (32-bit arm, bionic abi, no libc needed)
# into out/vcodec-stubs. copy them over the vendor ones in the android root (docs/video-decoder.md).
# needs: clang, ld.lld.
set -euo pipefail
top=$(cd "$(dirname "$0")/../.." && pwd)
o=$top/out/vcodec-stubs
mkdir -p "$o"
for c in "$top"/tools/vcodec/stubs/*.c; do
	n=$(basename "$c" .c).so
	clang --target=armv7a-linux-androideabi21 -mthumb -O2 -fPIC -shared -nostdlib -fuse-ld=lld \
		-Wl,-soname,"$n" -Wl,--hash-style=both -o "$o/$n" "$c"
done
ls -l "$o"
