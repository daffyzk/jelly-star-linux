/* SPDX-License-Identifier: GPL-2.0 */
/* vendor bandwidth-request names on the mainline interconnect api */
#ifndef JVC_MTK_INTERCONNECT_H
#define JVC_MTK_INTERCONNECT_H
#include <linux/interconnect.h>
#define of_mtk_icc_get(dev, name)		of_icc_get(dev, name)
#define mtk_icc_set_bw(path, avg, peak)		icc_set_bw(path, avg, peak)
#define MBps_to_icc(x)				((x) * 1000)
#endif
#define mtk_icc_set_bw_not_update(path, avg, peak)	icc_set_bw(path, avg, peak)
