# Installing Linux and Omamobile on a Unihertz Jelly Star

This is the procedure that put Arch Linux ARM and Omamobile on the first Jelly Star. It has been
done on **one phone only**. Read the whole page before you start, and read
[recovery.md](recovery.md) too.

## Before you start

- **You will lose your Android data.** Unlocking the bootloader wipes it, and Linux takes over the
  whole `userdata` partition. Android can be restored from your own backup (step 1).
- **Touchscreen:** the first phone has a replacement screen whose touch controller is a Goodix
  GT917S, which mainline Linux supports. Stock Jelly Stars use a Chipsemi CHSC5xxx controller,
  which has no Linux driver yet. With a stock screen, the display works but touch will not.
- **Battery:** the charge voltage stays at the charger's default of 4.20 V (stock uses higher).
  The battery charges to roughly 85-90% as a result. That's deliberate.
- The phone needs to be a Jelly Star on Android 13 firmware (`g58v89c2k_dfl_tee` bootloader).
  Other firmware versions may place memory differently.
- Nothing in this repository contains Unihertz, MediaTek or Google files. The firmware the port
  needs is copied out of **your own** backup in step 3, and stays on your computer.

### Host computer

An x86_64 or arm64 Linux PC. Packages, by Arch name:
`git curl gnupg python base-devel bc cpio clang lld llvm android-tools e2fsprogs`.
`android-tools` provides `fastboot`, `adb`, `mkbootimg` and `lpunpack`. About 30 GB of free disk
space is needed (backup ~11 GB, kernel tree ~7 GB).

## 1. Full backup with mtkclient

The MT6789 boot ROM lets [mtkclient](https://github.com/bkerler/mtkclient) read and write every
partition with MediaTek's own download agent (the Jelly Star is not locked against that). That
is also the way back from a phone that no longer boots, so do this first.

```sh
tools/setup-mtkclient.sh        # clones mtkclient at the tested commit, into third_party/
# install mtkclient's udev rules (third_party/mtkclient/Setup/Linux) and replug
tools/dump-all.sh               # writes private/dump/mtk, about 11 GB
```

`dump-all.sh` waits for the phone. Power it off, plug it in, then hold the power button for
about 15 seconds and release it: the preloader connects and the dump starts. It only reads.
Keep `private/dump/` safe. It holds your phone's unique calibration data and is the only copy of
the stock firmware you have.

## 2. Unlock the bootloader

1. In Android: Settings > About phone, tap the build number 7 times. Then Settings > System >
   Developer options: turn on **OEM unlocking** and **USB debugging**.
2. `adb reboot bootloader`
3. **Hold Volume Up**, and while holding it run `fastboot flashing unlock`. Pressing the key
   after the prompt appears timed out every time on the first phone.
4. `fastboot getvar unlocked` must say `yes`. Android wipes itself and boots again.

`fastboot boot` (booting an image without flashing) is not supported by this bootloader, so every
test kernel has to be flashed to `boot_a`. Slot B is empty on these phones: never run
`fastboot set_active b`.

## 3. Firmware from your backup

```sh
tools/extract-firmware.sh       # private/dump/mtk -> private/firmware
```

This copies the Wi-Fi, Bluetooth and speaker-amp firmware out of your own `vendor_a`, and the
Wi-Fi/Bluetooth calibration and MAC addresses out of your own `nvdata`. Don't share these files.

## 4. Build the kernel

```sh
tools/prepare-tree.sh           # linux 7.3.3 + zinwa q25 mt6789 patches + ours -> build/
tools/build-initramfs.sh        # busybox from alpine + small helpers -> out/initramfs
tools/build-kernel.sh           # -> out/boot-jellystar.img
tools/build-modules.sh          # wi-fi/bt stack, audio, low-power, video -> out/jelly-modules
```

The boot image carries the kernel, the device tree and a small initramfs. That initramfs brings
up USB networking and a telnet shell, then hands over to Arch on `userdata` once it is installed.

## 5. Flash and boot

```sh
adb reboot bootloader           # from android; from our initramfs: reboot-bootloader
fastboot flash boot_a out/boot-jellystar.img
fastboot reboot
```

The phone shows a few log lines, and then appears on the PC as a USB network adapter. The PC
gets 172.16.42.2 by DHCP; if your network manager ignores it, set that address by hand. Then
`telnet 172.16.42.1` gives a root shell, and `tools/jsh.py '<command>'` runs one command there.

## 6. Install Arch Linux ARM

```sh
tools/install-rootfs.sh ~/.ssh/id_ed25519.pub
```

This one **formats `userdata`**. It asks you to type `ERASE` first. It verifies and unpacks Arch
Linux ARM, then adds this repo's `rootfs/`, the kernel modules, your firmware and your SSH key
for root. Then, in the telnet shell, run `reboot -f`. The initramfs switches to Arch by itself,
and SSH comes up about 20 seconds later.

If Arch fails to reach multi-user twice in a row, the initramfs stays in its telnet shell
instead. `rm /newroot/.jelly-boot-attempts` there allows another try.

## 7. First boot of Arch

```sh
tools/jssh.sh                   # root shell over usb (key login only)
JELLY_WIFI_IP=<phone ip> tools/jssh.sh   # same, falls back to wi-fi when the cable is busy
tools/phone-internet.sh         # internet for the phone through the PC, until wi-fi works
tools/jssh.sh 'bash -s' < tools/jelly-base-setup.sh
tools/jssh.sh reboot
```

The base setup upgrades the system and builds the Wi-Fi and Bluetooth helpers on the phone.
After the reboot, connect Wi-Fi with `iwctl station wlan0 connect "<network>"`, and remove the
`XferCommand` line that `phone-internet.sh` added to `/etc/pacman.conf`.

**Change the default passwords now** (`passwd` and `passwd alarm`): Arch Linux ARM ships with
root/root and alarm/alarm. SSH only takes keys, but the console and the lock screen use them.

## 8. Omamobile

```sh
tools/jssh.sh 'bash -s' < tools/install-omamobile-packages.sh
tools/jssh.sh 'bash -s' < tools/jelly-omamobile-setup.sh
tools/jssh.sh 'passwd alarm'    # a numeric pin: the lock screen shows a number pad
tools/jssh.sh reboot
```

The phone boots to the Omarchy lock screen. Swipe up and enter the PIN. The password (keyboard)
mode of the lock screen is broken on this phone (the on-screen keyboard flickers on the empty
field), so the setup selects the PIN mode.

## 9. Camera app

```sh
tools/jssh.sh 'bash -s' < tools/install-jellycam.sh
```

Builds jellycam (`apps/jellycam`, see its README) on the phone and adds it to the app drawer as
Jellycam. It takes the cameras directly, so close it before using another camera app.

## Day to day

- Reboot to fastboot from Linux: `systemctl reboot --reboot-argument=bootloader`.
- New kernel: rebuild, then `fastboot flash boot_a out/boot-jellystar.img`. Copy the new
  `out/modroot/lib/modules/<version>` to the phone as well.
- After suspend, the USB network link does not come back by itself: unplug and replug the cable.
- Don't flash anything you have not tested to `boot_a` while away from a PC with mtkclient:
  [recovery.md](recovery.md) is the way back.
