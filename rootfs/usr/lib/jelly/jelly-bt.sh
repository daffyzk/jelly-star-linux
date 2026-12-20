#!/bin/sh
# load the connsys bluetooth driver (wi-fi's stack must already be up, see
# jelly-connsys.service), then bridge /dev/stpbt to a bluez controller
set -e
d=/usr/lib/jelly/connsys
grep -q "^bt_drv_connac1x " /proc/modules || insmod "$d/bt_drv_connac1x.ko"
for i in $(seq 1 20); do
	[ -c /dev/stpbt ] && break
	sleep 0.25
done
exec /usr/lib/jelly/jelly-bt-vhci
