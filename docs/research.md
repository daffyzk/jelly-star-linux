# Jelly Star mainline port: research log

Paths like `dump/` and `extracted/` refer to the private backup and the files unpacked from it
(see docs/install.md); they are not part of this repository.

Started 2026-12-17. Read-only phase: nothing has been written to the phone.

## Verified so far

### Reference trees

| Source | Status | Notes |
| :--- | :--- | :--- |
| github.com/ellyq/mtk_g99-mainline | not on GitHub | actually hosted at gitlab.nura.eco/ellyq/mtk_g99-mainline (cited by the Zinwa repo) |
| github.com/mnnoee/mtk_g99-mainline-infinix-x676b | does not resolve | renamed, private or deleted; not needed, see below |
| github.com/wolf109909/zinwa-q25-linux | cloned to `ref/zinwa-q25-linux` (sparse) | best base by far |

Zinwa Q25 (MT8781 = MT6789 variant, UFS, Linux 7.3.3, Arch Linux ARM) reports,
as of Nov 2026: CPU DVFS, UFS, microSD, MIPI DSI display, Panfrost GPU (GLES 3.1),
MT6358 audio, CONNSYS Wi-Fi, LTE data, charging/fuel gauge, USB device mode all
working. Not working: suspend, cameras, GPS, HW video, BT controller, USB host
after first use. Power management relies on `clk_ignore_unused pd_ignore_unused`.

So the postmarketOS "partial, simple-framebuffer only, no GPU/audio" status is out
of date relative to this tree.

Its layout:
- `patches/mt6789-soc/0001-0023`: SoC enablement (clk, pinctrl, pwrap, smi,
  iommu, cmdq, cpufreq, panfrost, i2c, `mt6789.dtsi`), derived from ellyq
- `patches/mt6789-soc/0024+`: board fixes, several of them generic (pinctrl pull
  table, DSI bootloader handoff, musb role switch, tphy, mt6358 accdet/irq bits)
- `devicetree/mt8781-zinwa-q25.dts`: board dts, compiled into the kernel image
- `devicetree/vendor-q20_v12_factory.dts`: the decompiled stock vendor dtb,
  which is the same kind of artifact we need from the Jelly Star
- `drivers/`: out-of-tree drivers ported from vendor 5.10 (connsys wifi, ccci, ...)

### Boot chain (from Zinwa docs/kernel.md, expected to apply to the Jelly Star too)
- Stock LK loads `boot_a` (Android boot image v4) with `vendor_boot` ramdisk.
- LK passes the vendor 5.10 DTB, which mainline cannot use. Zinwa patches `head.S`
  to substitute a DTB linked into the kernel image. Command line, memory map and
  initrd location come from that built-in DTB.
- LK leaves DSI running and TOPRGU watchdog armed. The kernel must take both over.
- This still requires an unlocked bootloader to boot a custom `boot_a`.

### Omarchy on aarch64
- `quattro` = the Omarchy 4 line. Official aarch64 arrived in Omarchy 4.5 (Nov 2026):
  first ARM ISO, targeted at DGX Spark / N1X / Apple Silicon. Phone hardware is not a target.
- Independent tests report packages missing from the ARM repos.
- Omarchy is a Hyprland desktop config installed onto Arch. The realistic route is
  Arch Linux ARM rootfs (Zinwa builds one) + Omarchy's installer on top. It needs
  working GLES for Hyprland, which Panfrost on MT6789 now provides.

## Hardware identification (Jelly Star)

Source for this section: read-only adb survey on 2026-12-18 (`dump/adb/`), no root.
Bus addresses are `bus-addr` as seen by the stock 5.10 kernel. Confirm everything
against the stock DTB once the partition dump is done. The "mainline" column is
from memory and still needs checking against a 7.3 tree.

### Device state
- Build: `Unihertz/Jelly_Star/Jelly_Star:13/TP1A.220624.014`, patch 2023-06-05
- Kernel: GKI `5.10.168-android12-9`, vendor modules in `vendor_dlkm`
- ODM: Agold (`agold_*` modules, `ro.fota.oem=agold_mt6789_13.0`), board `G58BoardV1`
- Boot: slot `_a`, `flash.locked=1`, `verifiedbootstate=green`, `dtb_idx=0`, `dtbo_idx=0`
- Partitions: A/B, includes `init_boot` (so boot image header v4, ramdisk in init_boot),
  `vendor_boot`, `dtbo`, `lk`, `connsys_{wifi,bt,gnss}`, `super`. Full list in `dump/adb/by-name.txt`
- Not readable without root: `/proc/cmdline`, DT property values, `/vendor/lib/modules`

### Parts

| Block | Part | Where | Stock driver | Mainline status (to verify) |
| :--- | :--- | :--- | :--- | :--- |
| SoC | MT6789 (Helio G99) | | | Zinwa/ellyq patch series |
| Storage | UFS (sda/sdb/sdc) | | `ufs_mediatek_mod` | yes, working on Zinwa |
| Display | 480x854 MIPI DSI 1-lane video, Sitronix **ST7701S**, Zhunyi module `Z30043` | DSI (see panel-st7701s.md) | `panel_ST7701S_Z30043` | `panel-sitronix-st7701` exists; needs this panel's init sequence and timings from the vendor module |
| LCD bias | TPS65132-compatible (reg 0x00 VPOS, 0x01 VNEG, 4.0 V + 100 mV steps) | 6-003e | `ext_bias` | `regulator/tps65132-regulator.c`; confirm chip ID on hardware |
| Touch | Chipsemi **CHSC5xxx** (1716/5448/5460/5468/5472/5816, detected at runtime) | 0-002e (confirmed by DTBO) | `chsc5xxx_touch` | probably no mainline driver; port or write one |
| PMIC | MediaTek **MT6366** (MT6358 family) | pwrap/SPMI | `mt6397`, `mt6358_regulator` | yes, same PMIC family as Zinwa |
| Audio codec | MT6366 | | `snd_soc_mt6366`, `snd_soc_mt6789_afe` | Zinwa has MT6358 audio working |
| Speaker amp | FourSemi **FS16xx** mono (`fs16xx_mono.fsm` firmware) | 6-0034 | `speaker_amp` | not mainline as far as known (only FS210x is) |
| Charger | Richtek **RT9471** | 5-0053 | `rt9471` | mainline `power/supply/rt9471.c` |
| USB-C TCPC | Richtek **RT1711H** | 5-004e | `tcpc_rt1711h` | mainline `tcpci_rt1711h` |
| Fuel gauge | O2Micro **OZ8806** | 6-002f | `oz8806`/`oz18806` | no mainline driver; MT6366 gauge as fallback |
| Wi-Fi / BT / GNSS / FM | MT6789 CONNSYS (connac, gen4m), FM MT6631 | | `wlan_drv_gen4m_6789`, `bt_drv_connac1x` | out-of-tree port exists in Zinwa repo |
| Accel + gyro | Senodia **SH3001** | on SCP sensor hub | `sensorhub` | hard: behind SCP firmware, not on AP I2C |
| Magnetometer | Senodia **ST480MS** | on SCP sensor hub | `sensorhub` | same |
| NFC | **THN31** (TMS) | 3-0028 | `tms_thn31` | no mainline driver |
| Fingerprint | Sunwave | spi0.0 | `sunwave_fp` | none, skip |
| Flash LED | TI **LM3643** | 6-0063 | `lm3643` | check `leds-lm3601x` / flash class |
| Notification LED | Awinic **AW2033** | 7-0045 | `leds_aw2033` | `leds-aw2013` may be close |
| IR blaster | PWM IR TX | | `mtk_irtx_pwm` | `pwm-ir-tx` with `pwm-mtk-disp`/`mtk_pwm` |
| Vibrator | regulator-driven | | `regulator_vibrator` | `regulator-haptic` |
| Keys | MT6366 power key, keypad (vol, programmable red key) | | `mtk_pmic_keys`, `mtk_kpd` | `mtk-pmic-keys`, `mtk-kpd` |
| Headset | MT6366 ACCDET | | `mt6358_accdet` | Zinwa patch 0026 |
| Cameras | 2+ sensors, AF on i2c-2/8 | 4-001a, 8-001a | `imgsensor_isp6s` | none, out of scope |
| Unbound I2C | ? | 0-002e, 5-0018, 6-0065, 6-0066 | none bound | identify from DTB |


### Compared with the Zinwa Q25
Shared: SoC, UFS, MT6366/MT6358 PMIC, codec, keys, ACCDET, CONNSYS Wi-Fi, Mali-G57 / Panfrost.
Different: panel (ST7701S 480x854 vs 720x720), touch (CHSC5xxx vs Synaptics),
charger (RT9471 vs UPM6922), TCPC (RT1711H vs UPM7610, so mainline TCPCI works here),
gauge (OZ8806 vs Zinwa custom), amp (FourSemi vs OCA7255), sensors (SCP hub vs AP I2C).
