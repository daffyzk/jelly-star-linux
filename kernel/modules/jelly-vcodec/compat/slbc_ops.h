/* SPDX-License-Identifier: GPL-2.0 */
/* mediatek system level buffer cache: not available, requests always fail */
#ifndef JVC_SLBC_OPS_H
#define JVC_SLBC_OPS_H
#include <linux/errno.h>
#include <linux/types.h>
enum { UID_MM_VENC = 1, UID_MM_VDEC };
enum { TP_BUFFER = 1 };
#define FG_POWER	(1 << 0)
struct slbc_data {
	unsigned int uid;
	unsigned int type;
	void *paddr;
	size_t size;
	unsigned int flag;
	int slot_used;
};
static inline int slbc_request(struct slbc_data *d) { return -ENODEV; }
static inline int slbc_release(struct slbc_data *d) { return 0; }
static inline int slbc_power_on(struct slbc_data *d) { return -ENODEV; }
static inline int slbc_power_off(struct slbc_data *d) { return 0; }
#endif
