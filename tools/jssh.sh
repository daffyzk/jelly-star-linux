#!/usr/bin/env bash
# run a command (or a shell) as root on the phone's arch system over the usb link.
# the phone's host key changes with every reinstall, so it is not pinned.
exec ssh -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR \
	-o ConnectTimeout=10 root@172.16.42.1 "$@"
