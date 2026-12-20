// SPDX-License-Identifier: GPL-2.0
/*
 * jelly star (mt6789) low power setup: replays the firmware calls that the stock mediatek lpm
 * modules (mtk-lpm.ko, mtk-lpm-plat-v1.ko) make at boot, so tf-a can take the cpu complex
 * (mcusys) down in idle:
 *  - the "irq remain" list: interrupts that must still wake a core while mcusys is off,
 *    sent in both encodings the stock driver uses (cpu_pm user 0 and cpu_pm_lp user 3)
 *  - the late-init cpu_pm call 0xda000005(1)
 * command numbers follow mediatek's public tf-a (plat/mediatek/include/lpm/mt_lpm_smc.h,
 * drivers/cpu_pm/cpcv5_4/mt_cpu_pm_smc.c); arguments are the stock device tree's.
 */
#include <linux/arm-smccc.h>
#include <linux/cpuidle.h>
#include <linux/kernel.h>
#include <linux/module.h>

#define MTK_SIP_LPM_CONTROL	0xc2000507
#define LPM_SMC(user, id)	(0xda000000 | ((user) << 16) | (id))

#define ACT_SET		BIT(0)
#define ACT_PUSH	BIT(3)
#define ACT_SUBMIT	BIT(5)

/* cpu_pm_lp (user 3) ids */
#define IRQS_REMAIN_ALLOC	1
#define IRQS_REMAIN_CTRL	2
#define IRQS_REMAIN_IRQ		3
#define IRQS_REMAIN_WAKEUP_CAT	4
#define IRQS_REMAIN_WAKEUP_SRC	5

struct remain {
	const char *name;
	u32 hwirq;	/* gic intid */
	u32 cat;
	u32 src;
};

/* stock mtk_lpm/irq-remain-list, intids from the stock nodes' interrupts (spi + 32) */
static const struct remain remain_list[] = {
	{ "keypad",	138, 0x00000000, 0x00000004 },
	{ "mdwdt",	142, 0x80000000, 0x02000000 },
	{ "btif_tx",	216, 0x00000000, 0x00000000 },
	{ "btif_rx",	217, 0x00000000, 0x00000000 },
	{ "usb",	160, 0x00000000, 0x00000000 },
};

static unsigned long lpm_smc(u32 id, unsigned long a2, unsigned long a3, unsigned long a4)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_LPM_CONTROL, id, a2, a3, a4, 0, 0, 0, &res);
	pr_info("jelly-lpm: smc 0x%08x (0x%lx, 0x%lx, 0x%lx) -> 0x%lx\n", id, a2, a3, a4, res.a0);
	return res.a0;
}

static int __init jelly_lpm_init(void)
{
	unsigned long n = ARRAY_SIZE(remain_list);
	int i;

	lpm_smc(LPM_SMC(0, 2), n, 0, 0);
	lpm_smc(LPM_SMC(3, IRQS_REMAIN_ALLOC), ACT_SET, n, 0);
	for (i = 0; i < n; i++) {
		const struct remain *r = &remain_list[i];

		pr_info("jelly-lpm: remain %s intid %u\n", r->name, r->hwirq);
		lpm_smc(LPM_SMC(0, 3), r->hwirq, r->cat, r->src);
		lpm_smc(LPM_SMC(3, IRQS_REMAIN_IRQ), ACT_SET, r->hwirq, 0);
		lpm_smc(LPM_SMC(3, IRQS_REMAIN_WAKEUP_CAT), ACT_SET, r->cat, 0);
		lpm_smc(LPM_SMC(3, IRQS_REMAIN_WAKEUP_SRC), ACT_SET, r->src, 0);
		lpm_smc(LPM_SMC(3, IRQS_REMAIN_CTRL), ACT_PUSH, 0, 0);
	}
	lpm_smc(LPM_SMC(0, 4), 0, 0, 0);
	lpm_smc(LPM_SMC(3, IRQS_REMAIN_CTRL), ACT_SUBMIT, 0, 0);

	/* stock lpm_late_initcall: with cpuidle paused */
	cpuidle_pause_and_lock();
	lpm_smc(LPM_SMC(0, 5), 1, 0, 0);
	cpuidle_resume_and_unlock();
	return 0;
}
module_init(jelly_lpm_init);

MODULE_DESCRIPTION("jelly star mt6789 low power firmware setup");
MODULE_LICENSE("GPL");
