#!/usr/bin/env bash
# pull the firmware this port needs out of YOUR OWN phone's backup (made by tools/dump-all.sh).
# nothing here is downloaded or shipped: the files are Unihertz/MediaTek property and the
# nvdata ones are calibration data unique to your phone (Wi-Fi/BT calibration, MAC addresses).
# keep the output private; never commit or publish it.
#
# usage: extract-firmware.sh [dump dir, default private/dump/mtk] [out dir, default private/firmware]
# needs: lpunpack (android-tools), debugfs (e2fsprogs)
set -euo pipefail
top=$(cd "$(dirname "$0")/.." && pwd)
dump=${1:-$top/private/dump/mtk}
out=${2:-$top/private/firmware}
work=$top/private/work
for t in lpunpack debugfs; do
	command -v $t >/dev/null || { echo "missing $t" >&2; exit 1; }
done
[ -f "$dump/parts/super.bin" ] && [ -f "$dump/parts/nvdata.bin" ] || {
	echo "need $dump/parts/super.bin and nvdata.bin (run tools/dump-all.sh first)" >&2; exit 1; }
mkdir -p "$out" "$work"

# vendor_a from the dynamic partition image
[ -f "$work/vendor_a.img" ] || lpunpack -p vendor_a "$dump/parts/super.bin" "$work/"

get() { # image, path in image, destination
	debugfs -R "dump $2 $3" "$1" >/dev/null 2>&1
	[ -s "$3" ] || { echo "not found: $2" >&2; rm -f "$3"; return 1; }
	echo "  $(basename "$3")"
}

echo "connsys (wi-fi, bluetooth, fm) and speaker amp firmware from vendor_a:"
for f in WMT_SOC.cfg BT_FW.cfg fm_cust.cfg soc_fm_v1_coeff.bin soc_fm_v1_patch.bin \
	soc2_2_ram_bt_1d_1_hdr.bin soc2_2_ram_bt_1e_1_hdr.bin \
	soc2_2_ram_mcu_1d_1_hdr.bin soc2_2_ram_mcu_1e_1_hdr.bin \
	soc2_2_ram_wifi_1d_1_hdr.bin soc2_2_ram_wifi_1e_1_hdr.bin \
	WIFI_RAM_CODE_soc2_2_1d_1.bin WIFI_RAM_CODE_soc2_2_1e_1.bin fs16xx_mono.fsm; do
	get "$work/vendor_a.img" "/firmware/$f" "$out/$f"
done

echo "per-device calibration and addresses from nvdata (private to this phone):"
for f in WIFI WIFI_CUSTOM BT_Addr; do
	get "$dump/parts/nvdata.bin" "/APCFG/APRDEB/$f" "$out/$f"
done
chmod 600 "$out"/*
echo "done: $out (copy to /lib/firmware on the phone)"
