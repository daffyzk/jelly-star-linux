#!/bin/bash
# add the omamobile and omarchy aarch64 package repos to arch linux arm on the jelly star
# and install the omamobile shell plus omarchy's base package list. runs on the phone as root,
# with internet access:
#   tools/jssh.sh 'bash -s' < tools/install-omamobile-packages.sh
# then run tools/jelly-omamobile-setup.sh the same way.
# the jelly star is not an official omamobile device: this installs their signed packages
# onto our own arch system. signing keys are only trusted if they match the pinned fingerprints.
set -euo pipefail
say() { printf '==> %s\n' "$*"; }

omamobile_commit=73b1ab7018082dfc0bc8adde093ff7330c97225f
keys_omamobile="6C84FE3D240709E70E27CC94B301F5EA62B249FE 20567593566EEEE2DD8864608632C8075EB94673"
key_omarchy=40DFB630FF42BCFFB047046CF0134EE680CAC571
raw=https://raw.githubusercontent.com/derekross/omamobile/$omamobile_commit

say "pacman keyring"
pacman-key --init >/dev/null 2>&1
pacman-key --populate archlinuxarm >/dev/null 2>&1

say "repos: [omamobile] and [omarchy] before [core]"
cat > /etc/pacman.d/omamobile-mirrorlist <<'EOF'
Server = https://pkgs.omamobile.org/stable/$arch
EOF
grep -q '^\[omamobile\]' /etc/pacman.conf || sed -i '0,/^\[core\]/s//[omamobile]\nInclude = \/etc\/pacman.d\/omamobile-mirrorlist\n\n[omarchy]\nServer = https:\/\/pkgs.omarchy.org\/stable\/$arch\n\n[core]/' /etc/pacman.conf

say "signing keys (pinned fingerprints only)"
tmp=$(mktemp -d)
curl -fsSL -o "$tmp/omamobile.gpg" "$raw/packages/omamobile-keyring/omamobile.gpg"
pacman-key --add "$tmp/omamobile.gpg" >/dev/null 2>&1
pacman-key --keyserver hkps://keys.openpgp.org --recv-keys "$key_omarchy" >/dev/null 2>&1
for fp in $keys_omamobile $key_omarchy; do
	pacman-key --list-keys "$fp" >/dev/null 2>&1 || { echo "key $fp not found" >&2; exit 1; }
	pacman-key --lsign-key "$fp" >/dev/null 2>&1
	echo "    trusted $fp"
done
pacman -Sy --noconfirm
pacman -S --noconfirm --needed omamobile-keyring omarchy-keyring
pacman-key --populate archlinuxarm omamobile omarchy >/dev/null 2>&1

say "omamobile shell and session"
pacman -S --noconfirm --needed hyprland quickshell omamobile-shell omamobile-omarchy \
	omamobile-owl-widgets omamobile-apps sddm uwsm seatd omarchy omarchy-settings \
	networkmanager squeekboard extra/mesa extra/vulkan-panfrost

say "sensors: iio-sensor-proxy for the sh3001 (auto-rotate, docs/sensors.md)"
pacman -S --noconfirm --needed iio-sensor-proxy

say "omarchy base packages, minus omamobile's skip list and what aarch64 lacks"
curl -fsSL -o "$tmp/skip" "$raw/rootfs/packages.omarchy-skip"
skip=$(sed -e 's/#.*//' -e 's/[[:space:]]//g' "$tmp/skip" | grep -v '^$' || true)
want=()
for p in $(sed -e 's/#.*//' -e 's/[[:space:]]//g' /usr/share/omarchy/install/omarchy-base.packages | grep -v '^$'); do
	echo "$skip" | grep -qx "$p" && continue
	[ "$p" = vi ] && continue # ex-vi-compat already provides vi
	pacman -Sp -dd "$p" >/dev/null 2>&1 && want+=("$p") || echo "    not built for aarch64: $p"
done
# two stray icons in Yaru are owned by two packages
pacman -S --noconfirm --needed --overwrite '/usr/share/icons/Yaru/*' "${want[@]}"
rm -rf "$tmp"
say "done; next: tools/jelly-omamobile-setup.sh"
