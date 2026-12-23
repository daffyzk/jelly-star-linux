#!/usr/bin/env bash
# install arch linux arm onto the jelly star's userdata partition, from the host, while the
# phone runs our kernel and sits in the initramfs telnet shell (172.16.42.1, nothing on userdata).
#
# THIS FORMATS USERDATA: all android user data on the phone is erased. android itself comes back
# with `fastboot -w` plus flashing the stock boot_a from your backup.
#
# steps: verify the arch linux arm tarball (md5 + gpg), fetch verified alpine e2fsprogs for the
# initramfs, serve both over the usb link, mkfs.ext4 userdata, unpack arch, then add an overlay:
# this repo's rootfs/, the kernel modules, our out-of-tree modules, your own firmware
# (private/firmware), and your ssh public key for root.
#
# usage: install-rootfs.sh <ssh public key file>
# needs on the host: curl, gpg, python3. run after build-kernel.sh, build-modules.sh,
# extract-firmware.sh, and with the phone booted from that kernel.
set -euo pipefail
top=$(cd "$(dirname "$0")/.." && pwd)
pubkey=${1:?usage: install-rootfs.sh <ssh public key file>}
[ -f "$pubkey" ] || { echo "no such key file: $pubkey" >&2; exit 1; }
out=$top/out
w=$out/rootfs-install
srv=$w/srv
jsh() { python3 "$top/tools/jsh.py" "$@"; }
host=172.16.42.2
mkdir -p "$srv"

for f in "$out/modroot/lib/modules" "$out/jelly-modules/connsys" "$top/private/firmware/WMT_SOC.cfg"; do
	[ -e "$f" ] || { echo "missing $f (see docs/install.md for the order of steps)" >&2; exit 1; }
done
jsh 'echo telnet-ok' 10 | grep -q telnet-ok || { echo "no telnet shell at 172.16.42.1" >&2; exit 1; }

# 1. arch linux arm, verified
t=ArchLinuxARM-aarch64-latest.tar.gz
cd "$w"
if [ ! -f "$t.ok" ]; then
	for f in "$t" "$t.md5" "$t.sig"; do curl -fL -o "$f" "http://os.archlinuxarm.org/os/$f"; done
	md5sum -c "$t.md5"
	export GNUPGHOME=$w/gnupg
	mkdir -p -m 700 "$GNUPGHOME"
	# arch linux arm build system signing key
	gpg -q --keyserver hkps://keyserver.ubuntu.com --recv-keys 68B3537F39A313B3E574D06777193F152BDBE6A6
	gpg --verify "$t.sig" "$t"
	touch "$t.ok"
fi
ln -sf "$w/$t" "$srv/$t"

# 2. e2fsprogs for the initramfs (alpine, checked against its APKINDEX)
if [ ! -f "$srv/e2fs.tgz" ]; then
	idx=$out/initramfs/dl/APKINDEX
	[ -f "$idx" ] || { echo "run tools/build-initramfs.sh first" >&2; exit 1; }
	rm -rf "$w/e2fs"
	mkdir -p "$w/e2fs/root"
	for p in e2fsprogs e2fsprogs-libs libcom_err libblkid libuuid libeconf; do
		python3 "$top/tools/alpine-fetch.py" "$idx" "$p" "$w/e2fs/$p"
		cp -a "$w/e2fs/$p/data/." "$w/e2fs/root/"
	done
	tar -C "$w/e2fs/root" -czf "$srv/e2fs.tgz" .
fi

# 3. overlay
ov=$w/overlay
rm -rf "$ov"
mkdir -p "$ov/lib" "$ov/root/.ssh" "$ov/usr/lib/jelly/connsys" "$ov/lib/firmware"
cp -a "$top/rootfs/." "$ov/"
cp -a "$out/modroot/lib/modules" "$ov/lib/"
rel=$(ls "$ov/lib/modules")
rm -f "$ov/lib/modules/$rel/build" "$ov/lib/modules/$rel/source"
mkdir -p "$ov/lib/modules/$rel/extra"
cp "$out/jelly-modules/snd-soc-jelly-audio.ko" "$out/jelly-modules/jelly_lpm.ko" "$out/jelly-modules/jelly_flash.ko" "$out/jelly-modules/jelly-cam.ko" "$out/jelly-modules/s5kgm2.ko" "$out/jelly-modules/sh3001.ko" "$out/jelly-modules/st480ms.ko" "$ov/lib/modules/$rel/extra/"
cp "$out/jelly-modules/jelly-vcu.ko" "$out/jelly-modules/jelly-vcodec-dec.ko" "$ov/usr/lib/jelly/"
cp "$top/tools/vcodec/logdw.py" "$ov/usr/lib/jelly/"
# gps: jelly-gnss-setup builds the android root on the phone from these (docs/gnss.md)
mkdir -p "$ov/usr/lib/jelly/gnss"
cp "$top/tools/lpextract.py" "$top/tools/gnss/build-gnss-root.py" "$top/tools/gnss/props" \
	"$out/gnss-stubs/jelly-gnss" "$out/gnss-stubs/propstub.so" "$ov/usr/lib/jelly/gnss/"
cp "$out/jelly-modules/connsys/"*.ko "$ov/usr/lib/jelly/connsys/"
# jellycam, our camera app: built on the phone by tools/install-jellycam.sh
mkdir -p "$ov/usr/src"
cp -a "$top/apps/jellycam" "$ov/usr/src/"
rm -rf "$ov/usr/src/jellycam/build"
cp "$top/private/firmware/"* "$ov/lib/firmware/"
cp "$pubkey" "$ov/root/.ssh/authorized_keys"
# the initramfs falls back to its telnet shell after two boots that never reach this unit
mkdir -p "$ov/etc/systemd/system/multi-user.target.wants"
ln -s /usr/lib/systemd/system/jelly-boot-ok.service "$ov/etc/systemd/system/multi-user.target.wants/"
# video decoder: both units skip themselves until the android root exists (docs/video-decoder.md)
# gps: both units skip themselves until jelly-gnss-setup has built the android root
for u in jelly-logdw jelly-vcodec jelly-mnld jelly-gnss jelly-privacy-led jelly-wifi-announce; do
	ln -s /usr/lib/systemd/system/$u.service "$ov/etc/systemd/system/multi-user.target.wants/"
done
# red key: actions from ~/.config/jelly/redkey.json (docs/red-key.md), a user service
mkdir -p "$ov/etc/systemd/user/graphical-session.target.wants"
ln -s /usr/lib/systemd/user/jelly-redkey.service "$ov/etc/systemd/user/graphical-session.target.wants/"
# auto-rotate (omamobile's service; the shell's rotation lock tile drives it), docs/sensors.md
ln -s /usr/lib/systemd/user/omamobile-autorotate.service "$ov/etc/systemd/user/graphical-session.target.wants/"
# battery: keep the capacity the gauge driver learns across reboots
ln -s /usr/lib/systemd/system/jelly-battery.service "$ov/etc/systemd/system/multi-user.target.wants/"
mkdir -p "$ov/etc/systemd/system/timers.target.wants"
ln -s /usr/lib/systemd/system/jelly-battery-save.timer "$ov/etc/systemd/system/timers.target.wants/"
chmod 700 "$ov/root/.ssh"
chmod 600 "$ov/root/.ssh/authorized_keys" "$ov/lib/firmware/"*
tar -C "$ov" --owner=0 --group=0 --numeric-owner -czf "$srv/overlay.tgz" .

# 4. serve over the usb link
python3 -m http.server 8000 --bind "$host" --directory "$srv" >/dev/null 2>&1 &
srvpid=$!
trap 'kill $srvpid 2>/dev/null' EXIT
sleep 1

# 5. on the phone: find userdata by name, confirm, format, unpack
jsh "mkdir -p /tmp/e2fs && cd /tmp/e2fs && wget -q http://$host:8000/e2fs.tgz && tar xzf e2fs.tgz && rm e2fs.tgz && echo e2fs-ok" 60 | grep -q e2fs-ok
ud=$(jsh 'for d in /sys/class/block/sd*; do grep -q "^PARTNAME=userdata$" $d/uevent 2>/dev/null && echo /dev/$(basename $d); done' 20 | grep '^/dev/' | head -1)
[ -n "$ud" ] || { echo "userdata partition not found" >&2; exit 1; }
size=$(jsh "cat /sys/class/block/$(basename "$ud")/size" 10 | grep -E '^[0-9]+$')
echo
echo "userdata is $ud, $((size / 2 / 1024 / 1024)) GiB. Formatting it ERASES ALL ANDROID USER DATA."
read -r -p "type ERASE to continue: " ok
[ "$ok" = ERASE ] || { echo "stopped, nothing written"; exit 1; }
jsh "export LD_LIBRARY_PATH=/tmp/e2fs/usr/lib:/tmp/e2fs/lib; /tmp/e2fs/sbin/mkfs.ext4 -F -L alarm -E lazy_itable_init=1,lazy_journal_init=1 $ud && mkdir -p /mnt/root && mount -t ext4 $ud /mnt/root && echo mkfs-ok" 300 | tee /dev/stderr | grep -q mkfs-ok
echo "unpacking arch linux arm (several minutes)"
jsh "nohup sh -c 'wget -q -O - http://$host:8000/$t | tar xzf - -C /mnt/root; echo rc=\$? > /tmp/untar.done' > /tmp/untar.log 2>&1 &" 20
for _ in $(seq 1 180); do
	r=$(jsh 'cat /tmp/untar.done 2>/dev/null' 10 | grep '^rc=' || true)
	[ -n "$r" ] && break
	sleep 10
done
[ "$r" = rc=0 ] || { echo "unpack failed or timed out: ${r:-no result}" >&2; exit 1; }
jsh "cd /tmp && wget -q http://$host:8000/overlay.tgz && tar xzf overlay.tgz -C /mnt/root && rm overlay.tgz && sync && umount /mnt/root && echo overlay-ok" 120 | grep -q overlay-ok
echo "done. reboot the phone (from the telnet shell: reboot -f); it switches to arch on its own."
echo "then: ssh root@172.16.42.1 and follow docs/install.md from 'first boot of arch'."
