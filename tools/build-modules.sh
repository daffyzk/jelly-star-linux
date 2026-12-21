#!/usr/bin/env bash
# build the out-of-tree modules against build/linux-7.3.3 (run tools/build-kernel.sh first)
# and collect them in out/jelly-modules:
#   connsys/   vendor wi-fi + bluetooth + gps stack (zinwa q25 drivers/mediatek, GPL), loaded by
#              rootfs/usr/lib/jelly/jelly-connsys.sh from /usr/lib/jelly/connsys
#   *.ko       snd-soc-jelly-audio (speaker, mic), jelly_lpm (low-power firmware handshake),
#              jelly-vcu + jelly-vcodec-dec (video decoder port, work in progress),
#              jelly_flash (rear flash lm3643, torch)
set -euo pipefail
top=$(cd "$(dirname "$0")/.." && pwd)
ksrc=$top/build/linux-7.3.3
out=$top/out/jelly-modules
mk=(make -C "$ksrc" ARCH=arm64 LLVM=1 -j"$(nproc)")
[ -f "$ksrc/Module.symvers" ] || { echo "build the kernel first: tools/build-kernel.sh" >&2; exit 1; }
rm -rf "$out"
mkdir -p "$out/connsys"

# vendor connsys stack: built in place (its makefiles use $(srctree)/drivers/misc/mediatek paths).
# gps: the CONFIG_MTK_COMBO_GPS make variables pick the gps drivers, the define gives wmt_drv
# its gps power on/off ops (without them opening /dev/stpgps fails with ENODEV)
"${mk[@]}" M=drivers/misc/mediatek ZINWA_DIR="$top/third_party/zinwa-q25-linux" \
	KCFLAGS="-Wno-error -Wno-strict-prototypes -DCONFIG_MTK_COMBO_GPS_MODULE=1" \
	CONFIG_MTK_COMBO_GPS=m CONFIG_MTK_GPS_SUPPORT=y modules
for m in btif_drv connadp connfem conn_md_drv ccci_util_lib ccmni ccci_auxadc ccci_md_all \
	wmt_drv wmt_chrdev_wifi wlan_drv_gen4m_6789 bt_drv_connac1x gps_drv_stp gps_pwr; do
	f=$(find "$ksrc/drivers/misc/mediatek" -name "$m.ko" | head -1)
	[ -n "$f" ] || { echo "missing $m.ko" >&2; exit 1; }
	cp "$f" "$out/connsys/"
done

# our modules: built from a copy under out/, so the repo stays free of build output
for m in jelly-audio jelly-lpm jelly-vcodec jelly-flash jelly-cam jelly-imu; do
	w=$top/out/modsrc/$m
	rm -rf "$w"
	mkdir -p "$(dirname "$w")"
	cp -a "$top/kernel/modules/$m" "$w"
	"${mk[@]}" M="$w" modules
	cp "$w"/*.ko "$out/"
done
find "$out" -name '*.ko' -exec llvm-strip --strip-debug {} +
# bionic programs for the gps android root (out/gnss-stubs)
"$top/tools/gnss/build-stubs.sh" >/dev/null
ls -l "$out" "$out/connsys"
