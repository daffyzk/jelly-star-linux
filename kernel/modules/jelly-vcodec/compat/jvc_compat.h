/* SPDX-License-Identifier: GPL-2.0 */
/* forced include for the vcodec port: 5.10 vendor code on a 7.3 kernel */
#ifndef JVC_COMPAT_H
#define JVC_COMPAT_H
#include <linux/pm_runtime.h>
#include <linux/string.h>
#include <linux/vmalloc.h>
#include "vcp_helper.h"

#define strlcpy		strscpy
/* strncpy is gone from the kernel; the vendor code only copies names into fixed arrays */
#define strncpy(d, s, n)	({ strscpy_pad(d, s, n); (d); })

/* no secure video path */
static inline int is_disable_map_sec(void) { return 0; }

/* mainline dropped mtk_smi_larb_get/put: larbs are runtime-pm devices now */
/* larb4 has no driver bound on this board (smi common is off): then its clock is ours */
static inline int mtk_smi_larb_get(struct device *larbdev)
{
	return (larbdev && larbdev->driver) ? pm_runtime_resume_and_get(larbdev) : 0;
}

static inline void mtk_smi_larb_put(struct device *larbdev)
{
	if (larbdev && larbdev->driver)
		pm_runtime_put_sync(larbdev);
}
#endif
