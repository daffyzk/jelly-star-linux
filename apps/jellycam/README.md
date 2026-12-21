# jellycam

Camera app for the Jelly Star, in C. It reads raw Bayer frames straight from the `jelly-cam`
V4L2 driver (no libcamera, no PipeWire), hands them to the GPU without copies (dma-buf imported
as an `R16` texture on Panfrost) and does all image processing in GLES 3 shaders. The sensor stays
in one full-resolution mode, so the shutter saves the frame already on screen: no mode switch, no
wait.

- Main camera: S5KGM2, 4000x3000 at about 29 fps, 12 MP photos.
- Front camera: IMX219, 3280x2464 at 15 fps, 8 MP photos, mirrored preview.
- Shutter: the white button, either volume key (one photo per press), or space. To get the
  volume keys, jellycam asks the compositor to hold back its shortcuts while it has focus, and
  passes the power key on to Omamobile's key handler (`omamobile-keys`) the way Hyprland would:
  lock, system menu on a long press, and power + volume down for a screenshot keep working.
- Processing: black level, white balance (grey world), colour matrix (libcamera's Raspberry Pi
  IMX219 tuning at 4650 K), sRGB curve, highlight roll-off. The preview takes a per-channel median of five sensor cells per screen pixel, which removes hot
  pixels and colour speckle. Photos get a hot pixel filter
  and a Malvar-He-Cutler demosaic. Automatic exposure uses exposure time first, then analogue
  gain, then up to 4x digital gain in the shader.
- Autofocus (main camera): contrast detection. The lens sweeps in steps of 64 over 0-1023, then
  in steps of 16 around the best one, while a GPU pass measures sharpness (gradient energy over
  brightness) in the focus region; about 1-1.5 s. Runs once at start, on a tap on the preview
  (focus on that spot) and when sharpness stays well below the locked value. Exposure holds
  still during a sweep. The marker is white while searching, green when sharp, yellow when there
  is nothing to focus on. The lens driver lives in `kernel/modules/jelly-cam/s5kgm2.c`
  (`focus_absolute` on the sensor subdev).
- Photos go to `~/Pictures/Camera`, JPEG quality 92, written in a worker thread.
- `JELLYCAM_DEBUG=1` shows frame rate, exposure, gain and white balance; `JELLYCAM_FRONT=1`
  starts on the front camera, `JELLYCAM_KEYLOG=1` logs hardware keys and what is passed on.

Build on the phone: `meson setup build && ninja -C build`. Needs gtk4, libepoxy, libjpeg-turbo
and libdrm headers.

## Known issues

- Low light is noisy: no noise reduction.
- Colours are not calibrated (see the calibration plan in docs/bringup-log.md).
