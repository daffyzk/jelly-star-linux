# Hardware video decoding

Working: H.264 up to 1920x1080, decoded by the SoC's video decoder through GStreamer
(`v4l2h264dec`). The output matches ffmpeg's software decode bit for bit. GStreamer's `playbin`
picks the hardware decoder on its own. The kernel driver also registers H.265, VP8, VP9,
MPEG-2, MPEG-4 and H.263, but those are untested.

The full bring-up story is at the end of [bringup-log.md](bringup-log.md).

## How it fits together

- The decoder hardware sits at `0x16000000`. Unlike MediaTek's Chromebook chips, MT6789 has no
  video co-processor: the stock firmware drives the decoder from an Android userspace daemon,
  `vpud` (`/vendor/bin/v3avpud.mt6789`, 32-bit), through the kernel driver `mtk-vcu`.
- `kernel/modules/jelly-vcodec` is MediaTek's GPL `mtk-vcu` + `mtk-vcodec` decoder from Xiaomi's
  MT6789 kernel release (`MiCode/Xiaomi_Kernel_OpenSource`, branch `emerald_r-u-oss`), ported to
  Linux 7.3: `jelly-vcu.ko` (`/dev/vcu`) and `jelly-vcodec-dec.ko` (`/dev/video0`, V4L2 m2m).
- There is no IOMMU driver, so the decoder runs on physical addresses. Its buffers come from the
  256 MB CMA pool (`kernel/jellystar.config`), below 4 GB.
- The daemon runs unmodified in a minimal Android root on the phone (`/opt/android-vpud`). It is
  built from **your own** firmware backup by `tools/vcodec/build-android-root.py`, and holds
  Unihertz, MediaTek and Google binaries: never publish it.
- `tools/vcodec/stubs/` holds our stand-in for the vendor library `libmtkperf_client_vendor.so`.
  The vendor one asks Android's power HAL for a CPU boost and blocks forever without it.
- `rootfs/usr/local/bin/jelly-vcodec-start` loads the modules and starts the daemon. The kernel
  matches the daemon by its process name, so it has to run as `v3avpud`. The script also gives
  the daemon a zero `chosen/atag,devinfo` (no feature fused off) inside its chroot only. Without
  it the daemon caps decoding at 720p.
- `tools/vcodec/logdw.py` stands in for Android's log daemon, so the daemon's own messages land
  in the journal (`journalctl -u jelly-logdw`).
- `jelly-logdw.service` and `jelly-vcodec.service` start both at boot. They skip themselves
  until `/opt/android-vpud/vendor/bin/v3avpud.mt6789` exists.

## Setting it up

On the laptop. `<extracted>` is a folder holding images from your own backup: `vendor_a.img`,
`system_a.img` and the runtime and VNDK apex images. The paths it expects are at the top of
the script.

```sh
tools/vcodec/build-android-root.py <extracted> <extracted>/android-root \
	/bin/mt6789/v3avpud.mt6789 /bin/vpud lib:<libraries the daemon dlopens>
tools/vcodec/build-stubs.sh        # out/vcodec-stubs, needs clang and ld.lld
cp out/vcodec-stubs/*.so <extracted>/android-root/vendor/lib/
```

Copy `<extracted>/android-root` to `/opt/android-vpud` on the phone, then
`systemctl start jelly-logdw jelly-vcodec` (or reboot).

## Using it

The decoder outputs MediaTek's tiled `MM21` format, which GStreamer calls `NV12_16L32S`.
`videoconvert` detiles it on the CPU. With 4 threads that runs at about 58 fps for 1080p:

```sh
gst-launch-1.0 filesrc location=clip.h264 ! h264parse ! v4l2h264dec ! \
	videoconvert n-threads=4 ! waylandsink
gst-launch-1.0 playbin uri=file:///path/to/clip.mp4
```

Players built on ffmpeg (mpv's `v4l2m2m` hwdec, for example) do not know `MM21` and will not use it.

## Not done

- The MDP (MediaTek's hardware scaler and colour converter), which would replace the CPU
  detile.
- The video encoder.
- H.265, VP8, VP9 and the other registered codecs have not been tested.
