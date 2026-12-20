/* SPDX-License-Identifier: GPL-2.0 */
/*
 * the subset of mediatek's vendor gce ("cmdq-ext") api that mtk-vcu uses, implemented on top
 * of mainline's mtk-cmdq helper and mailbox in jvc_cmdq.c
 */
#ifndef JVC_CMDQ_H
#define JVC_CMDQ_H

#include <linux/device.h>
#include <linux/mailbox_client.h>
#include <linux/types.h>

#define JVC_SPR_IDX0		0
#define JVC_SPR_IDX1		1
#define JVC_SPR_IDX2		2
#define JVC_SPR_IDX3		3
#define JVC_SUBSYS_NO_SUPPORT	99
#define JVC_EVENT_MAX		0x3ff
#define JVC_BUF_ALLOC_SIZE	PAGE_SIZE

struct jvc_cmdq_base {
	int unused;
};

struct jvc_cmdq_cb_data {
	int err;
	void *data;
};

typedef void (*jvc_cmdq_cb)(struct jvc_cmdq_cb_data data);

struct jvc_cmdq_client {
	struct mbox_client client;
	struct mbox_chan *chan;
	void *impl;
};

struct jvc_cmdq_err_cb {
	jvc_cmdq_cb cb;
	void *data;
};

struct jvc_cmdq_pkt {
	struct jvc_cmdq_err_cb err_cb;
	void *impl;
};

struct jvc_cmdq_base *jvc_register_device(struct device *dev);
struct jvc_cmdq_client *jvc_mbox_create(struct device *dev, int index);
void jvc_mbox_destroy(struct jvc_cmdq_client *cl);
s32 jvc_dev_get_event(struct device *dev, const char *name);
void *jvc_mbox_buf_alloc(struct jvc_cmdq_client *cl, dma_addr_t *pa);
void jvc_mbox_buf_free(struct jvc_cmdq_client *cl, void *va, dma_addr_t pa);

struct jvc_cmdq_pkt *jvc_pkt_create(struct jvc_cmdq_client *cl);
void jvc_pkt_destroy(struct jvc_cmdq_pkt *pkt);
s32 jvc_pkt_flush_threaded(struct jvc_cmdq_pkt *pkt, jvc_cmdq_cb cb, void *data);

s32 jvc_pkt_read_addr(struct jvc_cmdq_pkt *pkt, dma_addr_t addr, u16 dst_reg_idx);
s32 jvc_pkt_write(struct jvc_cmdq_pkt *pkt, struct jvc_cmdq_base *base, dma_addr_t addr,
		  u32 value, u32 mask);
s32 jvc_pkt_poll_addr(struct jvc_cmdq_pkt *pkt, u32 value, u32 addr, u32 mask, u8 reg_gpr);
s32 jvc_pkt_poll_timeout(struct jvc_cmdq_pkt *pkt, u32 value, u8 subsys, phys_addr_t addr,
			 u32 mask, u16 count, u16 reg_gpr);
s32 jvc_pkt_mem_move(struct jvc_cmdq_pkt *pkt, struct jvc_cmdq_base *base, dma_addr_t src,
		     dma_addr_t dst, u16 swap_reg_idx);
int jvc_pkt_wfe(struct jvc_cmdq_pkt *pkt, u16 event);
s32 jvc_pkt_set_event(struct jvc_cmdq_pkt *pkt, u16 event);

#endif
