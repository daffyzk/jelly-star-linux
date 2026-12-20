/* SPDX-License-Identifier: GPL-2.0 */
/* vendor cmdq-ext names mapped onto jvc_cmdq (see compat/jvc_cmdq.h) */
#ifndef JVC_MTK_CMDQ_EXT_H
#define JVC_MTK_CMDQ_EXT_H

#include "jvc_cmdq.h"

#define cmdq_base		jvc_cmdq_base
#define cmdq_cb_data		jvc_cmdq_cb_data
#define cmdq_client		jvc_cmdq_client
#define cmdq_pkt		jvc_cmdq_pkt
#define cmdq_async_flush_cb	jvc_cmdq_cb

#define CMDQ_THR_SPR_IDX0	JVC_SPR_IDX0
#define CMDQ_THR_SPR_IDX1	JVC_SPR_IDX1
#define CMDQ_THR_SPR_IDX2	JVC_SPR_IDX2
#define CMDQ_THR_SPR_IDX3	JVC_SPR_IDX3
#define SUBSYS_NO_SUPPORT	JVC_SUBSYS_NO_SUPPORT
#define CMDQ_EVENT_MAX		JVC_EVENT_MAX

#define cmdq_register_device	jvc_register_device
#define cmdq_mbox_create	jvc_mbox_create
#define cmdq_mbox_destroy	jvc_mbox_destroy
#define cmdq_dev_get_event	jvc_dev_get_event
#define cmdq_mbox_buf_alloc	jvc_mbox_buf_alloc
#define cmdq_mbox_buf_free	jvc_mbox_buf_free
#define cmdq_pkt_create		jvc_pkt_create
#define cmdq_pkt_destroy	jvc_pkt_destroy
#define cmdq_pkt_flush_threaded	jvc_pkt_flush_threaded
#define cmdq_pkt_read_addr	jvc_pkt_read_addr
#define cmdq_pkt_write		jvc_pkt_write
#define cmdq_pkt_poll_addr	jvc_pkt_poll_addr
#define cmdq_pkt_poll_timeout	jvc_pkt_poll_timeout
#define cmdq_pkt_mem_move	jvc_pkt_mem_move
#define cmdq_pkt_wfe		jvc_pkt_wfe
#define cmdq_pkt_set_event	jvc_pkt_set_event

/* the mainline mailbox powers the gce itself on each send */
#define cmdq_mbox_enable(chan)	do { } while (0)
#define cmdq_mbox_disable(chan)	do { } while (0)
#define cmdq_dump_pkt(pkt, pa, all)	do { } while (0)

#endif
