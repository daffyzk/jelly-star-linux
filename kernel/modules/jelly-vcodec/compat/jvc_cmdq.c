// SPDX-License-Identifier: GPL-2.0
/*
 * vendor-style gce packet api (as used by mtk-vcu) on top of mainline mtk-cmdq.
 * packets are built with the mainline helpers, finalized with eoc + jump and sent through the
 * mailbox; completion is delivered from a workqueue because the vendor callbacks may sleep.
 */
#include <linux/dma-mapping.h>
#include <linux/mailbox_controller.h>
#include <linux/mailbox/mtk-cmdq-mailbox.h>
#include <linux/of.h>
#include <linux/slab.h>
#include <linux/soc/mediatek/mtk-cmdq.h>
#include <linux/workqueue.h>

#include "jvc_cmdq.h"

/* 2048 vcu commands, each at most 3 gce instructions, plus eoc and jump */
#define JVC_PKT_SIZE	(2048 * 3 * CMDQ_INST_SIZE + 4 * CMDQ_INST_SIZE)

struct jvc_client_impl {
	struct cmdq_client *mc;
	u8 shift_pa;
};

struct jvc_pkt_impl {
	struct cmdq_pkt pkt;
	struct jvc_cmdq_client *cl;
	struct jvc_cmdq_pkt *outer;
	jvc_cmdq_cb cb;
	void *cb_data;
	int sta;
	struct work_struct work;
};

static struct cmdq_pkt *mpkt(struct jvc_cmdq_pkt *pkt)
{
	return &((struct jvc_pkt_impl *)pkt->impl)->pkt;
}

static void jvc_done_work(struct work_struct *w)
{
	struct jvc_pkt_impl *pi = container_of(w, struct jvc_pkt_impl, work);
	struct jvc_cmdq_cb_data d = { .err = pi->sta, .data = pi->cb_data };

	if (pi->sta < 0 && pi->outer->err_cb.cb) {
		struct jvc_cmdq_cb_data e = { .err = pi->sta, .data = pi->outer->err_cb.data };

		pi->outer->err_cb.cb(e);
	}
	if (pi->cb)
		pi->cb(d);
}

static void jvc_rx(struct mbox_client *c, void *mssg)
{
	struct cmdq_cb_data *data = mssg;
	struct jvc_pkt_impl *pi;

	if (!data || !data->pkt)
		return;
	pi = container_of(data->pkt, struct jvc_pkt_impl, pkt);
	pi->sta = data->sta;
	queue_work(system_unbound_wq, &pi->work);
}

struct jvc_cmdq_base *jvc_register_device(struct device *dev)
{
	return devm_kzalloc(dev, sizeof(struct jvc_cmdq_base), GFP_KERNEL);
}
EXPORT_SYMBOL_GPL(jvc_register_device);

struct jvc_cmdq_client *jvc_mbox_create(struct device *dev, int index)
{
	struct jvc_cmdq_client *cl;
	struct jvc_client_impl *ci;
	struct cmdq_client *mc;

	mc = cmdq_mbox_create(dev, index);
	if (IS_ERR(mc))
		return ERR_CAST(mc);
	cl = kzalloc(sizeof(*cl), GFP_KERNEL);
	ci = kzalloc(sizeof(*ci), GFP_KERNEL);
	if (!cl || !ci) {
		kfree(cl);
		kfree(ci);
		cmdq_mbox_destroy(mc);
		return ERR_PTR(-ENOMEM);
	}
	mc->client.rx_callback = jvc_rx;
	ci->mc = mc;
	ci->shift_pa = cmdq_get_shift_pa(mc->chan);
	cl->chan = mc->chan;
	cl->client.dev = dev;
	cl->impl = ci;
	return cl;
}
EXPORT_SYMBOL_GPL(jvc_mbox_create);

void jvc_mbox_destroy(struct jvc_cmdq_client *cl)
{
	struct jvc_client_impl *ci;

	if (IS_ERR_OR_NULL(cl))
		return;
	ci = cl->impl;
	cmdq_mbox_destroy(ci->mc);
	kfree(ci);
	kfree(cl);
}
EXPORT_SYMBOL_GPL(jvc_mbox_destroy);

s32 jvc_dev_get_event(struct device *dev, const char *name)
{
	struct of_phandle_args spec = { 0 };
	int index;

	index = of_property_match_string(dev->of_node, "gce-event-names", name);
	if (index < 0)
		return index;
	/* mainline gce nodes have no #gce-event-cells: entries are <&gce id> */
	if (of_parse_phandle_with_fixed_args(dev->of_node, "gce-events", 1, index, &spec))
		return -ENODEV;
	of_node_put(spec.np);
	return spec.args[0];
}
EXPORT_SYMBOL_GPL(jvc_dev_get_event);

static struct device *mbox_dev(struct jvc_cmdq_client *cl)
{
	return cl->chan->mbox->dev;
}

void *jvc_mbox_buf_alloc(struct jvc_cmdq_client *cl, dma_addr_t *pa)
{
	return dma_alloc_coherent(mbox_dev(cl), JVC_BUF_ALLOC_SIZE, pa, GFP_KERNEL);
}
EXPORT_SYMBOL_GPL(jvc_mbox_buf_alloc);

void jvc_mbox_buf_free(struct jvc_cmdq_client *cl, void *va, dma_addr_t pa)
{
	dma_free_coherent(mbox_dev(cl), JVC_BUF_ALLOC_SIZE, va, pa);
}
EXPORT_SYMBOL_GPL(jvc_mbox_buf_free);

struct jvc_cmdq_pkt *jvc_pkt_create(struct jvc_cmdq_client *cl)
{
	struct jvc_client_impl *ci = cl->impl;
	struct jvc_cmdq_pkt *pkt;
	struct jvc_pkt_impl *pi;
	int ret;

	pkt = kzalloc(sizeof(*pkt), GFP_KERNEL);
	pi = kzalloc(sizeof(*pi), GFP_KERNEL);
	if (!pkt || !pi)
		goto nomem;
	ret = cmdq_pkt_create(ci->mc, &pi->pkt, JVC_PKT_SIZE);
	if (ret) {
		kfree(pkt);
		kfree(pi);
		return ERR_PTR(ret);
	}
	pi->cl = cl;
	pi->outer = pkt;
	INIT_WORK(&pi->work, jvc_done_work);
	pkt->impl = pi;
	return pkt;
nomem:
	kfree(pkt);
	kfree(pi);
	return ERR_PTR(-ENOMEM);
}
EXPORT_SYMBOL_GPL(jvc_pkt_create);

void jvc_pkt_destroy(struct jvc_cmdq_pkt *pkt)
{
	struct jvc_pkt_impl *pi;

	if (IS_ERR_OR_NULL(pkt))
		return;
	pi = pkt->impl;
	cmdq_pkt_destroy(((struct jvc_client_impl *)pi->cl->impl)->mc, &pi->pkt);
	kfree(pi);
	kfree(pkt);
}
EXPORT_SYMBOL_GPL(jvc_pkt_destroy);

s32 jvc_pkt_flush_threaded(struct jvc_cmdq_pkt *pkt, jvc_cmdq_cb cb, void *data)
{
	struct jvc_pkt_impl *pi = pkt->impl;
	struct jvc_client_impl *ci = pi->cl->impl;
	struct mbox_chan *chan = ci->mc->chan;
	int ret;

	pi->cb = cb;
	pi->cb_data = data;
	ret = cmdq_pkt_eoc(&pi->pkt);
	if (!ret)
		ret = cmdq_pkt_jump_rel_temp(&pi->pkt, CMDQ_INST_SIZE, ci->shift_pa);
	if (ret)
		return ret;
	dma_sync_single_for_device(chan->mbox->dev, pi->pkt.pa_base, pi->pkt.cmd_buf_size,
				   DMA_TO_DEVICE);
	ret = mbox_send_message(chan, &pi->pkt);
	if (ret < 0)
		return ret;
	mbox_client_txdone(chan, 0);
	return 0;
}
EXPORT_SYMBOL_GPL(jvc_pkt_flush_threaded);

s32 jvc_pkt_read_addr(struct jvc_cmdq_pkt *pkt, dma_addr_t addr, u16 dst_reg_idx)
{
	int ret = cmdq_pkt_assign(mpkt(pkt), CMDQ_THR_SPR_IDX0, CMDQ_ADDR_HIGH(addr));

	if (ret)
		return ret;
	return cmdq_pkt_read_s(mpkt(pkt), CMDQ_THR_SPR_IDX0, CMDQ_ADDR_LOW(addr), dst_reg_idx);
}
EXPORT_SYMBOL_GPL(jvc_pkt_read_addr);

s32 jvc_pkt_write(struct jvc_cmdq_pkt *pkt, struct jvc_cmdq_base *base, dma_addr_t addr,
		  u32 value, u32 mask)
{
	if (mask == ~0U)
		return cmdq_pkt_write_pa(mpkt(pkt), 0, addr, addr, value);
	return cmdq_pkt_write_mask_pa(mpkt(pkt), 0, addr, addr, value, mask);
}
EXPORT_SYMBOL_GPL(jvc_pkt_write);

s32 jvc_pkt_poll_addr(struct jvc_cmdq_pkt *pkt, u32 value, u32 addr, u32 mask, u8 reg_gpr)
{
	return cmdq_pkt_poll_addr(mpkt(pkt), addr, value, mask);
}
EXPORT_SYMBOL_GPL(jvc_pkt_poll_addr);

/* no bounded poll in the mainline helper: poll until it matches (the mailbox has a timeout) */
s32 jvc_pkt_poll_timeout(struct jvc_cmdq_pkt *pkt, u32 value, u8 subsys, phys_addr_t addr,
			 u32 mask, u16 count, u16 reg_gpr)
{
	return cmdq_pkt_poll_addr(mpkt(pkt), addr, value, mask);
}
EXPORT_SYMBOL_GPL(jvc_pkt_poll_timeout);

s32 jvc_pkt_mem_move(struct jvc_cmdq_pkt *pkt, struct jvc_cmdq_base *base, dma_addr_t src,
		     dma_addr_t dst, u16 swap_reg_idx)
{
	return cmdq_pkt_mem_move(mpkt(pkt), src, dst);
}
EXPORT_SYMBOL_GPL(jvc_pkt_mem_move);

int jvc_pkt_wfe(struct jvc_cmdq_pkt *pkt, u16 event)
{
	return cmdq_pkt_wfe(mpkt(pkt), event, true);
}
EXPORT_SYMBOL_GPL(jvc_pkt_wfe);

s32 jvc_pkt_set_event(struct jvc_cmdq_pkt *pkt, u16 event)
{
	return cmdq_pkt_set_event(mpkt(pkt), event);
}
EXPORT_SYMBOL_GPL(jvc_pkt_set_event);

MODULE_IMPORT_NS("DMA_BUF");
