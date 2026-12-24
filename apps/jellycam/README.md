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
- Photos go to `~/Pictures/Camera`, written in a worker thread.
- Video: PHOTO / VIDEO under the shutter. H.264 (libx264) with AAC sound from the default
  PulseAudio/PipeWire source, MP4 in `~/Videos/Camera`. The sensor runs a video mode at the
  chosen frame rate; the GPU renders each frame as NV12 straight into a udmabuf (cached
  system memory), read one frame behind, so recording costs about 3 ms a frame. Without
  `/dev/udmabuf` it falls back to `glReadPixels` (about 15 fps). Timestamps come from the
  capture time of each frame; sound is aligned to the first frame.
- Every camera frame is processed as it is dequeued (exposure, white balance, focus, video),
  not on the display's refresh: the preview only draws the newest one. So video keeps every
  frame (measured 59.4 fps at 720p60, 28-30 at 1080p30) and keeps recording with the screen
  off. A fence per camera buffer holds it back from the driver until the GPU has read it.
- The camera is let go while nobody can see the preview: on another workspace (the
  compositor marks the window suspended) or with the panel off (`bl_power`, polled each
  second). The sensor, the capture block and the privacy LED go off and the phone can sleep;
  the preview comes back when the window is shown again. A recording keeps going instead,
  holding a logind sleep inhibitor until the file is written out.
- Settings (gear, top right), kept in `~/.config/jellycam/settings.ini` (commented, editable):
  - photo: aspect 4:3 / 16:9 / 1:1, full or half resolution, JPEG quality;
  - exposure: white balance (auto or presets), ISO, shutter speed, EV; for photo and video;
  - video: 1080p or 720p, 24 / 30 / 60 fps (60 records 720p), 16:9 or 4:3, quality, sound on
    or off, sound in the MP4 or in a separate `.m4a` next to it.
  The last camera and mode are remembered too.
- `JELLYCAM_DEBUG=1` shows frame rate, exposure, gain and white balance; `JELLYCAM_FRONT=1`
  starts on the front camera, `JELLYCAM_KEYLOG=1` logs hardware keys and what is passed on.
  `kill -USR1 <pid>` presses the shutter (scripted tests).

Build on the phone: `meson setup build && ninja -C build`. Needs gtk4, libepoxy, libjpeg-turbo,
libdrm, ffmpeg (libavcodec with libx264) and libpulse headers.

## Known issues

- Low light is noisy: no noise reduction.
- Colours are not calibrated (see the calibration plan in docs/bringup-log.md).
