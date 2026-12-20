#!/bin/bash
# first setup of arch linux arm on the jelly star, after tools/install-rootfs.sh and the first
# boot. runs on the phone as root, with internet (tools/phone-internet.sh until wi-fi works):
#   tools/jssh.sh 'bash -s' < tools/jelly-base-setup.sh
# safe to run again.
set -euo pipefail
say() { printf '==> %s\n' "$*"; }

say "system upgrade and the packages the jelly star services need"
pacman-key --init >/dev/null 2>&1
pacman-key --populate archlinuxarm >/dev/null 2>&1
pacman -Syu --noconfirm
pacman -S --noconfirm --needed gcc make iwd bluez bluez-utils alsa-utils alsa-ucm-conf libgpiod

say "arch's stock kernel package is never booted here (lk boots ours from boot_a)"
pacman -Q linux-aarch64 >/dev/null 2>&1 && pacman -Rdd --noconfirm linux-aarch64 || true

say "helpers from /usr/src/jelly"
gcc -O2 -Wall -o /usr/lib/jelly/jelly-wmt-init /usr/src/jelly/jelly-wmt-init.c
gcc -O2 -Wall -o /usr/lib/jelly/jelly-bt-vhci /usr/src/jelly/jelly-bt-vhci.c
gcc -O2 -Wall -o /usr/local/bin/jelly-hci-probe /usr/src/jelly/jelly-hci-probe.c

say "modules and services"
depmod -a "$(ls /lib/modules | head -1)"
systemctl enable --quiet jelly-connsys.service jelly-bt.service jelly-boot-ok.service \
	iwd.service bluetooth.service
say "done: reboot, then connect wi-fi (iwctl) and install omamobile (docs/install.md)"
