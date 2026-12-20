/* SPDX-License-Identifier: GPL-2.0 */
#ifndef JVC_AEE_H
#define JVC_AEE_H
#include <linux/printk.h>
#define DB_OPT_DEFAULT		0
#define DB_OPT_FTRACE		0
#define aee_kernel_warning_api(file, line, opt, mod, msg, ...) \
	pr_warn("jelly-vcodec: %s: " msg "\n", mod, ##__VA_ARGS__)
#endif
