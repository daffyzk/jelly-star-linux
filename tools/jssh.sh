#!/usr/bin/env bash
# run a command (or a shell) as root on the phone's arch system: over the usb link, or over
# wi-fi when the usb link is down (the cable is in use, e.g. for a usb device on the phone).
# JELLY_WIFI_IP sets the phone's wi-fi address for the fallback; JELLY_HOST forces a host.
# the phone's host key changes with every reinstall, so it is not pinned.
opts=(-o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR)
host=${JELLY_HOST:-}
if [ -z "$host" ]; then
	host=172.16.42.1
	if [ -n "${JELLY_WIFI_IP:-}" ] && ! ping -c 1 -W 1 "$host" >/dev/null 2>&1; then
		host=$JELLY_WIFI_IP
	fi
fi
exec ssh "${opts[@]}" -o ConnectTimeout=10 root@"$host" "$@"
