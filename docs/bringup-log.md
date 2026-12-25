# Bring-up log: Jelly Star on mainline Linux (MT6789)

The working notes from the first port, in order, kept as written (2026-12-17 to 2026-12-19).
They record what was tried, what failed and why. Paths like `dump/`, `extracted/`, `out/` and
`ref/` were local folders of that work: backups and vendor files that are not (and must not be)
published. "The user" is the owner of the first ported phone. For the steps to reproduce the
port, read docs/install.md instead.

Status 2026-12-18: read-only phase done. Nothing written to the phone. Bootloader still locked.

## 0. Ground truth so far
- SoC MT6789, 8 GiB LPDDR (2 ranks x 4 GiB, from expdb logs), UFS, A/B with **slot B empty**
  (lk_b, boot_b, vendor_boot_b, dtbo_b all zeros; firmware only ever wrote slot A).
- Preloader reports SBC/SLA/DAA all disabled ("Device is unprotected"). mtkclient reads with the
  stock DA, no exploit needed. Same channel could write, so there is a recovery path if a flash
  goes wrong (full dump + checksums in `dump/mtk/`).
- LK framebuffer: `0xffb0c000`, size `0x4f3000` (expdb `mblock-R[12] name:framebuffer`).
- Board: `docs/research.md`, `docs/stock-dt.md`, panel: `docs/panel-st7701s.md`.

## 1. Kernel base
Use the Zinwa Q25 tree (`ref/zinwa-q25-linux`): Linux 7.3.3 + `patches/mt6789-soc/0001-0035`.
- 0001-0022: SoC enablement from ellyq (clk, pinctrl, pwrap, smi, iommu, cmdq, cpufreq,
  panfrost, i2c, `mt6789.dtsi`). Take as-is.
- 0024+: mixed. Generic and wanted: 0025-0027 (auxadc, MT6358 accdet, irq bits), 0029, 0030
  (pinctrl pull table), 0031 (DSI timing on LK handoff), 0034/0035 (musb role switch, tphy).
  Board-only and not wanted: 0033 (UPM7610 TCPC), Q25 bits of 0024.
- 0023/0024 put some Q25 board nodes into `mt6789.dtsi` (`synaptics`, `upm6922_chg`,
  `oca72xxx_pa`, `st21nfc`, `i2c_lcd_bias_mtk`). Before adding a second board, split those out
  into the Q25 dts so the dtsi stays SoC-only. That is also what an upstream submission needs.
- Boot quirk to inherit: LK passes the vendor 5.10 DTB; Zinwa's `head.S` change swaps in a DTB
  linked into the kernel. Keep that mechanism, build it with the Jelly Star DTB instead.
- Config: start from `cachyos/config-mt6789-mainline-7.3.aarch64`, drop Q25 drivers, add
  `PANEL_SITRONIX_ST7701`, `REGULATOR_TPS65132`, `CHARGER_RT9471`, `TYPEC_RT1711H`,
  `LEDS_AW2013`(test), `IR_PWM_TX`, `INPUT_REGULATOR_HAPTIC`.

## 2. Device tree: `mt6789-unihertz-jelly-star.dts`
`compatible = "unihertz,jelly-star", "mediatek,mt6789";` and `#include "mt6789.dtsi"`.
Built in stages. Each stage is a boot test, and each later stage builds on a working earlier one.

### Stage A: boots to a shell on screen (no new drivers)
- `memory@40000000`: `reg = <0 0x40000000 2 0x0>` (8 GiB)
- `chosen`: bootargs (`clk_ignore_unused pd_ignore_unused`, ramoops), initrd range computed
  from our boot image, `simple-framebuffer` at `0xffb0c000`, 480x854, stride 480*4, a8r8g8b8.
  Stride is a guess (480 is 32-aligned, so no padding expected). Wrong stride shows as a skewed image.
- `reserved-memory`: copy the LK/ATF/TEE/SSPM/MCUPM/SCP/framebuffer regions from the
  stock `soc.dts` plus the expdb mblock list. Missing one of these is the usual cause of silent hangs.
- `&ufs`, `&ufsphy`: enabled with MT6366 regulators (copy Q25 wiring, verify supplies
  against stock `soc.dts`).
- `&pwrap` + MT6366 (`mediatek,mt6366-regulator`): reuse the Q25 regulator block, cross-check
  voltages against stock.
- `&uart0` for debug if we find test pads (none documented for this phone).
- `&usb2` / `&u2port0` peripheral mode, for USB networking (NCM) as the first remote shell.
- `&keypad`: mainline `mediatek,mt6779-keypad`, linux,keymap with VOLUMEUP, VOLUMEDOWN and
  the red key (stock code 0xf9, map to e.g. KEY_PROG1). Plus `mt6358-keys` for power.

### Stage B: real display and touch
- `&dsi0` + `&mipi_tx0` + display pipeline as in Q25 (ovl0, rdma0, mutex, etc.).
- Panel node: `compatible = "zhunyi,z30043", "sitronix,st7701";` reset GPIO 85,
  enable GPIO 151 (and GPIO 45, see panel notes), supplies from LCD bias.
  Needs a new desc in `panel-sitronix-st7701.c` (notes/02).
- LCD bias on i2c6@3e: `ti,tps65132` (register-compatible, verify ID / readback on hardware),
  enp GPIO 12, enn GPIO 13. The overlay also lists GPIO 13 as the RT1711H irq.
  Resolve via the stock pinmux in `soc.dts` / `overlay.dts` before enabling both.
- Backlight: find the actual source. Candidates: disp_pwm0 + enable GPIO (stock has
  `mtkfb_pins_lcm_led_en0/1`), or RT4831 (`rt4831a_drv` is loaded, but no RT4831 node is bound on i2c).
  Check `mtk_leds` / `lcm_led_en` pins in the overlay.
- Touch on i2c0@2e: Chipsemi CHSC5xxx (one of 1716/5448/5460/5468/5472/5816, detected at
  runtime), irq GPIO 9, reset GPIO 152, enable GPIO 158. **No mainline driver.** Port the
  vendor protocol into a small input driver (`chipsemi,chsc5xxx`), or check whether
  a 7.x tree has gained one by then.

### Stage C: power and USB-C
- `&i2c5`: RT9471 charger @53 (mainline, CE# GPIO 150), RT1711H TCPC @4e (mainline
  `tcpci_rt1711h`, irq GPIO 13) with a `usb-c-connector` + role switch to musb.
- Fuel gauge: OZ8806 @ i2c6@2f has no mainline driver. Short-term: MT6366 gauge/auxadc
  voltage-based estimate (the Q25 `q25_mt6358_gauge` approach). Long-term: small
  power_supply driver for OZ8806, register map from `oz18806.ko`.
- `simple-battery` node: design capacity from stock (`CHARGE_FULL_DESIGN`), NTC table.

### Stage D: audio, Wi-Fi, extras
- Audio: MT6366 codec + AFE as on Q25. Speaker amp FourSemi FS16xx (mono, firmware
  `fs16xx_mono.fsm`) on i2c6@34: no mainline driver. Earpiece/headset first; amp later.
- Wi-Fi/BT: CONNSYS gen4m out-of-tree port from Q25 (`drivers/mediatek/connectivity`),
  firmware from `extracted/vendor_fs/firmware` (`soc2_2_*`, `WIFI_RAM_CODE_soc2_2_*`).
- Notification LED AW2033 @ i2c7@45 (try `leds-aw2013`), flash LM3643 @ i2c6@63,
  IR blaster via `pwm-ir-tx`, vibrator via `regulator-haptic`.
- Not planned: cameras, NFC (THN31), fingerprint (Sunwave), SCP sensor hub (accel/gyro/mag).

## 3. Boot and flashing strategy (each step needs explicit approval)
1. **Unlock bootloader** (`fastboot flashing unlock`): wipes userdata. Your call.
2. Use **slot B** for all experiments: flash test `boot_b` (and `vendor_boot_b`/`dtbo_b` if needed)
   and switch with `fastboot set_active b`. Slot A stays stock for recovery.
   Open question: LK may refuse to boot B if `lk_b`/`vbmeta_b` are empty. Then slot B
   needs copies of slot A's lk/tee/etc. first (taken from our dump), or we fall back to
   `fastboot boot` (RAM boot, nothing written) if LK supports it.
3. Prefer `fastboot boot boot.img` (RAM-only) for every early test if LK allows it.
4. Root filesystem: on `userdata`, or a USB-NCM/NFS root during bring-up. Do not touch `super`
   until Linux is solid, so Android stays restorable.
5. Recovery path: mtkclient with the stock DA can write partitions back from `dump/mtk/parts`.

## 4. Omarchy
Omarchy 4.5 (Nov 2026) has official aarch64 support targeting laptops and workstations. It is a
Hyprland config installed over Arch. Route: Arch Linux ARM rootfs (Q25 build scripts) and the
Omarchy installer. Prerequisites in our port: Panfrost (Stage A/B), touch (Stage B), and an
on-screen keyboard. Expect missing aarch64 packages and a desktop layout built for a big screen.
Hyprland on a 480x854 screen is a usability project of its own.

## 5. Next concrete steps (no phone writes needed)
1. Clone a full kernel tree (7.3.3) and apply the Q25 series, then build the Q25 DTB as a baseline.
2. Split Q25 board nodes out of `mt6789.dtsi`.
3. Write `mt6789-unihertz-jelly-star.dts` Stage A + panel node; compile it.
4. Add the Z30043 desc to `panel-sitronix-st7701.c`.
5. Diff stock `soc.dts` regulators and reserved-memory against the dtsi.
6. Resolve GPIO 13 (bias enn vs TCPC irq), GPIO 45, and the backlight source from pinmux.
7. Then decide with you about unlocking.

## Update 2026-12-18: bootloader unlocked
- `fastboot flashing unlock` only worked with **Volume Up already held** when the command
  arrived (log line `Start unlock flow`). Pressing after the prompt timed out at 5.0 s twice.
- Now: `unlocked: yes`, `secure: no`, `current-slot: a`. Android boots stock after unlock (userdata wiped).
- LK fastboot: product `g58v89c2k_dfl_tee`, version `g58v89c2k_dfl_tee_093780f_202311290538`,
  `max-download-size 0x4000000` (64 MiB), `is-userspace: no`, no `oem device-info`.
- **`fastboot boot` is not supported** (`unknown command`). Every test must be flashed.
  This makes the slot B strategy (section 3.2) the default. First check whether LK will boot
  slot B with empty lk_b/vbmeta_b, and if not, fill slot B from slot A copies in `dump/mtk/parts`.
- Boot images must stay under 64 MiB per fastboot download (or use sparse/split).

## Update 2026-12-18: flashing strategy revised (slot A boot only)
- Slot B is not a cheap test slot: preloader picks `lk_a`/`lk_b` by active slot, and all slot-B
  firmware (lk, tee, gz, scp, sspm, mcupm, spmfw, pi_img, dpm, md1img, connsys, vbmeta, dtbo,
  vendor_boot) is empty. `set_active b` as-is would leave no bootloader, so no fastboot
  (still recoverable through mtkclient since the device is unprotected, but a bad first move).
- New default: flash **only `boot_a`** with the Linux boot image. LK, vendor_boot, dtbo and all
  firmware on slot A stay stock, so LK fastboot keeps working. Undo is
  `fastboot flash boot_a dump/mtk/parts/boot_a.bin`.
- Precondition before the first flash: confirm a key combo that reaches LK fastboot (or the
  MTK boot menu) with the phone powered off, because Linux cannot `adb reboot bootloader`.
- Kernel side done: `head.S` built-in DTB is now Kconfig-driven (`ARM64_MTK_LK_BUILTIN_DTB*`),
  the Zinwa-only DBGC write is a separate option and off (0x48081000 is GZ ramconsole here).
- Stage A artifacts: `kernel/.../mt6789-unihertz-jelly-star.dts`, `kernel/jellystar.config`,
  `kernel/initramfs.list` + `initramfs/init` (busybox from Alpine busybox-static 1.38.0-r9,
  hash-verified), `tools/build-kernel.sh` -> `out/boot-jellystar.img`.

## Update 2026-12-18: stage A running, i2c survey prep
- Stage A booted from `boot_a`: framebuffer console, UFS, USB NCM + telnet at 172.16.42.1, 7.7 GiB RAM seen.
  That image is kept as `out/boot-jellystar-stageA-telnet.img` (known good).
- `tools/jsh.py '<cmd>'` runs a command over telnet from the host.
- No `/dev/i2c-*`: the DTS never enabled the controllers (driver and i2c-dev are built in).
  Enabled i2c0/3/5/6/7 without child nodes; added `initramfs/i2cprobe` (freestanding, read-only:
  `scan <bus>` does a one-byte read per address, `dump <bus> <addr> <reg> <n>`).
- Alpine i2c-tools is in the community repo, not in our main APKINDEX, hence the own tool.

## Later: vendor HALs as reference (decided 2026-12-18, parked)
Android HALs cannot run on mainline (bionic, vendor 5.10 drivers), but they document the hardware.
Worth reversing: sensors HAL (SCP sensor hub message format, gives auto-rotate), audio
configs (mixer paths, FourSemi amp setup), maybe modem RIL (check Zinwa CCCI first).
Not worth it: camera (ISP/3A), thin HALs (wifi, lights, vibrator, health), TEE-backed ones.
First step when resumed: unpack `extracted/super/vendor_a.img` locally. Do not redistribute vendor binaries.

## Update 2026-12-18: i2c survey results (image with i2c0/3/5/6/7 enabled, flashed and booted)
`tools/jsh.py` + `i2cprobe`; `reboot-bootloader` from the telnet shell reaches LK fastboot in ~4 s.
| Bus-addr | ID read | Part |
| :--- | :--- | :--- |
| 5-4e | VID 0x29cf PID 0x1711 | RT1711H confirmed (mainline tcpci_rt1711h) |
| 5-53 | reg 0x0b = 0x71, devid 0xe | **RT9471D** (mainline rt9471 knows RT9471D_DEVID) |
| 6-2f | answers | OZ8806 gauge |
| 6-34 | reg 0x03 = 05 07 | FourSemi amp |
| 6-63 | reg 0x0c = 0x02 | LM3643 flash |
| 7-45 | reg 0x00 = 0x09 | AW2033 LED; NOT aw2013 (that driver expects 0x33) |
| 6-3e | no answer | LCD bias silent with GPIO12 high; LK set it up, panel works; revisit for DSI |
| 3-28 | no answer | NFC, presumably unpowered (VEN GPIO 57) |
| 0-14 | "917S" at 0x8140, fw 0x0200 | **touch: Goodix GT917S** on the replacement screen |
Pins at handoff: GPIO13 is an input with pull-up (TCPC irq, not bias enn: conflict resolved),
GPIO152 touch reset held LOW by LK (why bus 0 looked empty), GPIO158 in mode 2.
Touch was found after pulsing GPIO152 with `gpioset` (uploaded to /tmp over telnet).
Stock touch failed because the stock driver only probes a Chipsemi part at 0x2e.
GT917S is in mainline goodix.c (gt1x layout); DT node `goodix,gt917s` @14 added.
Working images kept: `out/boot-jellystar-stageA-telnet.img`, `out/boot-jellystar-i2c.img`.

## Update 2026-12-18: backlight works, first DSI attempt hung, recovered with mtkclient
- `disp_pwm0` + `pwm-backlight` (gpio 84 DISP_PWM, enable gpio 153): `/sys/class/backlight/backlight`, 0-2047.
  Image kept as `out/boot-jellystar-backlight.img` (known good).
- Live LK display registers (via `peek`): DSI MODE_CTRL 2 (sync-event, non-burst), 1 lane, VSA/VBP/VFP 2/20/18,
  HBP_WC 68, HFP_WC 36; MIPI-TX pcw 0x6b13b13b posdiv 4 = 696 Mbps -> 29.0 MHz pixel clock, 62.1 Hz.
- First full DSI image (ovl0/rdma0/mutex/mipi_tx0/dsi0 + panel `zhunyi,z30043` in panel-sitronix-st7701):
  screen went black and the kernel never reached userspace (no USB). No pstore after forced power-off.
- **Recovery that works:** volume-up + power did not reach the LK menu (booted the bad kernel again).
  mtkclient catches the preloader on any power-on: start
  `./tools/mtk --stock multi "w boot_a <good.img>;reset"`, then hold power 15 s, release, it powers on by itself.
  Write takes seconds; the reset command errors but the phone boots anyway.

## Update 2026-12-18: lk compressed-kernel limit, display drivers as modules
- An image with all 396 base-config modules in the initramfs (Image.gz 21.5 MiB) stopped at the
  Unihertz logo / orange-state screen: lk never started it. Stock Image.gz is 19.5 MiB (46.8 MiB
  decompressed, more than ours), so the limit looks like ~20 MiB of *compressed* kernel.
  `build-kernel.sh` now refuses Image.gz >= 20 MiB. Recovery again via mtkclient.
- Display stack (mmsys/mutex, mediatek-drm, mipi-dsi phy, st7701 panel) is now `=m`, not loaded at
  boot; `kernel/initramfs-modules.txt` lists what goes into the initramfs (deps resolved from
  modules.dep). Panel regulators are always-on meanwhile. Console font TER16x32 (`fbcon=font:`).
- Module compression off (busybox insmod/modprobe cannot read .ko.zst).
- Correction: the 15.5 MiB image with `MTK_MMSYS=m` also froze on the lk logo, so the size theory is
  unproven; both failures are explained by MMSYS. The DISP power domain (built-in scpsys) takes
  `CLK_MM_SMI_*` clocks from mmsys; without them scpsys fails and powers down domains lk's display
  runs on. MMSYS is built in again (mtk-mutex then probes at boot). 20 MiB check kept as a precaution.

## Update 2026-12-18 evening: boot loop, crash-dump mode, back to stock
- The `MMSYS=y` + display-modules image still died early; with LK's TOPRGU watchdog armed that became a
  **watchdog reset**, and the preloader then logged `detect abnormal boot wdt_status:0x6` and jumped to
  **AEE-LK** (crash-dump mode). AEE-LK shows the same logo + orange-state screen and then resets, so the
  phone looped every ~55 s **even after the known-good backlight image was written back**.
  Evidence: `dump/mtk/after/expdb-now.bin` (lk/preloader logs), `boot_a-now.bin` (= backlight image).
- `misc` A/B metadata was not the cause (identical to the dump; restoring it was a no-op).
- Way out: write stock `dump/mtk/parts/boot_a.bin` with mtkclient. Android boots to the setup wizard and
  clears the crash state. adb is off (wipe) and Android touch does not work on this screen, so fastboot
  still has to go through mtkclient.
- **State at pause: boot_a = stock Android.** Next: mtkclient-write `out/boot-jellystar-backlight.img`
  (known good), then debug the display build.
- Open question: what kills the current display-modules image early. Its diff from the backlight image:
  display DT nodes (mutex now probes at boot via built-in mmsys, mipi_tx0, dsi0, ovl0, rdma0), the two
  always-on panel regulators (gpio 45/151), fbcon TER16x32, module compression off. Bisect these
  one at a time, and read pstore/expdb after a failure instead of guessing.
- Avoid watchdog resets during bring-up: a hang that ends in a WDT reset can trap the phone in AEE-LK.
  Consider disabling/feeding the toprgu watchdog early, or `panic=` with a known reboot path.
- State 2026-12-18 20:26: backlight image (#7) rewritten with mtkclient; Linux boots, telnet works.

## Update 2026-12-18 late: real display driver works (Stage B display done)
- Evidence, not guesses: `dump/mtk/after/expdb-now.bin` (MediaTek expdb, holds kedump's copy of pstore)
  had the first DSI image's oops: NULL deref in `mtk_mutex_get` from `mtk_drm_bind`. The DRM master
  bound before mtk-mutex had probed (drvdata NULL). Its console was 60x53 (8x16 font), so it was the
  all-built-in image, not the module image.
- The "MMSYS=y + modules" image was never broken: its loop was the AEE-LK crash state left by the
  earlier hang. Diffing config/DT extracted from both Images (IKCONFIG + embedded DTB) showed only
  display nodes, lcm regulators (pins 45/151 are already GPIO out-high), font, module setup.
- Fix 1 (`mtk_drm_drv.c`): `mtk_drm_bind` returns -EPROBE_DEFER until the mutex device has drvdata.
- Fix 2 (`mtk_dsi.c`, Q25 handoff path): it wrote DSI_INTEN=0. The ST7701 driver resets the panel and
  sends its init on prepare, which needs CMD_DONE/VM_DONE irqs, so every command timed out
  ("Wait DSI IRQ(0x8) Timeout", INTEN=0 while INTSTA had VM_DONE set). Now clears INTSTA and enables
  the irqs.
- Tested live by hot-swapping modules over telnet (http.server on the host + busybox wget), then
  booted: `init` insmods drm_display_helper, drm_mipi_dbi, phy-mtk-mipi-dsi-drv, mediatek-drm,
  panel-sitronix-st7701 after telnet is up. Result: card DSI-1 connected 480x854, `mediatekdrmfb`,
  colour bars correct (R, G, B, white, black, border), no DSI timeouts.
- Known good now: `out/boot-jellystar-display.img` (sha 3e0befe2..., build #23).
- Before loading risky drivers by hand: `echo V > /dev/watchdog0` (magic close, nowayout=0) so a hang
  cannot become a WDT reset into AEE-LK.
- Next: brightness/blank via DRM (backlight is linked to the panel), check refresh rate, then Stage C.
- Verified on build #23: mode 480x854@62 (29 MHz, 696 Mbps, same as LK); fb blank/unblank works
  (backlight off, DSI stopped, full re-init on unblank incl. panel reset + init sequence);
  backlight 2047/600/80 visibly scales. Display stage B is done.

## Update 2026-12-18 night: Stage C started, charger online (build #25)
- Stock (soc.dts + dtbo overlay): RT9471 @ i2c5 0x53, CE# GPIO 150 (overlay), irq GPIO 4 falling,
  battery_cv 4.45 V (overlay; base 4.35), ac ichg 2.05 A, input 3.2 A, usb 500 mA, charge 0..50 C,
  otg 1.2 A.
- User: battery is old/worn, gauge data may be junk. Decision: keep CV at the chip default 4.20 V
  (driver resets the chip at probe and never raises CV). Do not raise CV without asking the user.
- Mainline rt9471 init wrote JEITA=0 (disables the chip's thermistor charge protection). Patched to
  0xB8 (keep JEITA_EN): live chip had it on and charged normally, so the thermistor is wired.
- Result: /sys/class/power_supply/rt9471-5-0053: online, Full, CV 4.2 V, ICHG 2.0 A, AICR 500 mA,
  WDT off, VAC OVP 14 V. BC1.2 detection is off (driver default) so AICR stays at 500 mA.
- Next: RT1711H TCPC (USB-C, role switch, PD) and the OZ8806 gauge (no mainline driver; reverse
  oz8806.ko from vendor_boot ramdisk) or the MT6366 PMIC gauge as a fallback.
- USB-C (build #32, `out/boot-jellystar-typec.img`): RT1711H @ i2c5 0x4e, irq GPIO 13 level-low (dtbo
  overrides the base GPIO 42). Connector sink + device only (protects the NCM lifeline), sink PDO
  5 V 2 A as stock, `self-powered` (without it tcpm keeps Rd through its startup port reset, the
  chip sees no CC change and a cable plugged in at boot is never reported). Driver is a module
  loaded by init after telnet. Verified: attaches to the PC at boot, SNK_READY, PD probe times out
  on the PC port (expected), gadget unaffected.
- Tools: `i2cprobe set <bus> <addr> <reg> <val>` (one-byte write), on-phone safety timer pattern:
  `nohup sh -c "sleep 60; [ -f /tmp/keep ] || reboot -f" &`, then `touch /tmp/keep` from the host.
- Not done: charger input current does not follow Type-C Rp / PD yet (rt9471 has no psy consumer
  hookup); dual-role / host mode (needs musb role switch + rt9471 otg vbus, risky for the lifeline).
- Battery gauge (build #36, `out/boot-jellystar-gauge.img`): new read-only driver
  `drivers/power/supply/oz8806_battery.c` (CONFIG_BATTERY_OZ8806=y), reverse engineered from the
  vendor `oz18806.ko` (afe_read_cell_volt/current/cell_temp + .data config_data/ocv_data/
  cell_temp_data). Regs: 0x0c ntc, 0x0e vcell (s16>>4 * 2.5 mV), 0x12 current
  (raw*7810*1000/(rsense_uohm*4) uA, negative = discharging), 0x14 CAR (unused). Space mirrors
  every 0x20. Vendor config: rsense 10 mohm, 2040 mAh, CV 4.40, EOD 3.40, ntc pull-up 24k to 1.8 V.
  DT: `simple-battery` with the vendor ocv table (63 points), IR 150 mohm (estimate, worn cell),
  gauge `power-supplies = <&charger>`; status follows the charger while it is online.
  Verified: Full 87% 4.228 V -27 mA 30.1 C on USB; charger paused -> Discharging 85% -277 mA.
  With CV 4.20 V a full charge reads ~86-87% on the stock table; that is honest, not a bug.
- GPU (build #40, `out/boot-jellystar-gpu.img`): `&gpu` as on Q25 (mali-supply vgpu, MFG_PLL_SEL <-
  MFGPLL), Panfrost =m loaded by init after telnet (gpu-sched first). Mali-G57 id 0x9093,
  shader_present 0x5 (2 cores), devfreq 390 MHz .. 1.1 GHz, /dev/dri/renderD128. Rendering not
  tested yet: needs Mesa, i.e. a real rootfs.
- Stage C done except USB host mode / role switch (deferred, risky for the NCM lifeline).

## Next: Stage D0, Arch Linux ARM root filesystem (decided 2026-12-18)
- User decision: format the whole `userdata` (sdc60, 228 GiB, find it by PARTNAME, not by number)
  as ext4 for Arch. Android returns with `fastboot -w`; super/system stay untouched.
- Plan: (1) on the PC download ArchLinuxARM-aarch64-latest.tar.gz, verify md5 + gpg sig.
  (2) from the initramfs: fetch Alpine e2fsprogs (+ libs, musl loader is already in the
  initramfs) with tools/alpine-fetch.py, push via http.server + wget, mkfs.ext4 userdata, mount,
  stream the tarball and unpack as root, copy out/modroot/lib/modules, add the usb0 config
  (systemd-networkd 172.16.42.1 + DHCPServer) and root authorized_keys from ~/.ssh/id_ed25519.pub.
  (3) init: keep usb gadget + telnet setup, then mount userdata and switch_root to systemd; on any
  failure stay in the initramfs with telnet.

## Update 2026-12-18 evening: Arch Linux ARM boots from userdata (build #42)
- userdata (/dev/sdc60, found by PARTNAME) formatted ext4 label `alarm` from the initramfs with
  Alpine e2fsprogs 1.47.4 (verified apks, run from /tmp with LD_LIBRARY_PATH).
- ArchLinuxARM-aarch64-latest.tar.gz: md5 OK, gpg good signature from 68B3537F39A313B3E574D06777193F152BDBE6A6.
  Streamed over http and unpacked with busybox tar as root: ownership verified (shadow 0600 root,
  /home/alarm 1000). xattrs/file capabilities are lost by busybox tar (fix with setcap if needed).
- Overlay: /lib/modules/7.3.3-jellystar, systemd-networkd usb0 172.16.42.1/24 + DHCPServer (pool
  .2 only), root authorized_keys = host id_ed25519.pub, hostname jellystar, fstab LABEL=alarm,
  jelly-boot-ok.service (clears /.jelly-boot-attempts at multi-user).
- init: after usb/telnet/drivers, `try_switch` mounts userdata, needs /usr/lib/systemd/systemd,
  counts attempts in /.jelly-boot-attempts (>= 2 -> stay in initramfs with telnet), waits 5 s
  (`touch /tmp/stay` over telnet aborts), moves /dev /proc /sys and switch_roots to systemd.
- Result: SSH up ~22 s after flashing, `systemctl is-system-running` = running, no failed units.
  Access: `tools/jssh.sh` (root, key auth). Default ALARM passwords root/root, alarm/alarm: change.
- Internet: no wifi yet. Host runs `ssh -f -N -R 127.0.0.1:1080 root@172.16.42.1`; pacman.conf
  XferCommand uses curl --socks5-hostname 127.0.0.1:1080. Clock set from the host over ssh.
- Removed linux-aarch64 (stock arch kernel, never booted). Known good image: out/boot-jellystar-arch.img.
- `pacman -Syu` done over the socks tunnel (rc=0). Mesa 26.3.2: `eglinfo -p gbm` renderer
  "Mali-G57 MC2 (Panfrost)", GL 3.1 core / GLES 3.1. glmark2-es2-drm fullscreen 480x854 on the
  mediatek display: build 2145, phong 1029, refract 104, terrain 49 FPS, score 830. kmscube is
  not packaged in ALARM (glmark2-es2-drm covers the on-screen test).
- Next candidates: Wi-Fi (CONNSYS gen4m out of tree, from Q25) for untethered networking; an
  on-screen keyboard + compositor for local use; USB host mode; audio.

## Update 2026-12-18 19:05: Wi-Fi works (Stage D1)
- Source: zinwa-q25-linux `drivers/mediatek` (sparse-checkout added `drivers src rootfs firmware`),
  copied to `kernel/vendor-mediatek`, symlinked as `linux-7.3.3/drivers/misc/mediatek` (the
  Makefiles use `$(srctree)/drivers/misc/mediatek/...` include paths). Fixes: q25 author's
  absolute include path rewritten, 5 `()` -> `(void)` prototypes. Build:
  `make -C linux-7.3.3 ARCH=arm64 LLVM=1 M=$PWD KCFLAGS="-Wno-error -Wno-strict-prototypes" modules`.
- DT (build #44): btif@1100c000, consys@18002000 (emi-addr 0x7e000000 fixed carve-out),
  wifi@18000000 (memory-region wifi@bf000000, now `shared-dma-pool`), GPS LNA pins GPIO25/GPIO26
  (Q25 uses 87 for L5). The genpd consys/mddriver no-power-on special case was already in tree.
- Firmware: the Jelly Star's own `vendor/firmware` soc2_2_* + WIFI_RAM_CODE_soc2_2_* + WMT_SOC.cfg
  (differ from the Q25 blobs). Per-device calibration + MAC: `nvdata:/APCFG/APRDEB/{WIFI,BT_Addr}`
  extracted to `kernel/connsys-fw/` (private, do not publish). On the phone in /lib/firmware.
- Runtime: modules in `/usr/lib/jelly/connsys` (outside /lib/modules on purpose), loaded by
  `jelly-connsys.service` -> `/usr/lib/jelly/jelly-connsys.sh` in order btif_drv connadp connfem
  conn_md_drv ccci_util_lib ccmni ccci_auxadc ccci_md_all wmt_drv wmt_chrdev_wifi
  wlan_drv_gen4m_6789 (wmt_drv needs ccci_md_all symbols; no modem DT node, nothing probes), then
  `jelly-wmt-init` (adapted q25-wmt-init, built on the phone with gcc). Source in `rootfs/`.
- Result: A-die MT6631, ROM patches downloaded, calibration ok, wlan0 MAC from nvram, scan sees
  2.4 + 5 GHz networks. iwd (DHCP built in, DNS via resolved) enabled. sshd keys-only now.
- Phone-side internet over the usb tunnel dies on every reboot: restart the host
  `ssh -f -N -R 127.0.0.1:1080 root@172.16.42.1` after each boot.
- Reboot to fastboot from arch: `systemctl reboot --reboot-argument=bootloader`.

## Update 2026-12-18 19:35: Omamobile (Omarchy for phones) runs
- Jelly Star is NOT an omamobile device (they support Pixels + community ports). We install their
  signed aarch64 repos onto our own Arch: [omamobile] pkgs.omamobile.org/stable, [omarchy]
  pkgs.omarchy.org/stable, keys checked against pinned fingerprints (omamobile 6C84FE3D..., 20567593...,
  omarchy 40DFB630...). Ref clone: ref/omamobile (template: tools/r8q-install, firstboot).
- Packages: hyprland (omamobile build), quickshell, omamobile-shell/-omarchy/-owl-widgets/-apps,
  sddm, uwsm, omarchy 4.5 + omarchy-settings, plus Omarchy's full base list minus
  rootfs/packages.omarchy-skip (vi dropped: ex-vi-compat already provides it; --overwrite
  /usr/share/icons/Yaru/* for two stray icons). ALARM's own mesa 26.3.2 kept for panfrost.
- Config: tools/jelly-omamobile-setup.sh (repeatable): NM with iwd backend, usb0 unmanaged, iwd
  networks migrated to NM keyfiles; sleep masked; logind ignores power key; sddm autologin alarm
  into omarchy.desktop; omamobile-omarchy patches; Omarchy system leaves minus pacman/snapper/
  network/lockscreen-pam/docker/firewall; lock-pam; /etc/skel copied into alarm's home (NOT
  omarchy-reinstall-configs: it refreshes limine/plymouth); omarchy-provision-user +
  omamobile-setup-user; password lock (credential=password); monitors.lua DSI-1 480x854 scale 1.
- Result: boots to the Omarchy lock screen ("swipe to unlock"), Hyprland 0.57 on DSI-1 480x854@60.
- Hyprland 0.57 hyprctl dispatch takes lua: `hyprctl dispatch 'hl.dsp.dpms({ action = "enable" })'`.
- Todo: NM picked wlan1 (gen4m's second sta), pin wlan0; ufw off; touch in session unverified.
- 2026-12-18 19:40: user unlocked with touch + squeekboard (password `alarm`), reached the
  Omamobile home screen. Bug: on the password lock, squeekboard flips Visible true/false ~5x/s
  while the field is EMPTY (internal to squeekboard, input-method activate/deactivate; hyprland
  shows `activelayout>>hl-virtual-keyboard-squeekboard,error` each cycle); stops after 1 character.
  Lock QML: /usr/share/omarchy/shell/plugins/lock/LockView.qml (patched by omamobile 0011).
- 19:55: lock switched to PIN (number pad), set by the user with `passwd alarm`; works by touch.
  Password-mode lock bugs (left for later / upstream report): after the swipe up, squeekboard
  toggles Visible ~5x/s on the empty field (opening the pin view by a key press instead gives one
  clean show); after switching 123->ABC the keyboard never shows. squeekboard is steady in normal
  windows (foot). Remote lock for tests: `omarchy-system-lock` (needs OMARCHY_PATH), not
  `loginctl lock-session`; remote typing with wtype works in normal windows. faillock deny=10,
  reset with `faillock --user alarm --reset`. After an sddm restart use `ls -t` on
  /run/user/1000/hypr to pick the live Hyprland instance.

## Stage E: audio (started 2026-12-18 20:00)
- kernel/vendor-jelly-audio/: snd-soc-jelly-audio.ko = q25 AFE + MT6358 codec + ACCDET code (from
  zinwa q25, GPL-2.0) with the OCA72xxx amp calls stubbed. Built out of tree against build #44,
  insmod works: card "JellyStarAudio", playback DMA to the MT6366 codec runs without errors.
  Load it only after `printf V > /dev/watchdog0` until it has proven safe.
- Earpiece: untestable, the user's earpiece is physically disconnected (test another day).
  No headphone jack on the Jelly Star as far as known (stock DT still has an accdet node).
- Accdet needs a DT node (mediatek,mt6358-accdet, stock values: mic-vol 6, mic-mode 1,
  eint-level-pol 8, io-channels auxadc ch 9); codec Avdd gets a dummy (vaud28 is always-on).
- Speaker: FourSemi FS16xx smart amp at i2c6@0x34, fed over I2S3 (GPIO50-52 mode 2, stock
  mediatek,spk-i2s = <3 0>), firmware /vendor/firmware/fs16xx_mono.fsm, stock driver
  snd-soc-fsm.ko. Mainline has only fs210x.c (FS2104/2105). Next: identify the exact chip, see
  whether fs210x fits, else write a minimal driver from snd-soc-fsm.ko, plus an I2S3 out path in
  the AFE.
- 20:30 SPEAKER WORKS (user heard the tone). FS1603 (id 0x0507) needs, after fs1603_reg_init, the
  register tables from fs16xx_mono.fsm: common block (count u16 at 0x88, then {bf u16, val u16})
  and per-scene block (count u16 at 0xba, then {scene u16, bf u16, val u16}); bf = (len-1)<<12 |
  pos<<8 | reg. Scene 0x1 used. Key: reg 0x04 bit 11 (common) and the scene's c0/a1/a0/8a-8c;
  without them ANASTAT (0x05) = 0x0003 and the speaker is silent; with them 0x000f.
  DSP coefficient section (from 0x2ba, count 12 ...) is NOT loaded yet: no EQ/protection tuning.

## Stage F: Bluetooth (2026-12-18) - WORKS
- bt_drv_connac1x.ko (already built with the connsys stack) gives /dev/stpbt once wmt is up.
  HCI over it answers directly: reset ok, read version 0x0d/0x230d, read bdaddr ok.
- rootfs/src/jelly-bt-vhci.c (adapted from q25-bt-vhci.c, GPL-2.0) bridges /dev/stpbt to /dev/vhci
  as hci0, and programs the factory address with vendor HCI 0xfc1a from /lib/firmware/BT_Addr
  (private per-device file: never commit). Built on the phone with gcc into /usr/lib/jelly/.
- rootfs/usr/lib/jelly/jelly-bt.sh + jelly-bt.service (Requires/After jelly-connsys, Before bluetooth).
- Verified after a reboot: hci0 powered with the factory address, scans see nearby devices.
- Verified by the user: pairing a Bluetooth speaker and playing music (A2DP through PipeWire). HID not tested yet.
- Gotcha: `pkill -f <name>` over jssh kills the ssh session itself (its command line matches);
  use `pkill -x`.

## Fingerprint (investigated 2026-12-18, parked)
- Sensor: Sunwave (stock sunwave_fp.ko, HAL vendor.sw.swfingerprint@1.0), on spi0 with GPIO8 irq,
  GPIO110 (0x6e) "sd" line. stock dtbo marks spi0 `tee-only`: the image is read by a trusted app in
  the secure world (MediaTek GenieZone/Trusty, gz_*.ko), the kernel driver only does reset/irq/power.
- No libfprint driver for Sunwave sensors, and the Q25 port has no fingerprint support.
- Paths: (a) drive spi0 from Linux and reverse the sensor protocol from the TA (risk: if DEVAPC locks
  spi0 to the secure world, a Linux access aborts the SoC; probe one register only, attended), or
  (b) port the GenieZone/Trusty client to mainline and talk to the stock TA. Both multi-week+.
- Reverse engineering, round 1 (2026-12-18):
  - sunwave_fp.ko (extracted/sunwave-dis/all.s): spi_setup 1 MHz, mode 0, 8 bit; chip id read and
    all sensor I/O go through tee_spi_transfer(), exported by tkcore.ko (TrustKernel TEE), which opens
    a TEEC session and lets the secure world run the SPI transfer. Linux never drives spi0 on stock.
  - TrustKernel TAs are in vendor_a.img /app/t6 (dumped to extracted/vendor-ta/, private, never commit).
    5b9e0e41-2636-11e1-ad9e0002a5d5c51b.ta (851 KB) is Sunwave's: NOT encrypted, holds the sensor
    drivers for ic 8202/8221/8231/8233/8271 (soft reset, agc image read, touch detect) plus the
    matching algorithm (algo_*).
  - Chip id is not in the saved stock log (expdb only has runtime ioctl lines).
  - Open question: can Linux drive spi0 (1100a000) itself, or does TrustKernel lock it with DEVAPC?
    Untested: a blocked access may panic, and a panic/watchdog reset can drop the bootloader into the
    AEE crash-dump loop that needed a stock Android boot to clear.
- Round 2, SPI0 test (2026-12-18, build #44, kernel/fp-test/): mainline spi-mt65xx + spidev as out-of-tree
  modules, spi0 enabled at runtime by an of_overlay_fdt_apply() module (no flash). Pins already SPI mode 1
  (gpio30-33), power gpio108 high from LK, reset gpio109 released by gpioset, sd gpio110 high.
  RESULT: no crash, but spi0 is firewalled: every register reads 0 even right after writes, 0 irqs,
  all transfers time out. Control on spi1: registers read back, irqs fire, transfers complete.
  => Linux cannot drive the fingerprint sensor directly (DEVAPC, set by the TrustKernel TEE).
- Remaining route: the TEE. tee_spi_transfer opens TA 966d3f7c-04ef-1beb-08b7-57f37a6d87f9 (generic SPI
  TA, not in /app/t6, so built into the TEE OS itself). tkcore.ko is licensed GPL (TrustKernel TKCore
  TEEC v1.0, 1.3-k5.14), so its source is owed by Unihertz on request; no public copy found.
  Plan: port tkcore to 7.3 (or reimplement its SMC protocol from the binary), call the SPI TA for raw
  transfers, reverse the sensor protocol from the Sunwave TA, then a libfprint driver. Weeks of work.
- Round 3, TrustKernel client (2026-12-18): kernel/jelly-tk/jelly_tk.c, ~350 lines, talks the old
  op-tee teesmc abi (linaro optee_linuxdriver at 9a6aeab^) with trustkernel's 0xb2005704 shm register.
  Shared memory MUST be below 4 GiB (32-bit abi): GFP_DMA32. Calls run on cpu0.
  RESULT: open session to the spi ta 966d3f7c-... works (session 0x1bf558), invoke cmd 0 works, and the
  sensor answers the first stock id read: tx a0 5f 00 00 00 00 -> rx 00 53 53 75 6e 57 = "SunW" at
  bytes 2-5, exactly what sf_probe checks. THE FINGERPRINT SENSOR IS REACHABLE FROM LINUX.
  The tee sends rpc 0xffff0006 (a1 1, a2 1/0) around every transfer: trustkernel's clock on/off
  request for spi (tee_clkmgr); answered as unknown, harmless since the module keeps spi0 clocks on.
  Next: decode sf_probe after "SunW" (0x7d0) for the exact model, then image capture from the TA.
- Round 4, protocol + chip id (2026-12-18): Sunwave TA decompiled with Ghidra 12.2 (headless, in the
  scratchpad; functions named from their log strings). 827x family framing:
  read_cmd [c,~c]+n, read_buffer [60 9f a 00]+n, write_cmd [c,~c,v,crc8], write_reg
  [50 af r v crc8] then [21 de] returns (crc, 1). crc8 poly 0x31 msb-first init 0.
  "SunW" = read_cmd(0xa0, 4), the family signature. Types: 0x8233, 0x8271, 0x8273, 0x8281.
  Reset: write_cmd(0x08) idle, write_cmd(0x8f) soft reset, 2 ms, idle; then buffers read back.
  CHIP: buffer 0x00-0x03 = 00 00 82 33 -> SUNWAVE SW8233, version (buffer 0x04) 0x09.
  kernel/jelly-tk exposes /dev/jelly_tk_spi (write = full duplex tx, read = rx); tools/fp/sw8271.py
  speaks the framing.
- Double-tap to wake works (omamobile-doubletap on the Goodix touchscreen, verified by the user 2026-12-18).

## Sleep / power (2026-12-18 night, build #46-#48)
- Firmware: PSCI 1.1, original StateID format, no OSI, no SYSTEM_SUSPEND (mem_sleep = s2idle only).
- Stock idle states (cpuoff_l/b 0x10001/0x10002, clusteroff_l/b 0x1010101/0x1010102, mcusysoff,
  system_*) tried in build #46: registered fine, but TF-A refuses nearly every CPU_SUSPEND
  (cluster-off: 780k rejected vs 1.2k entered in ~1 min), so the idle loop spins on SMCs. Removed
  again in #48 (block saved in the dts .idle-states-bak). Stock enables them through MediaTek's lpm
  stack (mtk-lpm.ko, mtk-lpm-plat-v1.ko, mcupm.ko; drivers/misc/mediatek/lpm, GPL): that is the next lead.
- s2idle works: `rtcwake -m freeze` suspends and resumes; Wi-Fi and BT survive.
  - wakes: power key (PMIC chain) yes; Wi-Fi traffic yes (wakes within ~1 s); RTC alarm NO during
    suspend (fires fine while awake; mt6358-irq arms the parent EINT 137 at init).
  - USB gadget (NCM) does not come back after resume: unplug/replug needed.
- Reboot to fastboot from Arch: `systemctl reboot --reboot-argument=bootloader` (syscon-reboot-mode).
- Double-tap to wake works (omamobile-doubletap), but only while not suspended.
- Correction (later the same night): the RTC alarm DOES wake from s2idle (logged test, radios off:
  slept 21 s on a 20 s alarm). Earlier "no RTC wake" was Wi-Fi waking it at once plus the USB link
  dying. tools/sleeptest.sh runs one logged cycle and rebinds the gadget afterwards.
- USB after resume: the phone's DHCP pool had one address still leased to the PC's old MAC.
  10-usb0.network now has PoolSize=10 (copy in rootfs/etc/systemd/network/); initramfs/init pins
  ncm dev_addr/host_addr (02:4a:53:00:00:01/02), active from the next kernel build.
- Reachable without IPv4: `ping -6 ff02::1%<pc usb iface>` finds the phone's link-local address.
- App switcher previews: black for the user earlier, fine on a later test (no screencopy errors).
  One earlier quickshell "Ending recording due to screencopy failure". Watch for it.
- grim/screencopy waits forever while Hyprland has the monitor dpms-off (expected).
- CPU idle states WORK (build #52, states restored): TF-A refuses CPU_SUSPEND for the first 40 s
  after boot (MediaTek cpu_pm CPUPM_READY_MS = 40000 in public TF-A cpcv3_2), which was all the
  "rejected" count. After 40 s refusals stop (cpu6: 0 new in 30 s) and cpu-off / cluster-off are used.
  mcusysoff and system_* states are not added (need MCDI/SPM handshake, public TF-A mt8186 mcdi).

## Fingerprint: first ridge images (2026-12-19)
- Resumed at the user's request: goal is an open-source libfprint driver for their own phone.
- Frame read works through the 12-byte spi ta in 9-byte chunks ([09 f6 00] + 9), 4160 bytes in
  ~0.15 s; the chip's crc (cmd 0x20) matches.
- Frame data is scrambled: chained xor over 4-byte groups, key 89 64 b1 e2 (setting 0x8231 for
  chip 0x8233), key restarts every 128 bytes. tools/fp/sw8233_decode.py.
- Decoded pixels: 52x40, 16-bit little endian, 10-bit range. In the current image mode each pixel
  is 0 or 1023: a threshold set by reg 0x84 (window ~0x1a-0x2a; 0x83 is a coarser offset).
- With a finger on the sensor, 0x84=0x26 gives clear ridge patterns.
- Next: gray levels (stack frames over several 0x84 thresholds, or find the real adc mode),
  finger detect, then a libfprint image driver.
- Grayscale (2026-12-19): tools/fp/sw8233_gray.py stacks binary scans over a 0x84 range;
  tools/fp/sw8233_touch.py waits for a finger (binary fraction at 0x26 rises above empty+0.25),
  binary-searches the 50% threshold (lands 0x2a-0x2f with a finger), sweeps it +-7 (15 scans,
  ~5 s per image). 8/8 touches captured; ridges clear in about half.
- Next: remove row/column fixed pattern, denoise, cut capture time (~0.2 s per scan, 463 spi ta
  calls per frame), then matching in jelly-fpd behind Omamobile's omamobile_udfps bridge.
- SPI TA length limit is enforced by the TA itself: >12 bytes returns 0xffff0006 (bad parameters,
  origin TA) in both fifo (com_mod 0) and dma (com_mod 1) mode. jelly_tk now accepts up to 8192
  and switches com_mod by length (param spi_dma_from), but 12 is the real cap. A frame is ~0.15 s
  in 9-byte reads, so a single-scan gray mode would be fast enough; the 15-scan stacking is not.
- Gray-mode hunt (2026-12-19): no single-scan gray mode found. Image mode is 1 bit per pixel per
  scan: 0x84/0x83 move the comparator level, 0x11/0x16 gain fields do nothing visible, 0xe0
  (scan times / integration) shifts the level, 0xea no effect. Stock row calibration starts from
  06=1 11=00 84=a0 83=80 16=00 (const at ta 0x2b820c + globals) and writes per-row 5-bit offsets
  as (row, value) pairs through the alternate bank (batch header 52 ad); with that start point
  this unit reads all 0. Stock capture loops over several scans and has an "auto_agc_scan ...
  historgam" routine, so multi-scan stacking is probably the vendor's method too.
- Plan: keep stacking, make it fast (reuse the last window instead of a binary search, fewer
  scans), add row-offset calibration for the grid lines, then matching.
- Fingerprint PARKED again (2026-12-19, user's call). State at the stop:
  - Working: raw frames through the 12-byte SPI TA, descramble, 1-bit-per-scan images, grayscale by
    stacking threshold scans (tools/fp/sw8233_gray.py, sw8233_touch.py), ridges visible in ~half the
    touches. ~5 s per image; plan was window reuse + fewer scans, row calibration, then matching in
    a jelly-fpd helper behind Omamobile's omamobile_udfps bridge (fprintd + omarchy setup script).
  - The vendor trusted-app route (enroll/match in the secure world) was considered again; no new
    progress there.

## GPU check (2026-12-19)
- Hyprland (aquamarine) and quickshell render on panfrost (renderD128), GLES 3.0 context (3.2
  refused, falls back cleanly). glmark2-es2-wayland short run: score 1589.
- devfreq simple_ondemand 390 MHz - 1.1 GHz, reaches 1.1 GHz under load within 1 s, back to 390
  at idle. OPP voltage 675 mV @390M .. 900 mV @1.1G on vgpu, coupled with vsram_gpu.
- Runtime PM: suspended ~97% of the time, autosuspend 50 ms.
- Omamobile already disables blur and shadows; damage tracking full; DSI-1 480x854@60, scale 1.
- Remaining accel gaps: no hardware video decode (MediaTek vcodec not brought up), direct
  scanout off (render:direct_scanout 0).

## Video decode survey (2026-12-19)
- Stock: vdec@16000000 "mediatek,mt6789-vcodec-dec" (irq spi 0x1ca, larb, 12 iommu ports, vdecsys
  clocks), venc@17000000. vcp-support = 0: no video co-processor. Firmware role is the Android
  userspace daemon vpud (/vendor/bin/vpud -> v3avpud.mt6789), 32-bit ARM bionic, talking to the
  vendor kernel module mtk-vcu (/dev/vpud) + mtk-vcodec-dec-v1 (V4L2 stateful m2m) + cmdq/gce.
- Register programming lives in 32-bit ARM libs in vendor /lib: libvcodecdrv.so (1 MB),
  libh264dec_sa.ca7.so (417 KB), libvp9dec_sa.ca7.so (350 KB), libvpud_vcodec.so.
  Extracted to extracted/vendor-img/ (private, never commit).
- Mainline mtk-vcodec has no vpud/VCU path (only VPU mt8173, SCP mt8183/86/92/95).
- Source found (2026-12-19): MediaTek's GPL vendor video driver for MT6789 is in Xiaomi's kernel
  release for the Redmi Note 13 Pro 4G (emerald, Helio G99 Ultra = MT6789), branch emerald_r-u-oss
  of github.com/MiCode/Xiaomi_Kernel_OpenSource (Linux 5.10.209). Sparse checkout in
  ref/xiaomi-emerald: drivers/media/platform/mtk-vcu (mtk_vcu.c 3445 lines, /dev/vpud) and
  drivers/media/platform/mtk-vcodec (+ v1/ platform code, matches stock mtk-vcodec-dec-v1.ko).
- Mainline 7.3 already has: clk-mt6789-vdec/venc, vdec power domain (spm), mt6789 GCE mailbox, smi.
  Missing: mt6789 in mtk_iommu (M4U). Plan: run vdec with larb ports in bypass + CMA buffers,
  like the display path.
- Plan (option 1, user chose "weeks"):
  1. vdec device tree node + clocks/power/larb, hardware alive (read VDEC_SYS regs).
  2. port mtk-vcu + mtk-vcodec decoder (v1) as out-of-tree modules for 7.3.
  3. run stock 32-bit vpud + libs in a minimal Android (bionic) root on the phone (CONFIG_COMPAT=y).
  4. test with v4l2 m2m decode (H.264 first), then GStreamer v4l2 decoder / Chromium.
- Step 1 done (build #56): pd_vdec + larb4 enabled in the board dts, test node jelly,vdec-probe
  + kernel/jelly-vdec/jelly_vdec_probe.c (load by hand). Domain powers on, vdec_sel 546 MHz,
  VDEC_SYS reads 00000111 00000111 00000001 ... (clock-gate state), VDEC_BASE/VLD zero (reset),
  MISC +008.. ffffffff (irq masks). No bus hang. larb4 driver fails (needs smi_common_disp, which
  is disabled on this board); its clock is enabled directly for now.
- ABI check vs the phone's own stock modules (2026-12-19): message ids 0xA000-0xA008, 0xC009,
  0xD000-0xD008 identical; INIT 24 bytes, START 28 bytes identical; /dev/vpud ioctls identical
  (share_obj 88, mem_obj 32, gce_cmdq_obj 32, gce_obj 16, map_obj 16, disp_iova_obj 4). Xiaomi's
  emerald source is the same generation as Unihertz's build: the stock vpud should work with it.
- Port started (2026-12-19): kernel/jelly-vcodec/ = copy of xiaomi mtk-vcu + mtk-vcodec +
  include/linux/mtk_vcu_controls.h, own Makefile (decoder only: jelly-vcu.ko, jelly-vcodec-dec.ko,
  vcu path, v1 platform code), compat/ for mediatek-only headers. First pass missing: aee.h
  (aee_kernel_warning_api -> pr_warn), mtk_heap.h (dmabuf_to_secure_handle -> stub, no svp),
  linux/soc/mediatek/mtk-cmdq-ext.h. GCE ops used by vpud packets (VCU_GCE_SET_CMD_FLUSH):
  write(mask, pa), read_addr -> spr, poll_addr, poll_timeout, wfe(event), mem_move, set_event;
  all have mainline equivalents in mtk-cmdq-helper (write_mask_pa, read_s, poll_addr, wfe,
  mem_move, set_event, assign). cmdq_pkt_create/destroy and flush_threaded need wrappers
  (mainline: caller-allocated pkt, mbox_send_message + rx callback). Secure (cmdq_sec_*) paths
  and the encoder are dropped.
- MILESTONE (2026-12-19, build #58): vendor vcodec port loads and talks to the stock daemon.
  - kernel/jelly-vcodec: jelly-vcu.ko (vcu + mem + util + compat/jvc_cmdq.c gce shim) and
    jelly-vcodec-dec.ko. load by hand: insmod /usr/lib/jelly/jelly-vcu.ko, jelly-vcodec-dec.ko.
  - /dev/vcu + /dev/video0 "mtk-vcodec-dec" (V4L2 m2m mplane, stateful).
  - Android root (private, never commit): tools/vcodec/build-android-root.py extracted
    extracted/android-root /bin/mt6789/v3avpud.mt6789 /bin/vpud lib:<dlopen libs>; copied to
    /opt/android-vpud on the phone (bind dev/proc/sys). The daemon MUST run as comm "v3avpud"
    (kernel matches current->comm): symlink vendor/bin/v3avpud -> v3avpud.mt6789, then
    LD_LIBRARY_PATH=/vendor/lib/mt6789:/vendor/lib:/vendor/lib/vndk:/system/lib chroot R /vendor/bin/v3avpud -f
  - Query-cap round trip works: OUTPUT formats H264 H265 HEIF MPG2 MPG4 H263 VP80 VP90 WVC1;
    CAPTURE formats are MediaTek block/tile formats (MM21, MT21...), so a detiler (or the MDP)
    is needed for display.
  - Fixes needed so far: 1028-byte log ioctl alias, compat ioctl without compat_alloc_user_space,
    fh_to_ctx(file_to_v4l2_fh(file)), platform_get_irq, CONFIG_MTK_IOMMU paths off.
  - Next: decode a real H.264 clip (v4l2-ctl or GStreamer v4l2h264dec), check GCE packets run.
- Progress after the milestone (2026-12-19, modules only, kernel still #58):
  - GStreamer `v4l2h264dec` (and VP8/VP9/MPEG-2/MPEG-4/H.263) registers and negotiates.
  - Fixes: daemon runs as comm `v3avpud` (symlink); Unihertz-only ioctls VCU_SET_MMAP_TYPE
    (0x4010760d, 16-byte map_obj) and the 1028-byte log ioctls (NR 11 get, NR 12 set); mmap of
    map type 1 (mm, writecombine) and 2 (cacheable) by plain physical address (no IOMMU, the
    32-bit daemon cannot pass the 0x20/0x40xxxxxxxx offset tags); default bitstream sizeimage
    when userspace passes 0; stepwise frame sizes with step 1; MM21 as the default capture format;
    `reserved == 0` treated as "no general buffer"; plain (non-dmabuf) MMAP buffers mapped directly.
  - Biggest fix: Unihertz's (Android GKI) build has VIDEO_MAX_FRAME = 64, so the shared VSI rings
    hold 64 entries, not 32: DEC_MAX_FB_NUM/DEC_MAX_BS_NUM = 64. Every later field was 0xD00 off
    before. Offsets now match the stock module (sizeof 0x35b8).
  - The daemon logs through Android's logd socket: tools/vcodec/logdw.py stands in for it
    (binds /dev/socket/logdw and prints the messages).
  - Blocker: the daemon's working-buffer allocation fails ("VCU VCODEC_ALLOC fail",
    Vdec_Drv_H264_open -83): no CMA. kernel/jellystar.config now asks for CONFIG_CMA, DMA_CMA and
    a 256 MB pool; that kernel was not built or tested yet.
  - Still open: first decoded frame, the daemon's 720p cap ("eFuse dev open fail"), MM21
    detiling for display, autostart, encoder.
- Decoding works (2026-12-20, kernel #58 + 256 MB CMA pool, everything else in the modules):
  - H.264 at 320x240, 1280x720 and 1920x1080 decodes every frame; compared with ffmpeg's
    software decode the output is bit-exact (luma and chroma), also after GStreamer's
    `videoconvert` detiles it. 1080p: about 187 fps decode only, 58 fps with a 4-thread detile.
  - The daemon blocked in `perf_lock_acq` (a hwbinder call to Android's power HAL) until the
    kernel's 5 s IPI timeout killed it: `tools/vcodec/stubs/libmtkperf_client_vendor.c` answers
    at once and replaces the vendor library in the android root.
  - Plain GStreamer MMAP capture buffers have no dma-buf: NULL guards on the vendor's
    get_file/fput of `fb_base[].dmabuf`.
  - "Fail to Fetch Barrel shifter" had three causes: the vendor clock parser only enabled clocks
    with Unihertz's name prefixes (unprefixed names now go to the main clocks); the vdec power
    domain came up through mtk_smi_larb_get on Android (now our own runtime PM); and larb4
    resets with the IOMMU bit set on every port (now cleared to physical addressing after every
    power-up).
  - The decoder writes chroma right after luma in one buffer and ignores the second plane
    address: MM21 is offered as one plane (fourcc M21S).
  - Every vdec register read 0x000107b0 whenever the screen was off: the vdec reaches DRAM
    through the display SMI, clocked from `disp_sel`, which the display gates when it blanks.
    The decoder now holds `disp_sel` while it is clocked. Enabling the `smi_common_disp` node
    instead was tried and is wrong: its runtime suspend gates `mm_smi_*`, which the display
    never refcounted, and the screen turned to rainbow noise (reboot also hung in DRM shutdown).
  - GStreamer never finished at end of stream: the vendor calls the bitstream side
    `MTK_FMT_DEC`, so enum_fmt marked the decoded formats as compressed. The OUTPUT formats are
    now COMPRESSED | DYN_RESOLUTION, GStreamer waits for the first source-change event, and the
    final LAST buffer ends the stream.
  - Random "Decode Error ... at MC" and ISR timeouts, even on intra-only clips: the daemon
    writes through cacheable mmaps and its flush ioctls end in dma-contig syncs that do nothing
    for coherent CMA buffers. All its buffer mappings are write-combined now. (Lowering
    `vdec_sel` made the errors worse, so it was not voltage.)
  - 720p cap: the daemon reads its feature fuses from `/proc/device-tree/chosen/atag,devinfo`
    (0x194 bytes, bond bits in the word at 0x10), which LK adds to Android's device tree only.
    `jelly-vcodec-start` mounts a chroot-only tmpfs over `chosen` with a zero blob.
  - GStreamer got 1920x1088: the daemon's pic size is aligned; the default crop/compose
    rectangles now come from its crop info.
  - `jelly-logdw.service` and `jelly-vcodec.service` start the daemon at boot; both skip
    themselves until `/opt/android-vpud` exists.
  - Still open: the MDP (hardware detile/scale) and the encoder.

## Notification LED and rear light strips (2026-12-20)

- Front notification LED (top left): Awinic AW2033 on i2c7 @0x45, chip id 0x09.
  Register layout matches the AW2013 (LCTR 0x30, LCFG 0x31-33, PWM 0x34-36,
  timing from 0x37), with differences: the LCFG current field is 4 bits (0-15),
  and 0x04 is a second global control register. Channels: 0 red, 1 green, 2 blue.
  - The bootloader leaves red on (GCR 0x03, GCR2 0x01, LCFG0 3, PWM0 0xff), so
    the LED looked "always red" before the driver.
  - Brightness: stock current is level 3 of 15. Level 15 is clearly brighter.
    GCR2 values 0, 2 and 3 are all dimmer than 1, so it stays at 1. Blue is weak
    even at level 15. An equal mix looks orange, so white needs red and green
    turned down (about 40% / 60%).
  - Driver: mainline leds-aw2013 plus an aw2033 variant
    (kernel/patches/0008). DT node in 0002, all channels at level 15.
    The chip handles hardware blink through the timer trigger.
  - feedbackd: the Arch package's udev rules call /usr/libexec/fbd-ledctrl, but
    the binary is /usr/lib/fbd-ledctrl. rootfs/etc/udev/rules.d/72-feedbackd.rules
    replaces the package rules, with the right path, for *:status only (the
    flash stays out of feedbackd). alarm joins the feedbackd group
    (jelly-omamobile-setup.sh). The end-to-end feedbackd event test still needs a
    re-login or reboot.
- Rear light strips: TODO, not working yet. From the stock DT (lampbelt_leds):
  - two strips; power gpios 106 and 120, enable gpios 107 and 104;
  - pwm channel 2 (the bootloader leaves GPIO159 in PWM_2 mode, so it is likely
    the data/dim line);
  - strip type read from SoC auxadc channel 6 (white 0-500, colour 600-1200);
    our kernel has no SoC auxadc driver yet;
  - stock driver attributes: chs, colors, duty, mode (pattern data comes from
    userspace).
  - Hand tests with gpioset (each line driven, the rest low):
    - all four gpios high (with 159 low, and then high): every strip LED lights,
      bright white;
    - any single gpio: nothing;
    - pairs 106+107, 120+104, 106+104, 120+107: nothing.
  - So it seems to need at least three of the lines, or a specific combination.
    Untested: triples, 159 kept in PWM mode with a running PWM, and whether
    "colors" means an RGB strip variant.

## IR blaster (2026-12-20)

- Stock DT: `irtx_pwm` on general PWM channel 0 (pwm@10048000), powered from
  vio28, no enable gpio. The bootloader leaves GPIO95 in PWM_0 mode.
- DT (patch 0002): pwm0 enabled with the GPIO95 PWM_0 pinmux, plus an
  `ir-tx` node (`pwm-ir-tx`). The result is `/dev/lirc0`, raw send plus
  scancode encoders, usable with `ir-ctl` (v4l-utils).
- PWM bug (patch 0009): the Zinwa patches map mt6789 to the mt8183 PWM layout
  (channels from 0x10). On this SoC those registers ignore writes. Write
  probing found the channels at 0x80, 0x40 apart (0xb4 is a live
  sent-periods counter), with the 26 MHz select at 0x74. Fixed with an
  mt6789-specific data entry. Before the fix the LED never pulsed.
- Checked: a phone front camera sees the LED. Sampling PWM_EN during an
  NEC send gives 9035/4503 us header and ~555/565/1690 us bits, so the timing
  is within a few percent. The kernel warns "TX will not be accurate as PWM
  device might sleep", but in practice the timing is fine.
- Not working yet, both codes unconfirmed:
  - DeLonghi split AC: IRremoteESP8266 DelonghiAc frame (64 bit LSB first,
    0x53 header byte, checksum = sum of bytes 0-6). Off sent twice, no reaction.
    That protocol came from a portable unit (PAC A95); split units are likely
    another OEM protocol.
  - ViewSonic PX701-4K projector: NEC 0x83/0xF4 (address from the PJD6212
    manual's IR table), power data tried as 0x17, 0x87 and 0x57, no reaction.
    Next: sweep all 256 commands on 0x83/0xF4 with the projector on, or
    capture the real remote (needs an IR receiver; the phone has none).

## Battery gauge: 0% blips (2026-12-20)

- Symptom: UPower now and then showed 0% for a moment, and the percentage
  wobbled by about 4 points under load. The kernel log had `failed to report
  'capacity' property: -6` (ENXIO: the OZ8806 did not ack an I2C read),
  67 times in one long boot. UPower treats a failed read as 0.
- Fix (patch 0006): every register read is retried 3 times (1-2 ms apart),
  and if all three fail the driver serves the last good value with a
  rate-limited warning. The OCV estimate (voltage plus IR drop) is low-pass
  filtered with a 60 s time constant, and resets after a gap (boot, resume).
- Result: with readings 4 times a second, the percentage holds steady while the
  current swings from +130 to -730 mA. Under minutes of full CPU load it
  still sags slowly (36 -> 30 over 20 s), because sustained load pulls the
  voltage below what the IR model corrects. Properly fixing that needs
  coulomb counting; whether the chip has a hardware charge counter is still
  unknown.
- Proper fix, same day: coulomb counting. Register 0x14 is the chip's charge
  counter (CAR, signed 16 bit, counts up while charging). Calibrated against the
  current register: 43 counts = 21 mAh over 150 s at ~504 mA, so a count is
  5 uVh across rsense (0.5 mAh at 10 mohm). The vendor module has
  afe_read_car / afe_write_car; we only read it.
  - 100% = the charger's FULL at constant-charge-voltage-max (now in the
    battery node: 4.20 V). On the OCV table that is 83%, so the usable full
    charge is 1693 mAh of the 2040 mAh design.
  - The count starts from the filtered OCV estimate. Below 80 mA it is pulled
    towards the OCV estimate (30 min time constant), and below 5% OCV the OCV
    estimate caps it. It shows 100% only after the charger reports full.
  - New properties: charge_now, charge_full.
  - Test: 30 s of full CPU load, capacity steady at 34% (before: 36 -> 30).
  - Not verified yet: the full anchor (needs a charge to full), and how
    accurate it is over a whole discharge.
- Capacity learning, same day: after the charger reports full, the driver
  counts the raw charge taken out (before any correction). Once the cell has
  rested 5 min (current and the counter's interval average below 80 mA, so
  suspend counts as rest), with OCV at 50% or less and at least 40% taken out:
  capacity = taken out / (1 - OCV share). The result is blended half way in,
  and only accepted between 50% and 110% of the 1693 mAh nominal. Putting
  20 mAh back in ends the session. charge_full is writable (a write keeps the
  percentage, and an implausible value gets -ERANGE).
  rootfs: /usr/lib/jelly/jelly-battery-capacity with jelly-battery.service
  (restore at boot, save at shutdown) and jelly-battery-save.timer (hourly),
  state in /var/lib/jelly/battery-charge-full. Tested: the write, the range
  check and save/restore. A real learning cycle is not done yet; it logs
  "learned capacity ..." in the kernel log.
- ViewSonic PX701-4K follow-up: the PX701-4K remote codes decoded from
  smith6612.me (Pronto, captured with the remote on ID1) are plain NEC on
  0x83/0xF4 with valid command inverses: Power Off 0x4E, Menu 0x30, Source
  0x40, HDMI 0x58, Up/Down/Left/Right 0x0B/0x0C/0x0E/0x0F, Select 0x15, Exit
  0x28, Vol+/- 0x82/0x83, Mute 0x14. Send with e.g.
  `ir-ctl -S necx:0x83f430` (Menu). Power On is a rolling code per that author,
  and a sweep of all 256 commands on 0x83/0xF4 with the projector in standby
  did not wake it. A second sweep, each code as a held press (frame plus
  4 NEC repeats), did not wake it either. So IR can control a running projector (not yet
  confirmed on screen) but cannot switch it on. Other ways to switch it on:
  HDMI-CEC, direct power-on plus a smart plug, or RS-232.
- Parked until an IR receiver works (the user has an RP2040 board with an IR
  sensor). Plan: capture 5-10 presses of the real remote's power button and
  check them for a toggle, alternating or counter pattern. Also check our own
  blaster's output against the capture.

## App switcher previews and the touch buttons (2026-12-21)

- Blank previews for Chromium, X (a Chromium web app) and sometimes Claude
  Desktop: opening recent apps closes the on-screen keyboard, so the window
  grows while its live copy runs. Hyprland fails that frame. Quickshell's
  ScreencopyView then drops the copy for good (hasContent false; it never
  emits `stopped`), and the card stays blank.
  Fix: rootfs/usr/share/jelly/omamobile-patches/0001 (against
  omamobile-shell 0.2.181). A card that loses its picture, or gets none
  within a second, starts its copy again (5 tries at most).
  /usr/lib/jelly/jelly-omamobile-patches applies it, and a pacman hook
  (90-jelly-omamobile-patches.hook) re-applies it after upgrades. Verified by
  the user. Worth sending upstream (github.com/derekross/omamobile).
- Chrome's help page kept opening: the replacement GT917S panel's three
  capacitive buttons come through the goodix driver as Meta and F1-F6, and
  F1 is Chrome's help. rootfs/etc/udev/hwdb.d/61-jelly-goodix-keys.hwdb sets
  scancodes 0-6 to reserved (checked with EVIOCGKEYCODE: all 0).
  jelly-omamobile-setup.sh runs systemd-hwdb update. Double-tap to wake
  does not use these keys.

## Red key (2026-12-21)

- The red programmable key is KEY_PROG1 (148) on mt6779-keypad, with clean
  down/up events (a double tap was 90 ms apart).
- First version: rootfs/usr/lib/jelly/jelly-redkey as a root service; it read the
  keypad without grabbing it. A double tap (within 0.4 s) toggles
  white:torch, the LED the Omamobile torch tile drives. Verified by the user,
  and the tile follows. The Torch tile itself also works.
- Now configurable (same day): a user service plus ~/.config/jelly/redkey.json
  with single/double/hold set to none, torch or exec:<cmd>. See docs/red-key.md. A settings
  page in the shell is a possible later step.

## Camera: sensors found (2026-12-21)

- Stock: legacy MediaTek imgsensor/ISP6s stack (imgsensor_isp6s, camera_isp,
  camera_dip_isp6s, seninf*), driven by the closed Android camera HAL.
- Sensors (stock imgsensor module + chip IDs read on our kernel):
  - main: Samsung S5KGM2 (48 MP, 4000x3000) on i2c8 at 0x10, id 0x08d2.
    Same bus: 0x0c (likely the AF actuator), 0x50 (OTP EEPROM, not read),
    0x58 (unknown).
  - front: Sony IMX219 (8 MP) on i2c4 at 0x10, id 0x0219. Mainline has
    an imx219 driver.
- Wiring (stock overlay): rails are GPIO-switched LDOs. Shared vcamio GPIO18.
  Main: vcama GPIO34, vcamd GPIO35, pdn GPIO19, rst GPIO20, MCLK CMMCLK2
  (GPIO128, topckgen camtg3_sel). Front: vcama GPIO36, vcamd GPIO37,
  pdn GPIO15, rst GPIO16, MCLK CMMCLK0 (GPIO126, camtg_sel). The bootloader
  already muxes the MCLK pins and the i2c4/i2c8 pins; camtg muxes sit at 24 MHz.
- tools/camera/camprobe.py does it without a reflash: switches the rails,
  ungates the MCLK, bit-bangs i2c4/i2c8 over libgpiod and reads 0x0000.
  i2c4 and i2c8 are still disabled in our dts.
- Missing for pictures: no mainline MIPI CSI receiver (seninf) or raw DMA
  (camsv) driver for any MediaTek phone SoC (BayLibre's unmerged mt8365
  seninf+camsv series is the closest template), no S5KGM2 driver. The hardware
  ISP needs MediaTek's closed 3A userspace, so the plan would be raw capture +
  libcamera's software ISP.
- Register sources for a seninf + camsv driver (all GPL kernel code, read for
  register meanings only):
  - On MT6789 (ISP6s) the stock kernel only maps the seninf/camsv registers;
    the closed camera HAL programs them. Xiaomi's rock-u-oss kernel (Poco M5,
    MT6789) confirms this. Its isp_6s cam_regs.h still gives a few camsv
    offsets: MODULE_EN 0x10, INT_EN 0x18, INT_STATUS 0x1c, SW_CTL 0x20,
    TG_SEN_MODE 0x130, TG_VF_CON 0x134, TG_INTER_ST 0x16c, IMGO_BASE_ADDR
    0x420, FBC_IMGO_CTL1 0xa00.
  - ISP7.1 (MediaTek v4l2 camsys in Xiaomi daumier-s-oss, MT6983) has the
    same camsv register order as MT6789, shifted by 0x30 in the top and TG
    parts; its DMA and FBC blocks sit elsewhere.
  - MT8183 (ISP5) seninf in ChromeOS chromeos-5.10
    (drivers/media/platform/mtk-isp/isp_50/seninf) uses one 0x1000 page per
    seninf with the top control in the first page, the same layout as
    MT6789's DT (seninf_top/seninf1 at 0x1a004000, seninf2-6 every 0x1000).
    Best template for the receiver.
  - BayLibre's MT8365 ISP3.0 seninf+camsv (v8, Jan 2025, not merged) is the
    model for the v4l2/media-controller structure.
- Power: the MT6789 CAM power domains (12-14) are in the dtsi, but genpd
  only registers disp on our kernel. As with vdec, the driver will have to
  power the CAM domain itself. Reading camsys registers with the domain off
  hangs the bus, so no register probing until that exists.

### Camera: highlight wrap fixed (2026-12-21)

- Cause: camsv's packer input width. Register camsv+0x2d0 (PAK_CON on
  newer camsv, PAK_IN_BIT in bits 20:16) resets to 0x000c0010 = 12-bit
  input, but the TG hands over 14-bit msb-aligned samples, so every 10-bit
  pixel came out shifted left by 2 and cut to 10 bits (bright areas
  wrapped to dark: purple/green blotches). Writing PAK_IN_BIT = 14 (what
  MediaTek's isp7 camsv driver does) gives exact raw10: colour-bar white
  1023, natural noise (values no longer multiples of 4).
- Found by sweeping camsv 0x170-0x3fc on the sensor test pattern.
- Driver now outputs SRGGB10 (10 bits in 16), which libcamera's soft ISP
  handles on the GPU path too. Tuning file black level back to 4096
  (64 at 10 bits). Debug module parameters removed.
- Colour: imx219.yaml gets libcamera's raspberry pi imx219 colour matrices
  (2860-5858 K) as a starting point; black level measured at exactly 64
  on all four channels (exposure 4 lines, gain 0).
- Frame rate: omacam previewed in the full 3280x2464 mode (15 fps max).
  libcamera's simple pipeline only picks the binned 1640x1232 mode when the
  requested size fits the soft ISP's output for it, which is a few columns
  narrower, so asking for 1640x1232 falls back to the full mode. The lens
  table rootfs/usr/share/jelly/omacam-lenses.toml (installed as
  ~/.config/omacam/lenses.toml) asks for 1632x1232 previews (30 fps) and
  3264x2464 stills.
- libcamera: the phone's libcamera is Omamobile's package (0.7.2-4.23,
  57 patches: exposure and white balance carried across a mode switch,
  faster AGC, highlight handling, noise reduction). A plain v0.7.2 build
  with only the jelly-cam line had replaced it, which is why taking a
  photo (a switch to the full mode) stalled and flashed green. Rebuilt
  from omamobile's packages/libcamera patches plus
  rootfs/usr/share/jelly/libcamera-0001-simple-add-jelly-cam.patch (now
  made against that stack), meson options as in its PKGBUILD,
  buildtype release.
- Install, not scripted yet: the camera needs libcamera rebuilt from
  omamobile's packages/libcamera with
  rootfs/usr/share/jelly/libcamera-0001-simple-add-jelly-cam.patch added,
  and rootfs/usr/share/jelly/omacam-lenses.toml copied to the user's
  ~/.config/omacam/lenses.toml. jelly-cam.ko is built by build-modules.sh
  and installed to /lib/modules/<rel>/extra by install-rootfs.sh.

## Main camera (2026-12-21)

- Sensor: Samsung S5KGM2 (ISOCELL GM2, 48 MP quad bayer) on i2c8 at 0x10,
  chip id 0x08d2. Rails: vcama gpio 34, vcamd gpio 35, shared vcamio gpio
  18; pdn gpio 19, rst gpio 20 (both active low). MCLK CMMCLK2 (gpio 128,
  camtg3_sel) at 26 MHz from tck_26m_mx9: the register tables are for
  26 MHz.
- Driver: kernel/modules/jelly-cam/s5kgm2.c. Register sequences
  (s5kgm2_regs.h) from MediaTek's GPL imgsensor driver as published in
  Samsung's Galaxy kernel sources (s5kgm2_mipi_raw). Two modes, both 2x2
  binned to an ordinary GRBG bayer: 4000x3000 at 30 fps and 1984x1112 at
  120 fps. Gain register 0x0204 (32 = 1x), exposure 0x0202 in lines,
  frame length 0x0340. Streams on 4 lanes, link 676 MHz.
- CSI: port 1 (4 lanes); the front camera is on port 0. jelly-cam now has
  one video node per camera; they share seninf and camsv2, so only one
  streams at a time (EBUSY otherwise).
- Seninf clock limit: with one pixel per clock the seninf -> camsv path
  only works up to 312 MHz (univpll_d4_d2). At 392 MHz it fails 2 runs in
  3, at 458/499 MHz always: camsv raises DMA errors and delivers no frames
  (measured on the front camera, so not sensor specific). The dt sets all
  four seninf muxes to 312 MHz.
- Two pixels per clock: the main sensor's lines arrive at ~385 Mpixel/s, so
  it needs the 2-pixel mode. It takes four settings: seninf mux
  PIX_MODE_SEL = 1, cam mux CHK_CTL pixel mode = 1, camsv TG_SEN_MODE bit 1
  (double data bus) and camsv PAK bits 6:5 = 1. The PAK field was found by
  sweeping bits with the front sensor's colour bars; bit 5 gives a
  bit-exact frame against one-pixel mode, bit 6 drops every other pair
  (probably 4-pixel mode). jelly-cam switches when the link carries more
  than 300 Mpixel/s.
- A camsv DMA error interrupt repeats on every clock once raised: it used
  to starve the phone for minutes. The driver now counts it once and masks
  it for the rest of the stream.
- libcamera: the soft ISP's GPU debayer (panfrost) is about 3x slower here
  than its CPU path: 20 full 12 MP frames take 5.9 s on the GPU and 1.7 s
  on the CPU (LIBCAMERA_SOFTISP_MODE=cpu); previews are faster on the CPU
  too. Not made the default yet.
- Tuning: rootfs/usr/share/libcamera/ipa/simple/s5kgm2.yaml, black level 64
  (10 bit, measured), colour matrices borrowed from the front camera until
  both are calibrated. omacam lens table: preview 1984x1112, stills
  4000x3000, rotation 270 (checked on the phone).
- Autofocus: the actuator at i2c8 0x0c is a Dongwoon DW9800W (register
  0x00 reads 0xf2, 0x07 reads 0x60). Its registers follow mainline's dw9719
  driver (control 0x02, position 0x03/0x04, mode 0x06, vcm frequency 0x07),
  but that driver does not know id 0xf2. MediaTek's GPL DW9800WAF.c
  initialises it with 0x02=0x01, 0x02=0x00, 0x02=0x02, 0x06=0x40,
  0x07=0x60, then writes the 10-bit position to 0x03/0x04. Not done yet.
- Photo latency: a 12 MP shot takes ~1 s from shutter to file. The sensor
  start costs ~0.6 s (1100 register writes at 400 kHz) and a photo starts
  it twice (to the still mode and back). Work in progress, untested:
  burst writes to the indirect data port 0x6f12 (~990 of the 1100) and
  skipping the init sequence while the sensor stays powered.
- Colour calibration (both cameras) is planned: photograph the same
  objects with the Jelly Star and a reference phone, then fit the colour
  matrices (and white balance) of imx219.yaml and s5kgm2.yaml to match.
- Photo latency result: with the 0x6f12 bursts and init skipped while
  powered, a mode switch to first frame takes ~290 ms (4000x3000) and
  ~170 ms (1984x1112), down from ~540 and ~450 ms; a cold start ~450 ms.
  Colour bars byte-identical to the per-register driver. Reverted anyway:
  in real use photos felt no faster (most of the delay is omacam) and the
  preview grew grey vertical stripes, most likely from registers one mode
  sets and the other doesn't once the init is skipped. The driver resets
  and writes the full init on every stream start again.

## GPS (2026-12-21)

- Kernel: gps_drv_stp + gps_pwr from the Zinwa GPL tree build after two fixes
  (vendor-drivers/0002). /dev/stpgps first failed with ENODEV: "WMT-CORE: ops for type(2)
  not found". wmt_func.h enables the GPS ops only with IS_ENABLED(CONFIG_MTK_COMBO_GPS), which
  the make variable doesn't define for C; KCFLAGS=-DCONFIG_MTK_COMBO_GPS_MODULE=1 fixes it.
  After that WMT powers GPS (VCN28 on) and drives the L1 LNA (GPIO25) high through the connsys
  gps_lna_state_oh pins.
- mnld (64-bit, Android 12) runs in a bionic chroot built from the phone's own super partition
  (tools/lpextract.py, tools/gnss/build-gnss-root.py, follows symlinks such as
  libmnl.so -> mt6789/libmnl.so). Without system properties it loops on "get chip id fail":
  propstub.so (LD_PRELOAD) serves persist.vendor.connsys.chipid=0x6789,
  vendor.connsys.adie.chipid=0x6631 and the other stock values from /etc/props.
- Instead of the hal2mnl socket protocol, jelly-gnss drives the stock gps.default.so through
  AOSP's legacy GPS HAL interface. MediaTek's callback table is 112 bytes (AOSP's 12 entries
  plus a gnss-name callback and one more), its GpsLocation 104 bytes; GpsInterface and the
  device struct keep AOSP's layout (found from the module's size check and its function tables;
  its .gnu_debugdata names the local functions).
- jelly-gnss has no NDK: it links against throwaway libc/libdl stubs and enters through bionic's
  __libc_init from a five-instruction _start.
- Result: chip hw_ver 8A00 detected, navigation runs, about 9 standard NMEA sentences a second on
  /run/jelly-gnss/nmea.sock; GeoClue connects to it on demand. Indoors no satellites (no GSV).
  EPO download fails (vendor server, no DNS in the chroot).
- First outdoor test: no satellites in 3 minutes. mnld logged
  "dlopen libcustom_nvram.so failed" and init_cfg C0/C1/initU/lastU = 0: no clock
  calibration, on a phone whose GPS shares the 26 MHz clock (coclock, coTMS). Added
  libcustom_nvram/libnvram to the root, nvdata mounted read-only, the stock fstab.mt6789
  and ro.boot.hardware/ro.boot.slot_suffix props (fs_mgr failed with "failed to read
  fstab" until the slot suffix was set). Now NVM_GetFileDesc opens APRDEB/GPS and the
  values are C0 0.362, C1 -0.268, initU -0.00085, lastU 1e-4 (floats). Outdoor retest
  pending. AGC (PMTKAGC 3-6) is no RF indicator: GPS signals sit below the noise floor.
- Dead end: making gps_emi's IOCTL_EMI_MEMORY_INIT succeed (stock gps node values) set
  the ADC capture address but left a thread stuck in gps_lna_pin_ctrl (GPS_open); reboot
  needed. Not needed for navigation; reverted.
- Second outdoor test, with the NVRAM calibration loaded: still nothing. jelly-gnss now logs
  the HAL's gnss_sv_status callback, and it reported "0 in view" for minutes under open
  sky, so the receiver hears no satellite at all (not just no fix). GPIO25 (L1 LNA) high,
  GPIO26 (L5 LNA) driven high too, VCN28 on, WMT_SOC.cfg as stock (co_clock_flag=1,
  wmt_gps_lna_enable=0): no change. STP traffic chip->AP 560-800 B/s while navigating.
  Next: compare against stock Android on this phone (does GPS work there at all, and its
  mnld/dmesg sequence).
- Autofocus works. The DW9800W only answers while the main sensor is
  powered (it shares the sensor rails), so the s5kgm2 driver runs it: a
  dummy i2c client at 0x0c, init 0x02=1, 0x02=0, 0x02=2, 0x06=0x40,
  0x07=0x60 at stream start, V4L2_CID_FOCUS_ABSOLUTE 0-1023 writes
  0x03/0x04, and the lens is walked back to 0 in steps of 64 before power
  off (no click). jellycam does contrast AF on top (coarse/fine sweep,
  tap to focus). A typical lock: position ~500 for a subject at ~20 cm.
- jellycam: own camera app in C (apps/jellycam), raw V4L2 into GLES
  shaders via dma-buf (R16 textures on Panfrost); the shutter is zero lag
  at full resolution. Panfrost only imports 64-byte aligned pitches, so
  jelly-cam now aligns bytesperline to 64 (front: 6592).

## Earpiece (2026-12-21)

- Route `Q25 Output Route` = Receiver drives the MT6366 handset driver (HSP/HSN) from DAC L,
  the same path stock uses (`audio_device.xml` receiver_output: `RCV Mux` = Voice Playback)
  and the same power-up as mainline `mt6358.c` `mt_rcv_event()`.
- Verified during direct ALSA playback (`aplay -D hw:0,0`, route checked mid-stream):
  `AUDDEC_ANA_CON6` (0x2414) = 0x009b (HS driver on, mux DAC L), `AUDDEC_ANA_CON0` (0x2408) =
  0x3009 (DAC L on), handset gain +8 dB (0x248e = 0), downlink SRC on, left channel not muted
  (`AFE_SGEN_CFG0` 0x0040).
- Nothing audible at the earpiece slot in two tests (3 s and 5 s tones). Everything checkable
  in software matches stock, so the earpiece is most likely not connected on this phone (it
  has a replacement screen; the earpiece may sit on that assembly). Test again on stock
  Android or another unit before more work.
- Using the earpiece as a second speaker (DAC L to HS, DAC R to the speaker amp, as stock's
  `dual_speaker_output`) is possible in software once an earpiece is known to work.

## Privacy light (2026-12-21)

- `jelly-privacy-led` (system service) lights the notification LED yellow while any app
  captures: a camera sensor (s5kgm2, imx219) is runtime-powered only while it streams, and
  an ALSA capture substream is RUNNING while the microphone records. Polled every 0.5 s.
- It sets the LED triggers to `none` while lit and gives them back to `pattern` (feedbackd)
  afterwards. Colour: red 170, green 255 (equal red and green reads orange on this LED, red 90
  read green).

## NFC (2026-12-21)

- Chip: TMS THN31 (TsingMicro) at i2c3 0x28. IRQ GPIO1 (EINT 1), VEN GPIO57, firmware
  download GPIO21. Stock driver `tms_thn31.ko` is MediaTek's copy of NXP's NFC driver; the
  chip speaks NCI 2.0 over I2C with NXP's framing (3-byte header, IRQ high while data waits).
- The bootloader leaves GPIO136/137 in mode 7: i2c3 timed out until the dts muxed them to
  SCL3/SDA3 (mode 1).
- Mainline `nxp-nci-i2c` binds it (dts node with enable/firmware gpios). Kernel patch 0010:
  the THN31 drives IRQ high while VEN is low, which the driver took as a hard fault in cold
  mode and never cleared, so every power-on after the first failed. With the patch, power
  cycles are clean and replies come in about 3 ms.
- Handshake verified: CORE_RESET rsp + ntf (NCI 2.0, manufacturer 0x73), CORE_INIT (2.0 form),
  vendor extension `2F 02 00` accepted.
- Not working yet: no tag detected. RF_DISCOVER is accepted (status 0), but:
  - under the kernel driver nothing arrives during a 15 s poll (card on the back);
  - from userspace (driver unbound, same commands) the chip raises IRQ right after discovery
    starts and then holds the I2C bus (every transfer times out until VEN is cycled), with or
    without the stock config, with or without metal nearby.
  Stock sends `TMS_CORE_CONF`, `TMS_CORE_CONF_EXTN` and twelve `TMS_RF_CONF_BLK`s (all accepted)
  from `libnfc-tms*.conf`; the NXP-style crystal clock parameter (A0 03) is rejected (0x09).
- Root cause of the bus hangs: the bootloader leaves a pull-up on GPIO1 (the IRQ pin). When the
  chip lets go of the pin (VEN off, or standby between polls once discovery runs) the line read
  high, so the reader treated it as "data waiting" and read a sleeping chip, which hangs I2C. The
  dts now sets a pull-down (pinconf shows it); with it, polling runs without errors or hangs.
  Tag detection with the pull-down is not tested yet (parked by user 2026-12-22).
- Stock HAL facts (from the phone's own nfc_nci.thn31.tms.so, read for interoperability): it
  reads chip parameter A0 11 (7 bytes, clock config) and writes byte 0 = TMS_SYS_CLK_FREQ_SEL,
  byte 1 bit 3 = clock source 2 (PLL), bit 0 = xtal type 2, byte 5 = clock request delay
  (default 10). Fresh chip reads `02 00 00 00 00 00 00`; stock wants `04 08 00 00 00 0a 00`.
  Not set by Linux yet; may be needed for RF to work. XO_NFC (PMIC extbuf3) forced on did not
  change the hang (that was the pull-up).
- Next: hold a tag with the pull-down kernel; if nothing, add the A0 11 clock config (and the
  stock RF config blocks) to the nxp-nci setup.

## USB host / OTG (2026-12-22)

- The USB-C port is now dual role. RT1711H (tcpm, i2c5 0x4e) decides the role from what is
  plugged in and drives the MUSB role switch through a connector port endpoint; the RT9471's OTG
  boost (`usb-otg-vbus`) supplies VBUS as a source. A PC still gets device mode (USB network).
- Probe ordering took three dts fixes: `post-init-providers` on the TCPC for its vbus-supply
  (a sibling on the same bus), the connector graph to `&usb2`, and an explicit
  `vbus-supply = <&mt6366_vio18_reg>` on `&i2c5`. The i2c-mt65xx driver asks for an optional
  "vbus" regulator and the regulator core also searches child nodes, so it found the TCPC's
  vbus-supply (the OTG boost on that same bus) and deferred forever, taking the charger, gauge
  and TCPC with it.
- Host mode then switched correctly (VBUS on, DEVCTL 0x19 = session, A-device) but nothing ever
  connected. Cause: POWER.SOFTCONN, the device-side D+ pull-up, stayed on from device mode, so
  the controller never saw a device's own pull-up. Patch 0011 clears it on the switch to host
  and keeps it off in host mode on runtime-PM context restore and in the gadget pullup work.
  A Logitech USB receiver enumerates at boot and on hotplug; mouse works in Hyprland.
- Video out: the MT6789 has no DisplayPort alt mode and is USB 2.0 only, so a hub's HDMI port
  cannot work. The only route would be DisplayLink (closed userspace), laggy over USB 2.0.
- Wi-Fi SSH: the Wi-Fi firmware drops broadcast ARP requests often enough that a PC could not
  find the phone until the phone sent something. `jelly-wifi-announce` sends a gratuitous ARP
  every 15 s; `tools/jssh.sh` falls back to `JELLY_WIFI_IP` when the USB link is down.
- Not tested yet: keyboard, hub, bus-powered devices that draw more current.
- Suspend: musb_suspend() cleared DEVCTL.SESSION and musb_resume() only restores it for host-only
  ports. After s2idle the PC could not enumerate the phone (error -71), power-cycled its port and
  gave up (the TCPC then saw VBUS off and the port stayed dead until a replug); a USB device in
  host mode was lost too. Patch 0012 sets MUSB_PRESERVE_SESSION (the controller stays powered
  in s2idle): the PC link survives suspend without even re-enumerating. A first attempt redid
  the role sequence from a dev_pm_ops .complete hook; its device-mode path rebooted the phone.
- Battery drain (2026-12-23): a locked phone went from 70% to 0 overnight because it never
  slept. Two switches were off: Omamobile's `omamobile-sleep` toggle (opt-in upstream) and our
  own setup script, which disabled suspend in systemd (`AllowSuspend=no`, sleep targets masked)
  from before s2idle was tested. jelly-omamobile-setup.sh now allows suspend with
  `SuspendState=freeze` (s2idle is all the firmware offers), unmasks sleep/suspend targets and
  turns the toggle on. omamobile-sleepd refuses sleep while an SSH session is open, by design.
- Boot loop once auto-sleep was on (each boot ~1 min: lock, screen off, sleep, reset). Cause:
  the bootloader leaves the TOPRGU watchdog running (31 s). Nobody opens /dev/watchdog, so the
  watchdog core pings it (WDOG_HW_RUNNING), but not during s2idle, and mtk_wdt_suspend() only
  stopped an opened watchdog: any sleep past the rest of the 31 s reset the phone (short
  rtcwake tests usually made it, which hid it). Patch 0013 stops and restarts it across
  suspend when it runs in hardware too; a 60 s `systemctl suspend` now resumes normally.
  The reset leaves nothing in pstore (console-ramoops only ever held an older boot).

## Sleep drain investigation (2026-12-24)
- Overnight 89% -> 0%: the phone did sleep (one 8 h s2idle), so the drain is inside s2idle.
  Measured with the coulomb counter over timed `rtcwake -m freeze` cycles: ~90-104 mA asleep,
  ~200 mA awake with the screen off (screen on ~235 mA).
- Not the cause (each within the counter's resolution): video decoder, GNSS/mnld, Bluetooth,
  privacy LED / Wi-Fi announce services, Wi-Fi power save, Wi-Fi + Bluetooth rfkill (in sleep).
- Awake, Wi-Fi + Bluetooth cost ~100 mA (207 -> 108 mA with `rfkill block all`).
- Vendor video decoder held its power domain (and so disp) on whenever the driver was bound:
  ~36 mA awake. Now taken per session only (mtk_vcodec_dec_pm.c); decode still verified
  (150/150 frames). In sleep genpd already switched it off.
- jelly_vcu registered its pm notifier with the pm_notifier() macro and never removed it: after
  rmmod + insmod, notifier_chain_register() oopsed with the pm chain lock held and every suspend
  hung in pm_notifier_call_chain_robust. Fixed (file-scope notifier, unregistered on remove).
- Do not read /sys/kernel/debug/regulator/regulator_summary: it deadlocks (summary holds the
  regulator list lock, rt9471's otg get_voltage goes through i2c5 whose vbus-supply needs the
  same lock), and the stuck tasks then hang shutdown until a 20 s power-key reset.
- The CPUs reach their deepest state for the whole sleep (one s2idle entry per cycle; timekeeping
  is suspended, so cpuidle times read ~0). Stock suspend is TF-A's SPM system suspend, entered
  through the stock tree's `s2idle` idle state (psci 0x1011f01, GPL driver
  drivers/misc/mediatek/lpm/modules/platform/suspend_v1 in the MT6789 vendor kernel). Patch 0014
  adds that state: s2idle now enters it (usage 1 per cycle, no rejections) and wakes on the RTC,
  but the draw is unchanged (~90-100 mA), so the SPM does not do the real suspend yet.
- Next: find why TF-A/SPM declines the system suspend (resource constraints, SPM wake status
  registers after resume, the spm irq init smc from lpm_init_spm_irq).
- jellycam background fix (2026-12-24): the app kept streaming when backgrounded or with the
  screen off (privacy LED stayed on). It now stops the camera when the toplevel is suspended
  (Hyprland 0.57 sends xdg_toplevel suspended for windows on other workspaces; GTK 4.24
  exposes GDK_TOPLEVEL_STATE_SUSPENDED) or when bl_power is non-zero (dpms gives no event,
  and the frame clock is unreliable), and restarts it when visible again. Recording keeps
  running and holds a logind sleep block inhibitor. Tested by the user: LED off on switch
  away and on power key, preview back on return. Recording-while-dark path not yet tested.

### Sleep drain: who blocks the spm (2026-12-24)

Read-only look at the spm registers (0x10006000; offsets and bit names from mediatek's gpl
kernel, lpm/modules/include/mt6789/spm_reg.h and modules/debug/mt6789/lpm_logger.c):

- The last spm sleep never reached the deepest state (debug flag bit "26M sleep" clear,
  26 MHz off time 0).
- Live resource requests (SRC_REQ_STA_0..4): **MD_0 asserts all five** (srcclkena, infra,
  apsrc, vrf18, ddren), MD_1 srcclkena, CONN srcclkena, UFS srcclkena/infra/vrf18, plus the
  normal awake ones (mcupm, sspm, spm sw).
- SPM_SRC_MASK = 0xfc12f41f: MD_0's five requests are honoured (bits 0-4 set), MD_1's masked,
  CONN srcclkena honoured.
- The md power domain is already off (genpd turned it off as unused) and
  INFRA_AO_MD_SRCCLKENA (0x10000f0c) is 0, yet the requests stay asserted.

Why: the bootloader starts the modem into its boot rom (MD_LK_BOOT_UP). The stock ccci driver
waits for "BROM PASS" at first boot and then always runs md_cd_power_off: md mtcmos off and the
tf-a call MTK_SIP_KERNEL_CCCI_CONTROL(MD_FLIGHT_MODE_SET, 1) (0xc2000505, 7, 1). We never make
that call, so the modem's requests (dram and 26 MHz included) keep the soc out of deep suspend.
This alone explains ~90-100 mA in s2idle.

The stock suspend driver also hands tf-a the spm interrupt at init
(MT_SPM_SMC_UID_SET_PENDING_IRQ_INIT = 0xda020005, act set, the "mediatek,sleep" irq, SPI 255).

Test module kernel/modules/jelly-spm (not installed yet): params flight=1 and spmirq=1 make the
two calls; it always logs the spm status after each resume (deep or not, 26 MHz off time, wake
reason, requests). Test plan once the phone is free: baseline, flight=1, flight=1 spmirq=1, each
a timed rtcwake freeze with the charge delta.

### Sleep drain: real blockers (2026-12-24, evening)
- The earlier "last sleep 0.004 s, wake SYSTIMER" readings were wrong: normal idle (mcusys-off) also
  runs the SPM and overwrites its status within milliseconds of resume. jelly-spm now reads the
  registers in its noirq resume step. Real result: the SPM sleeps the whole suspend (120.7 s, woken
  by the RTC EINT) but never turns the 26 MHz clock off ("NOT deep", 26M-off 0 s). Draw 113-119 mA.
- Flight-mode call (CCCI 0xc2000505, MD_FLIGHT_MODE_SET) returns 0 but changes nothing.
- The modem's requests are dropped with TF-A's suspend pwr_ctrl (spm_dbg SMC, uid
  SUSPEND_PWR_CTRL=2, ids 48-52 = reg_md_0_*_mask_b set to 0, `mdmask=1`). SPM_SRC_MASK then
  reads 0xfc12f400. Not enough on its own.
- TF-A's condition check (spm_dbg BLOCK_DETAIL, same calls as stock lpm_logger) names clock gates
  that are still on at suspend: uart1-3, spi1/3-7, msdc0, pwm, cpum, audio, audio26m, ssusb, spi0
  and MMSYS (disp_mutex0, dsc_wrap0, postmask0, dsi). No resource-request users hold anything.
- Root cause: the bootargs carry `clk_ignore_unused pd_ignore_unused` (inherited from the Q25
  tree). Every clock and domain the bootloader left on stays on forever. Gating the unused infra
  ones by hand (/dev/mem, set registers) removed them from the block list at runtime.
- Still blocking after that: spi0 and ssusb (held by drivers), audio/cpum, pwm2-4, and the disp
  domain, which stays on in suspend (14001000.mutex and 14013000.dsi have no runtime pm).
- Next: drop both flags from the bootargs (needs a flash), then fix the drivers that keep
  clocks or the disp domain on through suspend.

### Dropping clk_ignore_unused / pd_ignore_unused: the display (2026-12-24)

> Status: the display works without the two flags (patches 0015-0017), but the cameras still
> need a clock that only clk_ignore_unused keeps on. Until that is found, the bootargs in patch
> 0002 keep both flags, so sleep still does not reach the deep state.

- First try (#72, both flags removed): backlight on, no image, `flip_done timed out` every 10 s.
  The four `mm_smi_*` clocks were gated as unused: OVL reads the framebuffer through the display
  SMI (larb0 -> smi_common_disp), whose nodes were disabled, and without an IOMMU nothing tied
  OVL to them. The display had only worked on the bootloader's leftover clocks.
- #74: smi_common_disp enabled, plus a drm change: an optional `mediatek,smi` phandle on a ddp
  component adds a runtime-pm device link to it. Flip timeouts gone, screen still black.
- Cause of the black screen: the same thing the video decoder hit with larb4. A larb resets
  with the IOMMU bit set on every port. Without pd_ignore_unused the disp domain is switched off
  at boot (unused until the drm module loads), larb0 resets, and OVL's physical addresses go into
  an unconfigured IOMMU. The bootloader had cleared those bits, and pd_ignore_unused kept the
  domain from ever resetting. The earlier "enabling smi_common_disp gives rainbow noise" note
  (vdec work) was the clock half of the same problem.
- #76: larb0 enabled, ovl0/rdma0 `mediatek,smi = <&larb0>` (the larb links to the common SMI),
  and mtk-smi puts all ports in physical addressing after every power-up when no IOMMU bound the
  larb (mainline only programs ports from the IOMMU bind and would dereference a NULL mmu mask).
- Never read debugfs `clk/clk_summary` (or dri state) on these kernels: it reads registers of
  powered-off blocks, stalls the bus, and then sshd and reboot hang.
- #78 (larb0 fix) still black, with flip timeouts again: `irq 210/211: nobody cared, Disabling
  IRQ` (OVL, RDMA) at 45 s after exactly 100000 interrupts. The bootloader leaves OVL/RDMA
  interrupts enabled and pending (RDMA INT_ENABLE still read 0x1e). Mainline clears them in probe
  before request_irq, but without the block's clock: once unused clocks are gated those writes
  are dropped, the level irq stays asserted, every handler run returns IRQ_NONE (no vblank
  callback yet) and the kernel disables the line, so no vblank ever arrives. Fix: enable the clock
  around the clearing writes in mtk_disp_ovl/mtk_disp_rdma probe.
- The display modules load from the initramfs inside the boot image (kernel/initramfs-modules.txt),
  so a fixed mediatek-drm.ko needs a reflash; copying it to the rootfs does nothing.

### Wi-Fi: switching networks and WPA3 (2026-12-25)

- Drops and failed reconnects: the MediaTek driver brings up wlan0 and wlan1 in managed mode with
  the same MAC (plus p2p0 and ap0). iwd drove both, so two stations with one MAC joined the same
  access point and it kept deauthenticating one of them (reason 10003). Fix:
  `rootfs/etc/systemd/system/iwd.service.d/jelly-wlan0.conf` starts iwd with `-i wlan0`.
  After that: WPA3 network joined first try, no drops.
- "Wrong password" on a new network: two separate causes.
  1. A NetworkManager profile created by a failed attempt keeps failing: NM asks for its secret
     with REQUEST_NEW (flags 0x7), ignores the stored PSK and needs a secret agent that isn't
     there. Deleting the profile and adding it again works: NM then mirrors it into
     /var/lib/iwd/<ssid>.psk and iwd never asks. Not fixed in code yet.
  2. Some WPA2/WPA3 mixed routers (seen: an ISP router whose RSN element lists the group management
     cipher explicitly) fail WPA3. SAE itself succeeds (iwd does it through the driver's
     external-auth path), but the router rejects the association request that the driver
     builds itself: "Assoc Req was rejected ... Status Code = 1". The driver strips iwd's RSN
     element and writes its own (AKM SAE, MFPC, no PMKID: "Do not apply PMKID in RSNIE if auth
     type is SAE"). Other WPA3 routers accept it. Cause not found yet. iwd can't be told to use
     WPA2 instead: its SaeDisable quirk matches on driver name and sees this driver as "(null)".
- iwd's PMKSA cache hides SAE problems on known networks ("Skipping SAE by using PMKSA cache").
  Test WPA3 on a network the phone has never joined.
- Fix used (2026-12-25): NetworkManager now runs Wi-Fi through wpa_supplicant instead of iwd
  (tools/jelly-omamobile-setup.sh). wpa_supplicant follows the profile's key-mgmt, so a wpa-psk
  profile joins a mixed router as WPA2. That router connected in 6 s. NM keeps wlan1,
  p2p0 and ap0 unmanaged, so the duplicate-MAC problem stays solved without the iwd drop-in.
  WPA3 through this driver still has the association bug above; open item.
