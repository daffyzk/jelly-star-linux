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
  drawer), "Motion sensor" on its start screen. It shows six positions one at a time: upright, upside down, left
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

On stock the compass also belongs to the SCP: it sits on the SCP's I2C
(gpio 132/133 in mode 2, `SCP_SCL0`/`SCP_SDA0`) at address 0x0c. In mode 1
the same pins are the AP's `i2c1`, which the board devicetree enables with
a `senodia,st480ms` node.

There is no public datasheet. What our driver
(`kernel/modules/jelly-imu/st480ms.c`) relies on was measured on the phone,
with hints from the stock SCP firmware (which register it writes when):

- writing 0x01 to register 0x10 starts one measurement;
- eight bytes from register 0x00 hold a status byte (bit 0 set once the
  measurement is in), then x, y and z as signed little-endian 16-bit;
- 0.15 uT per count (the factor the stock firmware applies);
- stock writes 0x00 to register 0x31 when it probes the chip; the driver
  does the same.

It is an IIO device (`st480ms`) with raw x, y, z and a scale of 0.0015
gauss per count. Readings include a large fixed offset from the phone's own
magnets (around 200 uT on the test phone, against Earth's 25-65 uT).

### Calibrating the compass

"Compass" in the sensor calibration app removes that offset (hard iron).
Tap Start and wave the phone in a figure of eight, turning it every way,
away from metal. It beeps once a second with the green frame on and
measures for at least ten seconds. The local field is estimated from the
best-covered axis (an axis turned from along the field to against it swings
twice the field), and it passes once every axis has swung through 80% of
that; three bars show how far each is, turning green at 80% and white at 100%. Then it gives the higher beep and
shows the offsets and the field strength it saw (Earth's is 25-65 uT; far
outside that means something magnetic was near). The offsets are the
centre of a sphere fitted to all the samples, which works with partial
coverage. Save writes `/var/lib/jelly/compass-bias`
("x y z", raw counts) and applies it; the driver subtracts it through
`in_magn_{x,y,z}_calibbias`, and `71-jelly-imu.rules` loads it at boot
(`jelly-imu-calib <dev> magn`).

## Sensor test

The calibration app's "Sensor test" section checks the results:

- **IR blaster**: sends about three seconds of 38 kHz bursts; watch the top
  edge through another phone's camera (front cameras see IR best).
  `71-jelly-ir.rules` lets the input group use `/dev/lirc0`.
- **Rotation**: what iio-sensor-proxy reports (what auto-rotate follows),
  shown in all four corners, with the accelerometer's live values.
- **Compass**: a needle and heading, tilt compensated with the
  accelerometer (Android's getRotationMatrix method), and the field
  strength. The compass axes are mapped onto the accelerometer's by
  `MAGN_TO_ACCEL` in the app.

Still to do: a mount matrix for the compass in the devicetree, and a heading
for other apps (iio-sensor-proxy has no polled compass support).
