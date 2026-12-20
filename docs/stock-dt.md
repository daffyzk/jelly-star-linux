# Stock device tree findings

Sources (all extracted from the read-only mtkclient dump, 2026-12-18):
- `extracted/vendor_boot_a/soc.dts`: SoC base DTB from `vendor_boot_a` (`model = "MT6789"`), 7232 lines.
  The vendor_boot dtb section is itself a DT table (magic d7b7ab1e) with one entry.
- `extracted/dtbo_a/overlay.dts`: board overlay from `dtbo_a`, one entry, 2144 lines, ~55 fragments.

Note: the overlay is an Agold platform overlay shared with other devices. It also
describes a `truly,td4330,cmd` panel, a `mediatek,watchscreen_spi` sub-display, `agold,lampbelt_leds`
and a goodix fingerprint that the Jelly Star may not have. Trust nodes that match
what the adb survey saw bound on the live system (`dump/adb/i2c.txt`, `modules.txt`).

## Boot image layout
- `boot_a`: header v4, `Image.gz` 19.5 MB, generic ramdisk 1.4 MB, empty cmdline, os 12.0.0
- `init_boot_a`: all zeros (unused on this firmware, ramdisk lives in boot)
- `vendor_boot_a`: header v4, page 0x1000, kernel load 0x40000000, ramdisk 0x66f00000,
  tags/dtb 0x47c80000, vendor cmdline `bootopt=64S3,32N2,64N2`
- `dtbo_a`: one overlay entry, id 0, rev 0

## Board wiring (GPIO numbers are MT6789 pio numbers)

| Function | Bus / addr | Compatible (stock) | Key properties |
| :--- | :--- | :--- | :--- |
| Panel | dsi0, reg 0 | `zhunyi,st7701,vdo` | reset GPIO 85, pm-enable GPIO 151, bias GPIOs 12/13 (13 conflicts with TCPC irq, verify) |
| LCD bias | i2c6 0x3e | `mediatek,i2c_lcd_bias` | vendor `id = 6`; chip unknown, 0x3e is typical for SM5109 / OCP2130 / TPS65132 style +-5.x V bias |
| Touch | i2c0 0x2e, 400 kHz | `mediatek,cap_touch` (chipsemi) | irq GPIO 9 (falling), reset GPIO 152, 480x854, 10 points, enable GPIO 158 |
| TCPC | i2c5 0x4e | rt1711h | irq GPIO 13 |
| Charger | i2c5 0x53 | `richtek,rt9471` | CE# GPIO 150 |
| Fuel gauge | i2c6 0x2f | `mediatek,coulomb` (OZ8806) | |
| Speaker amp | i2c6 0x34 | `mediatek,speaker_amp` (FourSemi via `snd_soc_fsm`) | |
| Flash LED | i2c6 0x63 | `mediatek,lm3643` | two flash channels |
| Notification LED | i2c7 0x45 | `awinic,aw2033_led` | irq GPIO 6, red/green/(blue) channels |
| NFC | i2c3 0x28 | `tms,thn31` | irq GPIO 1, VEN GPIO 57, FW-DL GPIO 21 |
| Fingerprint | spi0 | `mediatek,fingerprint` (Sunwave) | |
| Cameras | i2c4 0x1a/0x51 (sub), i2c8 0x1a/0x50/0x72 (main), i2c2 0x0c/0x0d (AF) | | out of scope |
| Keypad | kpd | | matrix map: KEY_VOLUMEUP (0x73), KEY_VOLUMEDOWN (0x72), 0xf9 (non-standard, probably the red programmable key) |
| Power key | MT6366 | | hw-pwrkey 8 |

## Still to extract (needs `super` / `vendor_dlkm` from the dump)
- `panel_ST7701S_Z30043.ko`: DSI init sequence, timings, lane count, porches
- `chsc5xxx_touch.ko`: register protocol for the touch controller
- `ext_bias.ko` / `rt4831a_drv.ko`: which LCD bias part is actually at 0x3e
- `snd_soc_fsm.ko`: FourSemi amp variant and firmware name
- `oz8806.ko`: gauge register layout, battery profile
- vendor firmware: connsys wifi/bt patches, `fsm` amp firmware, touch firmware

## Touch: replacement screen, not recognized (from the user, 2026-12-18)
The original screen was cracked and replaced with a lookalike part (same connector).
Since then touch does not work on stock Android. Consistent with the adb survey:
`0-002e` exists but has **no driver bound** (`dump/adb/i2c.txt`), and no touchscreen input
device is listed. So the stock `chsc5xxx_touch` driver loads but fails to probe.
Likely causes: different controller IC or address on the replacement, or same IC
with a vid_pid / firmware mismatch (the stock driver compares "product vid_pid" with
"upd vid_pid" and checks firmware checksums). Also unbound: 5-0018, 6-0065, 6-0066.
To do once Linux boots (root): `i2cdetect -y` on bus 0, read chip ID registers at
whatever answers, then pick or write the driver. The digitizer is probably fine.
