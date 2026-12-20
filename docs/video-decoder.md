# Hardware video decoding (work in progress)

Not working yet: no frame has been decoded. The details are at the end of
[bringup-log.md](bringup-log.md).

## How it fits together

- The decoder hardware sits at `0x16000000`. Unlike MediaTek's Chromebook chips, MT6789 has no
  video co-processor: the stock firmware drives the decoder from an Android userspace daemon,
  `vpud` (`/vendor/bin/v3avpud.mt6789`, 32-bit), through the kernel driver `mtk-vcu`.
- `kernel/modules/jelly-vcodec` is MediaTek's GPL `mtk-vcu` + `mtk-vcodec` decoder from Xiaomi's
  MT6789 kernel release (`MiCode/Xiaomi_Kernel_OpenSource`, branch `emerald_r-u-oss`), ported to
  Linux 7.3: `jelly-vcu.ko` (`/dev/vcu`) and `jelly-vcodec-dec.ko` (`/dev/video0`, V4L2 m2m).
- The daemon runs unmodified in a minimal Android root on the phone (`/opt/android-vpud`). It is
  built from **your own** firmware backup by `tools/vcodec/build-android-root.py`, and holds
  Unihertz, MediaTek and Google binaries: never publish it.
- `rootfs/usr/local/bin/jelly-vcodec-start` loads the modules and starts the daemon. The kernel
  matches the daemon by its process name, so it has to run as `v3avpud`.
- `tools/vcodec/logdw.py` stands in for Android's log daemon, so the daemon's own messages can be
  read.

## Next steps

1. Boot a kernel with the CMA pool (`CONFIG_CMA`, in `kernel/jellystar.config`): the daemon's
   working buffers must be physically contiguous, because there is no IOMMU driver.
2. Decode a test H.264 stream with GStreamer (`v4l2h264dec`).
3. The decoder outputs MediaTek's tiled `MM21` format: add a detiling step for display.
4. Start the daemon at boot.
