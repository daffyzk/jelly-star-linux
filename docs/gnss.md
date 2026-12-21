# GPS (GNSS)

Not working yet: the whole software path runs (the receiver powers up and navigates, and NMEA
sentences reach Linux on a UNIX socket that GeoClue reads), but the receiver hears no satellites,
even under open sky. See "Open problem: no satellites" below.

## How it fits together

- The GNSS core sits in the MT6789's connectivity block (CONNSYS) next to Wi-Fi and Bluetooth, with
  an MT6631 RF chip. Its data runs over the same WMT/STP link as Bluetooth.
- Kernel side, from the same Zinwa Q25 GPL sources as the Wi-Fi and Bluetooth stack:
  `gps_drv_stp.ko` (`/dev/stpgps`, `/dev/gps_emi`) and `gps_pwr.ko` (`/dev/gps_pwr`).
  `wmt_drv.ko` must be built with `CONFIG_MTK_COMBO_GPS` visible to its C code, or it has no GPS
  on/off ops and opening `/dev/stpgps` fails with ENODEV (`tools/build-modules.sh`).
  `kernel/vendor-drivers/0002-gps-build-fixes.patch` fixes two build errors on Linux 7.3.
- The positioning engine runs on the CPU, in MediaTek's closed `mnld` daemon (`libmnl.so`). It
  runs unmodified in a minimal 64-bit Android root, `/opt/android-gnss`, built on the phone from
  the phone's own stock partitions. That root holds Unihertz, MediaTek and Google binaries:
  never publish it.
- `mnld` reads Android system properties (chip id and so on). There is no Android init, so
  `propstub.so` (ours, `tools/gnss/stubs/propstub.c`) answers them from `/etc/props` in the root
  (`tools/gnss/props`, the stock values). It is loaded with `LD_PRELOAD`.
- Android's GPS HAL normally drives `mnld` over local sockets. Instead of re-implementing that
  protocol, `jelly-gnss` (ours, `tools/gnss/jelly-gnss.c`) loads the stock HAL module
  `gps.default.so` through Android's public legacy GPS HAL interface (`hardware/gps.h`, AOSP).
  MediaTek's build widens two structs; `jelly-gnss.c` notes how.
- At GPS start `mnld` reads this phone's clock calibration (crystal offset and uncertainty)
  from Android's NVRAM, the `/APCFG/APRDEB/GPS` record in the `nvdata` partition, through
  `libcustom_nvram.so` and `libnvram.so`. `jelly-gnss-root` mounts `nvdata` read-only inside
  the root. `libnvram` finds the partition through Android's fstab, so the root carries the
  stock `fstab.mt6789`, and `ro.boot.hardware` and `ro.boot.slot_suffix` in `/etc/props`
  (fs_mgr rejects the fstab without a slot suffix). Without this the calibration is all
  zeros.
- `jelly-gnss` serves the standard NMEA sentences on `/run/jelly-gnss/nmea.sock`. Navigation runs
  only while something reads the socket, and stops 10 s after the last reader leaves.
- GeoClue reads the socket (`rootfs/etc/geoclue/conf.d/90-jelly-gnss.conf`), so apps that use
  GeoClue get GPS positions. `nc -U /run/jelly-gnss/nmea.sock` shows the raw stream.
- The antenna amplifier (L1 LNA, GPIO25) is switched by WMT through the connsys node's
  `gps_lna_state_*` pins: high while GPS is on.

## Setting it up

`tools/install-rootfs.sh` installs everything except the Android root. On the phone, once:

```sh
sudo /usr/lib/jelly/jelly-gnss-setup
```

It copies `vendor_a` and `system_a` out of the `super` partition (`tools/lpextract.py`, read only),
unmounts anything below the old root (it never deletes across filesystems), builds
`/opt/android-gnss` with `tools/gnss/build-gnss-root.py`, adds our programs, and starts
`jelly-mnld.service` and `jelly-gnss.service`. The temporary images (about 2.8 GB) go to
`/var/tmp` and are removed afterwards.

`mnld` keeps its satellite data (almanac, ephemeris) in `/var/lib/jelly/gnss`, which speeds up
later fixes.

## Open problem: no satellites

Two outdoor tests (open sky, several minutes each) found nothing. `jelly-gnss` logs the HAL's
satellite status (`journalctl -u jelly-gnss`: `satellites: N in view, best X dB-Hz`), and it
reported 0 in view throughout: the receiver hears no satellite at all, which is more than a slow
first fix.

Checked and ruled out:

- Clock calibration: loaded from NVRAM for the second test (C0 0.362, C1 -0.268, initU -0.00085,
  lastU 1e-4 as floats; all zeros in the first). No change.
- Antenna amplifier: GPIO25 (L1 LNA) is high while GPS runs; also tried GPIO25 in the GPS-core
  controlled mode (function 2) and GPIO26 (L5 LNA) driven high. No change.
- Power and configuration: VCN28 on, `WMT_SOC.cfg` as stock (`co_clock_flag=1`, external LNA,
  `wmt_gps_lna_enable=0`), clock reported as co-clock with TMS.
- The GPS core runs: it sends 560-800 bytes a second to the CPU over STP while navigating.
- AGC (`PMTKAGC`, 3-6) is no indicator: GPS signals sit below the noise floor, so it reads the
  same indoors and out.

Not the cause, and a dead end: making `/dev/gps_emi`'s memory init succeed (stock node values
`emi-region 0x1d`, `emi-offset 0x400000`, `emi-size 0xfffff`) only sets the ADC capture address;
it also left a thread stuck in `gps_lna_pin_ctrl` and needed a reboot.

Still possible: a hardware fault (antenna, cable or connector), or a radio or clock setup step
stock Android performs and we skip (for example something the modem provides for the shared
26 MHz clock; the modem doesn't run under Linux). Next step: boot stock Android once, check GPS
outdoors there, and capture its `mnld` log and dmesg for a step-by-step comparison.

## Not done

- Assistance data: `mnld` tries to download MediaTek's EPO orbit predictions from a vendor server
  and fails (no DNS inside the root, and the server wants vendor settings). Cold starts take
  longer without it.
- The L5 band: the chip reports no L5 support in this configuration.
- `/dev/gps2scp` (sensor-hub offload) and the EMI ADC capture are absent; `mnld` runs without them.
