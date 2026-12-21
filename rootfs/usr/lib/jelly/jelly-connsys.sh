#!/bin/sh
# load the vendor CONNSYS stack in dependency order, then power it up and
# switch wi-fi on. the modules live outside /lib/modules on purpose, so udev
# never autoloads them in the wrong order during early boot.
set -e
d=/usr/lib/jelly/connsys
for m in btif_drv connadp connfem conn_md_drv ccci_util_lib ccmni ccci_auxadc \
	ccci_md_all wmt_drv wmt_chrdev_wifi wlan_drv_gen4m_6789 gps_drv_stp gps_pwr; do
	grep -q "^$m " /proc/modules || insmod "$d/$m.ko"
done
exec /usr/lib/jelly/jelly-wmt-init
