/* SPDX-License-Identifier: GPL-2.0 */
/* secure (svp) gce paths are not supported: these stubs keep that code compiling */
#ifndef JVC_CMDQ_SEC_H
#define JVC_CMDQ_SEC_H

#include <linux/errno.h>
#include <linux/soc/mediatek/mtk-cmdq-ext.h>

enum {
	CMDQ_SEC_VENC_BSDMA, CMDQ_SEC_VENC_CUR_LUMA, CMDQ_SEC_VENC_CUR_CHROMA,
	CMDQ_SEC_VENC_REF_LUMA, CMDQ_SEC_VENC_REF_CHROMA, CMDQ_SEC_VENC_REC,
	CMDQ_SEC_VENC_SUB_R_LUMA, CMDQ_SEC_VENC_SUB_W_LUMA, CMDQ_SEC_VENC_SV_COMV,
	CMDQ_SEC_VENC_RD_COMV, CMDQ_SEC_VENC_NBM_WDMA, CMDQ_SEC_VENC_NBM_WDMA_LITE,
	CMDQ_SEC_VENC_FCS_NBM_WDMA, CMDQ_SEC_VDEC,
};

enum { CMDQ_IWC_H_2_PA, CMDQ_IWC_H_2_MVA, CMDQ_IWC_NMVA_2_MVA, CMDQ_IWC_PH_2_MVA };
enum { CMDQ_SEC_KERNEL_CONFIG_GENERAL, CMDQ_METAEX_VENC };

static inline s32 cmdq_sec_pkt_set_data(struct cmdq_pkt *pkt, u64 dapc, u64 port, int scen,
					int meta) { return -ENODEV; }
#define cmdq_sec_pkt_set_mtee(pkt, ...)	(-ENODEV)
#define SEC_ID_WFD	0
static inline s32 cmdq_sec_pkt_set_secid(struct cmdq_pkt *pkt, s32 id) { return -ENODEV; }
static inline s32 cmdq_sec_pkt_write_reg(struct cmdq_pkt *pkt, u32 addr, u64 base, int type,
					 u32 offset, u32 size, u32 port) { return -ENODEV; }
static inline void cmdq_sec_mbox_enable(struct mbox_chan *chan) { }
static inline void cmdq_sec_mbox_disable(struct mbox_chan *chan) { }
static inline void cmdq_sec_mbox_switch_normal(struct cmdq_client *cl, bool mtee) { }

#endif
