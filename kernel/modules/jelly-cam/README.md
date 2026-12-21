# jelly-cam

Camera receiver (seninf) and raw frame writer (camsv) driver for the MT6789,
being brought up. Notes in docs/bringup-log.md ("Camera").

`mtk/` holds MediaTek's register description headers for the "CSI PHY 2.0"
seninf (GPL-2.0, from MediaTek's ISP 7.1 camsys driver as published in
Xiaomi's daumier-s-oss kernel). The MT6789's seninf matches that layout: one
0x1000 page per interface, top control at +0x000, interface control +0x200,
cam mux +0x400 (page 0), test model +0x600, CSI-2 +0xa00, mux +0xd00, and the
analog PHY at 0x11c80000. The camsv registers are worked out in jelly_cam.c.
