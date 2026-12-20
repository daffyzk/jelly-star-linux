#!/usr/bin/env bash
# give the phone internet through the host before its wi-fi works: an ssh reverse socks proxy
# (phone 127.0.0.1:1080 -> host), and pacman told to download through it. also sets the phone's
# clock from the host (it has no network time yet, and wrong time breaks tls and signatures).
# the tunnel dies with every phone reboot: run this again after each boot.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
o=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
tz=$(timedatectl show -p Timezone --value 2>/dev/null || echo UTC)
"$here/jssh.sh" "date -u -s @$(date -u +%s) >/dev/null; timedatectl set-timezone '$tz'; date"
ssh "${o[@]}" -f -N -R 127.0.0.1:1080 root@172.16.42.1
"$here/jssh.sh" 'grep -q "^XferCommand.*socks5" /etc/pacman.conf || sed -i "/^\[options\]/a XferCommand = /usr/bin/curl --socks5-hostname 127.0.0.1:1080 -L -C - -f -o %o %u" /etc/pacman.conf; curl -s --socks5-hostname 127.0.0.1:1080 -o /dev/null -w "internet via host: %{http_code}\n" https://archlinuxarm.org/'
echo "remove the XferCommand line from /etc/pacman.conf once wi-fi works"
