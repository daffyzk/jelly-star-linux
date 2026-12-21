# Sensors

## Accelerometer and gyroscope (Senodia SH3001)

On stock Android the motion sensors belong to the SCP sensor hub. The
SH3001 hangs off the SCP's SPI (gpio 38-41 in mode 2, `SCP_SPI1`). The same
pins in mode 1 are the application processor's `spi2`, so Linux drives the
chip directly and the SCP is not needed.

- Kernel: `CONFIG_SPI_MT65XX=y`, `&spi2` with `imu@0` (`senodia,sh3001`,
  spi mode 3, 1 MHz) in the board devicetree, and our IIO driver
  `kernel/modules/jelly-imu/sh3001.c` (polled: accel +-2 g, gyro
  +-2000 dps, 125 Hz).
- Mounting: the chip sits turned 180 degrees in the screen plane; the
  devicetree's `mount-matrix` says so, and iio-sensor-proxy reads it.
- Calibration: the accelerometer has large zero offsets (0.8 g on x on the
  test phone) that stock keeps in its own calibration data. The driver
  subtracts per-axis offsets written to `in_accel_{x,y,z}_calibbias`;
  `rootfs/etc/udev/rules.d/71-jelly-imu.rules` runs
  `/usr/lib/jelly/jelly-imu-calib`, which loads them from
  `/var/lib/jelly/imu-accel-bias` ("x y z", raw counts). That file is per
  phone and is never committed.

### Calibrating a phone

Every phone has its own offsets, so do this once after installing (and
again if rotation picks the wrong direction):

- **Sensor calibration app** (`jelly-sensor-calibration`, in the app
  drawer). It shows six positions one at a time: upright, upside down, left
  edge down, right edge down, flat screen up, flat screen down. For each,
  tap Measure and hold the phone still. After a second it beeps once a
  second for three seconds, with a green frame round the screen, and gives
  a higher beep when done; a low double beep means the phone moved, so
  measure again. At the end it shows the offsets; Save writes them to
  `/var/lib/jelly/imu-accel-bias` and applies them at once. Auto-rotate is
  held while it runs. Closing without saving keeps the old offsets.
- **Terminal version** (`sudo jelly-imu-calibrate`): same six positions in
  any order, detected on its own when the phone is still. `--dry-run`
  measures without saving.

Both run each axis's offset as the mean of its readings pointing up and
down, and refuse a result where an axis never pointed clearly both ways.

Permissions: `71-jelly-imu.rules` gives the input group write access to
the `calibbias` files, and `usr/lib/tmpfiles.d/jelly-imu.conf` makes the
offsets file writable by that group, so the app runs as the normal user.

### Auto-rotate

`iio-sensor-proxy` (Arch package) provides `net.hadess.SensorProxy`, and
Omamobile's `omamobile-autorotate` user service (copied from
`packages/omamobile-sensors`, MIT) rotates Hyprland and the touchscreen.
The shell's rotation lock tile starts it. Omamobile's own sensor proxy in
that package is for the Pixel's AoC, which is why only the rotate script is
installed.

## Compass (Senodia ST480MS)

On the SCP's I2C (gpio 132/133 in mode 2); it answers at 0x0c with the
pins switched to GPIO. The AP's `i2c1` can use those pins (mode 1). No
driver yet.
