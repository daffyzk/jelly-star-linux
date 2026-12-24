# Linux on the Unihertz Jelly Star

Mainline Linux 7.3.3, Arch Linux ARM and [Omamobile](https://github.com/derekross/omamobile)
(Omarchy for phones) on the **Unihertz Jelly Star**, the 3-inch phone with a MediaTek Helio G99
(MT6789).

It builds on the [Zinwa Q25 port](https://github.com/wolf109909/zinwa-q25-linux), which brought
the MT6789 SoC up on mainline. This repository adds the Jelly Star board: its device tree, panel,
charger, battery gauge, audio, Wi-Fi/Bluetooth setup and power management, plus the scripts to
build and install everything.

**Status: experimental.** It has been installed on one phone. Follow
[docs/install.md](docs/install.md), and keep [docs/recovery.md](docs/recovery.md) at hand.

## What works

Checked on the first phone, December 2026.

| Part | Status | Notes |
| :--- | :--- | :--- |
| Display (480x854 ST7701S) | Works | DRM, 60 Hz, backlight, blanking |
| Touchscreen | Works on Goodix GT917S | The first phone has a replacement screen. Stock screens use a Chipsemi CHSC5xxx touch controller, which has no driver yet |
| GPU (Mali-G57 MC2) | Works | Panfrost, OpenGL ES 3.1, clock scaling 390-1100 MHz |
| Omamobile / Hyprland | Works | Lock screen in PIN mode; the password mode's keyboard flickers |
| Wi-Fi | Works | MediaTek CONNSYS driver from the Zinwa port, your phone's own calibration |
| Bluetooth | Works | Pairing and A2DP audio checked |
| Speaker, microphone | Works | FourSemi FS1603 amp driven by our own driver; amp DSP tuning not loaded yet |
| Earpiece | Unknown | Driver path matches stock and powers up; silent on this phone (hardware suspected) |
| Charging | Works | RT9471, held at 4.20 V on purpose |
| Battery level | Works | OZ8806 gauge, read-only driver |
| USB | Works | USB-C dual role (RT1711H): device to a PC (network + SSH), host to a mouse, keyboard or hub (patch 0011). USB 2.0 only; no video out (no DisplayPort alt mode) |
| Suspend | Partly | s2idle with power key, RTC and Wi-Fi wake; the USB link survives (patch 0012) |
| CPU idle, clock scaling | Works | Including cluster-off states |
| Double-tap to wake | Works | While not suspended |
| Flashlight | Works | Dual-tone LM3643, Omamobile's torch tile, double tap on the red key |
| Red key | Works | Single/double/hold actions from a config file, see [docs/red-key.md](docs/red-key.md) |
| Notification LED | Works | Front RGB AW2033, red/green/blue:status for feedbackd; blue is dim. Yellow privacy light while a camera or the microphone records (`jelly-privacy-led`) |
| Rear light strips | No | Lights up by hand, control not understood yet (docs/bringup-log.md) |
| Hardware video decoding | Works | H.264 up to 1080p through GStreamer, see [docs/video-decoder.md](docs/video-decoder.md) |
| Fingerprint (Sunwave SW8233) | Experimental | Sensor read through the TEE and lock-screen PAM prototype work; the current correlation matcher falsely accepts other fingers, see [docs/fingerprint.md](docs/fingerprint.md) |
| Mobile data, calls, SMS | Not attempted | The Zinwa port has LTE data on the same SoC |
| IR blaster | Partly | `/dev/lirc0` (pwm-ir-tx); signal verified, no device has answered yet |
| Front camera | Works | IMX219 through our camsv raw capture driver (`kernel/modules/jelly-cam`); 8 MP stills, fixed focus. Our app jellycam (`apps/jellycam`), or libcamera's software ISP for other apps |
| Main camera | Works | Samsung S5KGM2, our sensor driver (`kernel/modules/jelly-cam/s5kgm2.c`) with DW9800W autofocus: 12 MP stills with zero shutter lag in jellycam (contrast AF, tap to focus). Colours not calibrated, noisy in low light |
| Accelerometer, gyroscope, auto-rotate | Works | SH3001 on spi2, our IIO driver, iio-sensor-proxy; see docs/sensors.md |
| Compass | Partly | ST480MS on i2c1, our IIO driver reads raw values; calibration and heading not done (docs/sensors.md) |
| GPS | No | Stock `mnld` and GPS HAL in an Android root built on the phone, NMEA to GeoClue ([docs/gnss.md](docs/gnss.md)); receiver sees no satellites yet, even outdoors |
| NFC | Partly | TMS THN31 on i2c3 via mainline nxp-nci (patch 0010): powers on, NCI 2.0 handshake works; no tag detected yet |
| Light and proximity | No | Possibly not connected on this unit |

## Layout

| Path | What |
| :--- | :--- |
| `kernel/patches/` | Our kernel changes, applied on top of Linux 7.3.3 and the Zinwa SoC patches |
| `kernel/vendor-drivers/` | Build fixes for the Zinwa port's vendor Wi-Fi/Bluetooth drivers |
| `kernel/modules/` | Out-of-tree modules: audio, low-power handshake, video decoder, cameras, sensors |
| `apps/jellycam/` | Our camera app (C, GTK4, GLES): raw frames into shaders, zero-lag shutter, autofocus |
| `kernel/jellystar.config` | Kernel config, on top of the Zinwa base config |
| `initramfs/` | The initramfs: USB networking, telnet, hand-over to Arch on `userdata` |
| `rootfs/` | Files added to Arch: services, Wi-Fi/BT helpers, audio UCM, network config |
| `tools/` | Backup, firmware extraction, build, install and Omamobile setup scripts |
| `docs/` | Install guide, recovery, hardware research, and the full bring-up log |

## No vendor files here

This repository holds no Unihertz, MediaTek or Google binaries or firmware, and no data from any
particular phone. The firmware the port needs is copied out of each owner's own backup by
`tools/extract-firmware.sh`, into `private/`, which git ignores. Please keep it that way in
contributions: no firmware, no partition dumps, no calibration files, MAC addresses or serial
numbers, and no decompiled vendor code.

## Credits

- The Zinwa Q25 port (wolf109909 and contributors): MT6789 SoC patches, vendor Wi-Fi/BT, audio
  and Bluetooth bridge code this port adapts. ellyq's MT6789 mainline work underneath it.
- Omamobile (derekross/omamobile and contributors) and Omarchy.
- MediaTek's GPL video driver from Xiaomi's MT6789 kernel source release.
- [mtkclient](https://github.com/bkerler/mtkclient) (bkerler), for backup and recovery.
