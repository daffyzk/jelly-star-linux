#!/bin/bash
# SPDX-License-Identifier: MIT
# configure an arch linux arm system on the unihertz jelly star for omamobile,
# after its packages are installed. runs on the phone as root:
#   tools/jssh.sh 'bash -s' < tools/jelly-omamobile-setup.sh
# adapted from omamobile's tools/r8q-install (MIT, github.com/derekross/omamobile).
# safe to run again: every step checks or overwrites its own files only.
set -euo pipefail
say() { printf '==> %s\n' "$*"; }

say "networkmanager drives wi-fi through wpa_supplicant; usb0 stays with systemd-networkd"
mkdir -p /etc/NetworkManager/conf.d
rm -f /etc/NetworkManager/conf.d/10-jelly-usb.conf
cat > /etc/NetworkManager/conf.d/10-jelly-unmanaged.conf <<'EOF'
# one list, since a second file's unmanaged-devices would replace this one:
# usb0 is the ssh lifeline to the host (systemd-networkd serves it); wlan1,
# p2p0 and ap0 are the gen4m driver's extra interfaces, so nm uses wlan0 only
[keyfile]
unmanaged-devices=interface-name:usb0;interface-name:wlan1;interface-name:p2p0;interface-name:ap0
EOF
# wpa_supplicant, not iwd: with this driver iwd always picks wpa3 (sae) on mixed wpa2/wpa3
# networks and some routers reject the association the driver builds after sae, which shows up
# as "wrong password". wpa_supplicant follows the profile's key-mgmt, so wpa-psk means wpa2.
cat > /etc/NetworkManager/conf.d/20-jelly-iwd.conf <<'EOF'
[device]
wifi.backend=wpa_supplicant
EOF
systemctl disable --now iwd.service 2>/dev/null || true
# carry iwd's saved wpa-psk networks over as nm profiles, without printing them
mkdir -p /etc/NetworkManager/system-connections
for f in /var/lib/iwd/*.psk; do
	[ -e "$f" ] || continue
	ssid=$(basename "$f" .psk)
	case $ssid in =*) continue ;; esac # hex-encoded names: left for the user
	out=/etc/NetworkManager/system-connections/$ssid.nmconnection
	[ -e "$out" ] && continue
	pass=$(sed -n 's/^Passphrase=//p' "$f")
	[ -n "$pass" ] || continue
	# private file, written under a private umask in a subshell only: a script-wide
	# 077 made omarchy's later steps create folders only root could read
	(umask 077; cat > "$out") <<EOF
[connection]
id=$ssid
type=wifi
autoconnect=true

[wifi]
mode=infrastructure
ssid=$ssid

[wifi-security]
key-mgmt=wpa-psk
psk=$pass

[ipv4]
method=auto

[ipv6]
method=auto
EOF
	chmod 600 "$out"
	echo "    migrated a saved network to nm"
done
unset pass

say "user alarm: groups, sudo, password lock"
id -u alarm >/dev/null 2>&1 || useradd -m -s /bin/bash alarm
for g in wheel video input seat audio render feedbackd; do
	getent group "$g" >/dev/null && usermod -aG "$g" alarm
done
printf '%%wheel ALL=(ALL:ALL) ALL\n' > /etc/sudoers.d/10-wheel
chmod 440 /etc/sudoers.d/10-wheel
visudo -cf /etc/sudoers.d/10-wheel >/dev/null
# a numeric pin on the lock's number pad (the owner sets it: passwd alarm).
# the password mode is broken on this phone for now: after the swipe up,
# squeekboard flips on and off ~5x/s on the empty field, and the ABC switch
# then fails to bring it back (notes/03-plan.md)
install -d -o alarm -g alarm /home/alarm/.config /home/alarm/.config/omamobile
echo pin > /home/alarm/.config/omamobile/credential
chown alarm:alarm /home/alarm/.config/omamobile/credential


say "suspend: s2idle only; the shell handles the power key"
mkdir -p /etc/systemd/sleep.conf.d /etc/systemd/logind.conf.d
rm -f /etc/systemd/sleep.conf.d/10-jelly-no-suspend.conf
cat > /etc/systemd/sleep.conf.d/10-jelly-s2idle.conf <<'EOF'
# the mt6789 firmware has no system suspend (psci), only s2idle: omamobile-sleepd
# suspends there once the screen is off behind the lock. no hibernation (no swap).
[Sleep]
AllowSuspend=yes
SuspendState=freeze
AllowHibernation=no
AllowSuspendThenHibernate=no
AllowHybridSleep=no
EOF
cat > /etc/systemd/logind.conf.d/10-jelly-keys.conf <<'EOF'
[Login]
HandlePowerKey=ignore
HandleSuspendKey=ignore
HandleHibernateKey=ignore
HandleLidSwitch=ignore
IdleAction=ignore
EOF
systemctl unmask --quiet sleep.target suspend.target
systemctl mask --quiet hibernate.target hybrid-sleep.target suspend-then-hibernate.target

say "sddm autologin into omarchy's session"
# omarchy-settings puts omarchy.desktop in /usr/local/share
session=""
for d in /usr/local/share/wayland-sessions /usr/share/wayland-sessions; do
	[ -f "$d/omarchy.desktop" ] && { session=omarchy.desktop; break; }
done
[ -n "$session" ] || { echo "error: omarchy.desktop is not installed" >&2; exit 1; }
mkdir -p /etc/sddm.conf.d /var/lib/sddm
cat > /etc/sddm.conf.d/autologin.conf <<EOF
[Autologin]
User=alarm
Session=$session
Relogin=true
EOF
printf '[Last]\nSession=%s\nUser=alarm\n' "$session" > /var/lib/sddm/state.conf
chown -R sddm:sddm /var/lib/sddm
echo "    session: $session"

say "omarchy patches for touch devices (omamobile-omarchy)"
omamobile-omarchy-patches apply --quiet || { omamobile-omarchy-patches status; exit 1; }
omamobile-omarchy-patches status | sed -n 's/^applied: /    applied: /p' | cut -c1-200

say "jelly star fixes for the omamobile shell (re-applied after upgrades by a pacman hook)"
/usr/lib/jelly/jelly-omamobile-patches

say "touchscreen: switch off the capacitive buttons under the screen (udev hwdb)"
systemd-hwdb update
udevadm trigger -s input -c change

say "omarchy's system setup, minus the steps that don't fit this phone"
OMARCHY_PATH=/usr/share/omarchy
install=$OMARCHY_PATH/install
skip=" post-install/pacman.sh hardware/pacman.sh config/snapper.sh hardware/network.sh config/lockscreen-pam.sh config/docker.sh config/firewall.sh "
# pacman.sh: x86_64 pacman.conf; snapper: needs btrfs (root is ext4);
# network.sh: disables systemd-networkd, which runs the usb lifeline;
# lockscreen-pam: replaced by omamobile's lock-pam below; docker and ufw: not installed
export OMARCHY_PATH OMARCHY_INSTALL=$install OMARCHY_INSTALL_USER=alarm OMARCHY_FIRST_INSTALL=1 OMARCHY_UPGRADE=0
export OMARCHY_INSTALL_LOG_FILE=/var/log/omarchy-install.log
export PATH="$OMARCHY_PATH/bin:$PATH"
# shellcheck disable=SC1091
source "$install/helpers/logging.sh"
start_install_log
for part in config hardware login post-install; do
	while read -r rel; do
		case $skip in *" $rel "*) continue ;; esac
		if run_logged "$install/$rel" >/dev/null 2>&1; then :; else echo "    fail $rel (see $OMARCHY_INSTALL_LOG_FILE)"; fi
	done < <(sed -n 's/^run_logged "\$OMARCHY_INSTALL\/\(.*\)"$/\1/p' "$install/$part/all.sh")
done
stop_install_log >/dev/null 2>&1 || true

say "lock screen pam"
/usr/lib/omamobile-omarchy/lock-pam --root /
[ -f /etc/pam.d/omarchy-lock-password ] || { echo "error: no /etc/pam.d/omarchy-lock-password" >&2; exit 1; }

say "services"
systemctl enable --quiet NetworkManager.service systemd-networkd.service systemd-resolved.service \
	sshd.service sddm.service bluetooth.service systemd-timesyncd.service
systemctl mask --quiet NetworkManager-wait-online.service
systemctl set-default graphical.target >/dev/null
echo "    default target: $(systemctl get-default)"

say "omarchy and omamobile user setup for alarm"
uid=$(id -u alarm)
as_user() {
	runuser -u alarm -- env -i HOME=/home/alarm USER=alarm LOGNAME=alarm SHELL=/bin/bash \
		PATH="$OMARCHY_PATH/bin:/usr/local/bin:/usr/bin" LANG=en_US.UTF-8 \
		XDG_RUNTIME_DIR="/run/user/$uid" DBUS_SESSION_BUS_ADDRESS="unix:path=/run/user/$uid/bus" \
		OMARCHY_PATH="$OMARCHY_PATH" OMARCHY_INSTALL="$OMARCHY_PATH/install" \
		OMARCHY_SETUP_CONTEXT=provision-owner OMARCHY_LOG_TO_STDOUT=1 "$@"
}
systemctl start "user@$uid.service" || echo "    no user manager; continuing without it"
# omarchy ships its user configs through /etc/skel, which only reaches users made
# after it was installed: copy it in as the user (omarchy-reinstall-configs does
# the same plus limine and plymouth refreshes that have no place on this phone)
runuser -u alarm -- cp -af /etc/skel/. /home/alarm/
as_user omarchy-provision-user --force --first-install > /var/log/jelly-provision-user.log 2>&1 \
	|| echo "    omarchy-provision-user failed (see /var/log/jelly-provision-user.log)"
as_user omamobile-setup-user >> /var/log/jelly-provision-user.log 2>&1 \
	|| echo "    omamobile-setup-user failed (see /var/log/jelly-provision-user.log)"
# pin lock, locked after each boot (the phone logs in by itself, then locks)
t=/home/alarm/.local/state/omarchy/toggles
mkdir -p /home/alarm/.config/omamobile "$t"
echo pin > /home/alarm/.config/omamobile/credential
touch "$t/lock-keypad" "$t/lock-on-start"
# sleep (s2idle) once the screen is off behind the lock: omamobile ships it off, and
# without it the phone stays fully awake with the screen off (a night drains the battery)
touch "$t/omamobile-sleep"
rm -f "$t/credential-password"
chown -R alarm:alarm /home/alarm/.config /home/alarm/.local
# the monitor profile last, so the user setup's own seed does not replace it
say "display profile: DSI-1 480x854 at scale 1"
install -d -o alarm -g alarm /home/alarm/.config/hypr
cat > /home/alarm/.config/hypr/monitors.lua <<'EOF'
-- jelly star: 3" 480x854 st7701 panel. at scale 1 it is already about the
-- 480-point-wide logical screen the omamobile shell is laid out for.
local omarchy_gdk_scale = 1
local omarchy_monitor_scale = 1

hl.env("GDK_SCALE", tostring(omarchy_gdk_scale))
hl.monitor({ output = "DSI-1", mode = "480x854", position = "0x0", scale = omarchy_monitor_scale })
hl.monitor({ output = "", mode = "preferred", position = "auto", scale = omarchy_monitor_scale })
EOF
chown -R alarm:alarm /home/alarm/.config
