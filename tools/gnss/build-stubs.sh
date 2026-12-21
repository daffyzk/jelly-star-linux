#!/usr/bin/env bash
# build our programs for the gnss android root (64-bit arm, bionic abi) into out/gnss-stubs:
#   propstub.so   android system properties from /etc/props (LD_PRELOAD)
#   jelly-gnss    runs the stock gps hal module, serves nmea on a unix socket
# they call into bionic's libc and libdl. without the ndk, each links against throwaway
# libc.so/libdl.so that only name the functions; the phone's real ones are used at run time.
# needs: clang, ld.lld.
set -euo pipefail
top=$(cd "$(dirname "$0")/../.." && pwd)
s=$top/tools/gnss
o=$top/out/gnss-stubs
mkdir -p "$o/fake"
cc=(clang --target=aarch64-linux-android31 -O2 -fPIC -nostdlib -fuse-ld=lld)
fake() {
	local lib=$1; shift
	for f in "$@"; do echo "void $f(void){}"; done > "$o/fake/$lib.c"
	"${cc[@]}" -w -shared -Wl,-soname,"$lib.so" -o "$o/fake/$lib.so" "$o/fake/$lib.c"
}
fake libc open read close write strlen unlink chmod socket bind listen accept send recv poll clock_gettime \
	sleep snprintf malloc pthread_create __libc_init
fake libdl dlopen dlsym dlerror
"${cc[@]}" -shared -Wl,-soname,propstub.so -o "$o/propstub.so" "$s/stubs/propstub.c" "$o/fake/libc.so"
"${cc[@]}" -pie -Wl,-e,_start -Wl,--dynamic-linker=/system/bin/linker64 -Wl,-z,now \
	-o "$o/jelly-gnss" "$s/jelly-gnss.c" "$o/fake/libc.so" "$o/fake/libdl.so"
ls -l "$o"
