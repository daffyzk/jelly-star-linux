/* SPDX-License-Identifier: GPL-2.0 */
/* this soc runs the video firmware as the vpud daemon (vcu), never on a vcp co-processor */
#ifndef JVC_VCP_HELPER_H
#define JVC_VCP_HELPER_H
#include <linux/device.h>
#include <linux/types.h>
enum vcp_reserve_mem_id_t {
	VDEC_MEM_ID, VENC_MEM_ID, VDEC_SET_PROP_MEM_ID, VENC_SET_PROP_MEM_ID, VDEC_VCP_LOG_INFO_ID,
	VENC_VCP_LOG_INFO_ID, NUMS_MEM_ID
};
enum { VCP_A_ID };
enum {
	VCP_IOMMU_256MB1, VCP_IOMMU_WORK_256MB2, VCP_IOMMU_VDEC_512MB1, VCP_IOMMU_VENC_512MB2,
	VCP_IOMMU_UBE_LAT, VCP_IOMMU_UBE_CORE,
};
enum { VCP_EVENT_READY, VCP_EVENT_STOP, VCP_EVENT_SUSPEND, VCP_EVENT_RESUME };
#define VCP_SYNC_TIMEOUT_MS	50
#define VCP_PACK_IOVA(addr)	((u32)((addr) | (((u64)(addr) >> 32) & 0xf)))
static inline struct device *vcp_get_io_device(int id) { return NULL; }
static inline phys_addr_t vcp_get_reserve_mem_phys(enum vcp_reserve_mem_id_t id) { return 0; }
static inline phys_addr_t vcp_get_reserve_mem_virt(enum vcp_reserve_mem_id_t id) { return 0; }
static inline phys_addr_t vcp_get_reserve_mem_size(enum vcp_reserve_mem_id_t id) { return 0; }
#endif
