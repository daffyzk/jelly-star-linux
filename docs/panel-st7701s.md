# Panel: Sitronix ST7701S, module "Z30043" (Zhunyi), 480x854 video mode

Source: `extracted/vendor_boot_a/ramdisk/lib/modules/panel-ST7701S_Z30043.ko`
(`description: zhunyi st7701 VDO LCD Panel Driver`, `compatible = "zhunyi,st7701,vdo"`).
Data from `tools/elf-syms.py`, order and delays from `llvm-objdump -dr`
(`extracted/panel-st7701s.dis`, function `lcm_prepare`).

## Mode (`default_mode`, struct drm_display_mode)
| Field | Value |
| :--- | :--- |
| clock | 28000 kHz |
| hdisplay / hsync_start / hsync_end / htotal | 480 / 496 / 506 / 522 (HFP 16, HSA 10, HBP 16) |
| vdisplay / vsync_start / vsync_end / vtotal | 854 / 872 / 874 / 894 (VFP 18, VSA 2, VBP 20) |
| refresh | 28 000 000 / (522 * 894) = 60.0 Hz |

## DSI link (lcm_probe stores into struct mipi_dsi_device, 5.10 layout)
- `lanes = 1` (offset 0x3a0)
- `format = MIPI_DSI_FMT_RGB888` (0x3a4 = 0)
- `mode_flags = 0xe01` = VIDEO | (5.10) EOT_PACKET, i.e. mainline `MIPI_DSI_MODE_NO_EOT_PACKET`
  | CLOCK_NON_CONTINUOUS | LPM. Non-burst, no sync pulses.
- `ext_params` begins with pll/data-rate value 0x15c = 348 (MHz), so about 696 Mbps on the single lane,
  enough for 28 MHz * 24 bpp = 672 Mbps. Consistent with 1 lane. Confirm on hardware.

## Power-on sequence (lcm_prepare)
1. `agold_gpio_set(45, 1)` (GPIO 45: likely LCD bias / VCI enable, confirm in pinmux)
2. `agold_gpio_set(151, 1)` (GPIO 151 = `pm-enable-gpios` in the overlay)
3. reset (GPIO 85, `reset-gpios`): 0, msleep 15, 1, msleep 10, 0, msleep 10, 1, msleep 120
4. command list below
5. backlight: `lcm_setbacklight_cmdq` exists; the backlight is not a DCS command, it comes
   from `mtk_leds` (disp PWM or the RT4831/bias chip). To identify.

## Init sequence (in call order; dcs = mipi_dsi_dcs_write_buffer, gen = mipi_dsi_generic_write)
```
dcs 11                      ; sleep out
msleep 120
dcs 36 10                   ; MADCTL
gen ff 77 01 00 00 10       ; bank 0 (command2 BK0)
gen c0 e9 03                ; LNESET
gen c1 0e 0c                ; PORCTRL
gen c2 07 06                ; INVSET
gen c7 00
gen cc 30
gen b0 00 16 1e 0f 13 07 0c 09 09 26 04 11 0f 27 2d 13   ; PVGAMCTRL
gen b1 00 16 1e 0f 13 07 0c 09 09 26 04 11 0f 27 2d 13   ; NVGAMCTRL
gen ff 77 01 00 00 11       ; bank 1
gen b0 7d                   ; VRHS
gen b1 26                   ; VCOM
gen b2 81                   ; VGHSS
gen b3 80                   ; TESTCMD
gen b5 49                   ; VGLS
gen b7 87                   ; PWCTLR1
gen b8 33                   ; PWCTLR2
gen ba 00
gen bb 00
gen bc 00
gen c1 78                   ; SPD1
gen c2 78                   ; SPD2
gen d0 88                   ; MIPISET1
msleep 10
gen e0 00 00 02
gen e1 03 a0 05 a0 02 a0 04 a0 00 22 22
gen e2 00 00 00 00 00 00 00 00 00 00 00 00 00
gen e3 00 00 33 33
gen e4 44 44
gen e5 06 6a a0 a0 08 6c a0 a0 0a 6e a0 a0 0c 70 a0 a0
gen e6 00 00 33 33
gen e7 44 44
gen e8 05 69 a0 a0 07 6b a0 a0 09 6d a0 a0 0b 6f a0 a0
gen eb 00 02 e4 e4 11 00 00
gen ed ab ff 54 76 01 ff ff ff ff ff ff 10 67 45 ff ba
gen ff 10 0d 04 08 3f 1f    ; odd: 0xff with non-bank payload, copied as-is from the vendor driver
gen ff 77 01 00 00 13       ; bank 3
gen e5 e4
gen ef 08
gen ff 77 01 00 00 00       ; back to bank 0 / command1
dcs 29                      ; display on
msleep 20
```
The `msleep 10` placement is inferred from the call trace (between the `d0` write and
the `e0` write). Recheck against the disassembly if the panel misbehaves.

## Power-off (lcm_unprepare)
`dcs 28` (display off), `dcs 10` (sleep in), then reset/GPIO teardown.

## Mainline mapping
`drivers/gpu/drm/panel/panel-sitronix-st7701.c` already supports several ST7701(S)
panels through a per-panel `st7701_panel_desc` (mode, lanes, format, gamma, GIP init callback).
Add a `zhunyi,z30043` desc: mode above, `lanes = 1`, RGB888, flags as above, and a
`gip_sequence` callback holding the E0..EF writes. The generic BK0/BK1 parts of the
driver may already emit some of these registers from desc fields. Map them field by field
rather than writing raw sequences where the driver has a typed field.
