#!/bin/sh
# one s2idle cycle with an rtc alarm, logged to /root/sleeptest.log, then the usb gadget is
# rebound so ssh over usb comes back. usage: sleeptest.sh <seconds> [radios-off]
secs=${1:-20}
log=/root/sleeptest.log
g=/sys/kernel/config/usb_gadget/js
{
	echo "== $(date +%T.%N) start, alarm in $secs s, radios-off=${2:-no}"
	if [ "$2" = radios-off ]; then nmcli radio wifi off; bluetoothctl power off >/dev/null; sleep 2; fi
	grep -E "rtc|pmic-keys|137 Level" /proc/interrupts
	cat /sys/power/suspend_stats/success
	t0=$(date +%s)
	rtcwake -d rtc0 -m freeze -s "$secs"
	t1=$(date +%s)
	echo "== $(date +%T.%N) back, wall-clock time asleep-or-not: $((t1 - t0)) s"
	grep -E "rtc|pmic-keys|137 Level" /proc/interrupts
	cat /sys/power/suspend_stats/success
	for w in /sys/class/wakeup/*; do echo "$(cat $w/name) events=$(cat $w/event_count) wakeups=$(cat $w/wakeup_count)"; done
	dmesg | grep -iE "PM: |wakeup|EIRQ" | tail -8
	if [ "$2" = radios-off ]; then nmcli radio wifi on; bluetoothctl power on >/dev/null; fi
	echo "" > $g/UDC; sleep 1; echo musb-hdrc.3.auto > $g/UDC
	echo "== gadget rebound"
} > $log 2>&1
