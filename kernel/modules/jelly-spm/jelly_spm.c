// SPDX-License-Identifier: GPL-2.0
/*
 * jelly star (mt6789) spm sleep helper and diagnostics.
 *
 * the spm (tf-a's sleep power manager) only takes the soc into its deep suspend (dram self
 * refresh, 26 mhz clock off, vcore low) when no hardware block requests those resources.
 * the bootloader starts the modem into its boot rom and leaves it there; the stock kernel
 * (ccci) powers it off again at boot and finishes with the "flight mode" tf-a call. we never
 * start the modem, so it keeps every request asserted and suspend stays shallow.
 *
 * parameters (all off by default, for testing step by step):
 *   flight=1  make the ccci flight mode call (MTK_SIP_KERNEL_CCCI_CONTROL, MD_FLIGHT_MODE_SET)
 *   spmirq=1  hand tf-a the spm interrupt (stock lpm_init_spm_irq), and keep it as a wake irq
 *   mdmask=1  tell tf-a to ignore the modem's resource requests in suspend (stock debugfs
 *             spm/suspend_ctrl: the reg_md_0_*_mask_b fields of the suspend pwr_ctrl)
 *   dump=1    log tf-a's resource users and requests and every suspend pwr_ctrl field
 * always: log the spm status registers after every resume. they are read in the noirq resume
 * step, before any cpu can idle again: normal idle (mcusys-off) also runs the spm and would
 * overwrite them within milliseconds.
 *
 * command and register numbers follow mediatek's gpl kernel for mt6789: eccci/platform/
 * modem_secure_base.h, lpm/inc/lpm_module.h, lpm/modules/include/mt6789/spm_reg.h,
 * lpm/modules/debug/mt6789/lpm_logger.c. the spm irq is the stock "mediatek,sleep" node's.
 */
#include <linux/arm-smccc.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/irqdomain.h>
#include <linux/kernel.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/suspend.h>

#define MTK_SIP_KERNEL_CCCI_CONTROL	0xc2000505
#define MD_FLIGHT_MODE_SET		7

#define MTK_SIP_LPM_CONTROL		0xc2000507
#define LPM_SMC(user, id)		(0xda000000 | ((user) << 16) | (id))
#define LPM_USER_SPM_DBG		1
#define LPM_USER_SPM			2
#define SPM_DBG_SUSPEND_PWR_CTRL	2
#define ACT_GET				BIT(2)
/* pwr_ctrl field ids, mt6789 pwr_ctrl.h: PW_REG_MD_0_SRCCLKENA_MASK_B .. PW_REG_MD_0_DDREN_REQ_MASK_B */
#define PW_REG_MD_0_FIRST		48
#define PW_REG_MD_0_LAST		52
#define SPM_SET_PENDING_IRQ_INIT	5
#define ACT_SET				BIT(0)

#define SPM_BASE			0x10006000
#define SPM_IRQ_SPI			255

#define SPM_SRC_REQ			0x0b8
#define SPM_SRC_MASK			0x0bc
#define SRC_REQ_STA_0			0x114
#define SRC_REQ_STA_1			0x118
#define SRC_REQ_STA_2			0x11c
#define SRC_REQ_STA_4			0x12c
#define SPM_BK_WAKE_EVENT		0x634
#define SPM_BK_VTCXO_DUR		0x638
#define SPM_BK_PCM_TIMER		0x640
#define PCM_WDT_LATCH_SPARE_0		0x84c
#define PCM_WDT_LATCH_SPARE_1		0x850

static bool flight;
module_param(flight, bool, 0444);
MODULE_PARM_DESC(flight, "make the ccci flight mode call at load");
static bool spmirq;
module_param(spmirq, bool, 0444);
MODULE_PARM_DESC(spmirq, "hand tf-a the spm interrupt at load");
static bool dump;
module_param(dump, bool, 0444);
MODULE_PARM_DESC(dump, "log tf-a resource users and suspend pwr_ctrl at load");
static bool mdmask;
module_param(mdmask, bool, 0444);
MODULE_PARM_DESC(mdmask, "ignore the modem's spm requests in suspend");

static void __iomem *spm;
static int spm_virq;

static unsigned long smc4(u32 fn, u32 a1, u32 a2, u32 a3, u32 a4)
{
	struct arm_smccc_res res;

	arm_smccc_smc(fn, a1, a2, a3, a4, 0, 0, 0, &res);
	pr_info("jelly-spm: smc 0x%08x (0x%x, 0x%x, 0x%x, 0x%x) -> 0x%lx 0x%lx 0x%lx 0x%lx\n",
		fn, a1, a2, a3, a4, res.a0, res.a1, res.a2, res.a3);
	return res.a0;
}

static unsigned long smc(u32 fn, u32 a1, u32 a2, u32 a3)
{
	return smc4(fn, a1, a2, a3, 0);
}

#define SPM_DBG_RES_NUM			11
#define SPM_DBG_RES_USAGE		13
#define SPM_DBG_RES_USER_NUM		14
#define SPM_DBG_RES_USER_VALID		15
#define SPM_DBG_RES_USER_NAME		16
#define PW_MAX_COUNT			166

static u32 dbg_get(u32 uid, u32 arg)
{
	struct arm_smccc_res res;

	arm_smccc_smc(MTK_SIP_LPM_CONTROL, LPM_SMC(LPM_USER_SPM_DBG, uid), ACT_GET, arg, 0, 0, 0, 0,
		      &res);
	return res.a0;
}

/* same queries as the stock debugfs spm/spm_res_rq and spm/suspend_ctrl readers */
static void dump_tfa(void)
{
	u32 i, rnum = dbg_get(SPM_DBG_RES_NUM, 0), unum = dbg_get(SPM_DBG_RES_USER_NUM, 0);
	char line[160];
	int n;

	pr_info("jelly-spm: resources %u users %u valid 0x%x all-usage 0x%x\n", rnum, unum,
		dbg_get(SPM_DBG_RES_USER_VALID, 0), dbg_get(SPM_DBG_RES_USAGE, (u32)-1));
	for (i = 0; i < unum && i < 32; i++) {
		u32 nm = dbg_get(SPM_DBG_RES_USER_NAME, i);
		char c[5] = { nm & 0xff, (nm >> 8) & 0xff, (nm >> 16) & 0xff, nm >> 24, 0 };

		pr_info("jelly-spm: user %u '%s'\n", i, c);
	}
	for (i = 0; i < rnum && i < 16; i++)
		pr_info("jelly-spm: resource %u usage 0x%08x\n", i, dbg_get(SPM_DBG_RES_USAGE, i));
	for (i = 0, n = 0; i < PW_MAX_COUNT; i++) {
		n += scnprintf(line + n, sizeof(line) - n, " %u=%x", i,
			       dbg_get(SPM_DBG_SUSPEND_PWR_CTRL, i));
		if (n > 120 || i == PW_MAX_COUNT - 1) {
			pr_info("jelly-spm: pwr_ctrl%s\n", line);
			n = 0;
		}
	}
}

/* read, clear and read back the suspend pwr_ctrl fields that let the modem block deep sleep */
static void md_mask_off(void)
{
	u32 id;

	for (id = PW_REG_MD_0_FIRST; id <= PW_REG_MD_0_LAST; id++) {
		smc4(MTK_SIP_LPM_CONTROL, LPM_SMC(LPM_USER_SPM_DBG, SPM_DBG_SUSPEND_PWR_CTRL),
		     ACT_GET, id, 0);
		smc4(MTK_SIP_LPM_CONTROL, LPM_SMC(LPM_USER_SPM_DBG, SPM_DBG_SUSPEND_PWR_CTRL),
		     ACT_SET, id, 0);
		smc4(MTK_SIP_LPM_CONTROL, LPM_SMC(LPM_USER_SPM_DBG, SPM_DBG_SUSPEND_PWR_CTRL),
		     ACT_GET, id, 0);
	}
}

static void show_requests(const char *when)
{
	pr_info("jelly-spm: %s: src_req 0x%08x src_mask 0x%08x req_sta 0x%08x 0x%08x 0x%08x 0x%08x\n",
		when, readl(spm + SPM_SRC_REQ), readl(spm + SPM_SRC_MASK),
		readl(spm + SRC_REQ_STA_0), readl(spm + SRC_REQ_STA_1),
		readl(spm + SRC_REQ_STA_2), readl(spm + SRC_REQ_STA_4));
}

#define SPM_DBG_BLOCK_DETAIL_UID	10

/* clock gates tf-a found on at the last suspend (stock lpm_logger suspend_cg_check) */
static void show_blocking_cgs(void)
{
	static const char * const cond[] = { "MTCMOS_0", "INFRA_0", "INFRA_1", "INFRA_2",
					     "INFRA_3", "INFRA_4", "MMSYS_0", "MMSYS_3" };
	struct arm_smccc_res res;
	u32 i;

	for (i = 0; i < ARRAY_SIZE(cond); i++) {
		arm_smccc_smc(MTK_SIP_LPM_CONTROL, 0xda000000 | (1 << 16) | SPM_DBG_BLOCK_DETAIL_UID,
			      BIT(2), 0, i, 0, 0, 0, &res);
		if (res.a0)
			pr_info("jelly-spm: blocking cg %s = 0x%08lx\n", cond[i], res.a0);
	}
}

/* what the last spm sleep did; debug flag bit 1 is "26m slept" (the deepest state) */
static void show_last_sleep(void)
{
	u32 dbg0 = readl(spm + PCM_WDT_LATCH_SPARE_0);
	u32 timer = readl(spm + SPM_BK_PCM_TIMER);
	u32 off26 = readl(spm + SPM_BK_VTCXO_DUR);

	pr_info("jelly-spm: last sleep %u.%03u s, 26m off %u.%03u s, %s, wake 0x%08x, debug 0x%08x 0x%08x\n",
		timer / 32768, (timer % 32768) * 1000 / 32768,
		off26 / 32768, (off26 % 32768) * 1000 / 32768,
		dbg0 & BIT(1) ? "deep" : "NOT deep",
		readl(spm + SPM_BK_WAKE_EVENT), dbg0, readl(spm + PCM_WDT_LATCH_SPARE_1));
	show_requests("after resume");
	show_blocking_cgs();
}

static int jelly_spm_suspend_noirq(struct device *dev)
{
	show_requests("before suspend");
	return 0;
}

static int jelly_spm_resume_noirq(struct device *dev)
{
	show_last_sleep();
	return 0;
}

static const struct dev_pm_ops jelly_spm_pm = {
	NOIRQ_SYSTEM_SLEEP_PM_OPS(jelly_spm_suspend_noirq, jelly_spm_resume_noirq)
};

static int jelly_spm_probe(struct platform_device *pdev)
{
	return 0;
}

static struct platform_driver jelly_spm_driver = {
	.probe = jelly_spm_probe,
	.driver = { .name = "jelly-spm", .pm = &jelly_spm_pm },
};

static struct platform_device *jelly_spm_pdev;

static irqreturn_t spm_irq(int irq, void *data)
{
	return IRQ_HANDLED;
}

/* map gic spi SPM_IRQ_SPI without a device tree node of its own */
static int spm_irq_setup(void)
{
	struct of_phandle_args args = { .args_count = 3, .args = { 0, SPM_IRQ_SPI, IRQ_TYPE_LEVEL_HIGH } };
	int ret;

	args.np = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	if (!args.np)
		return -ENODEV;
	spm_virq = irq_create_of_mapping(&args);
	of_node_put(args.np);
	if (!spm_virq)
		return -EINVAL;
	ret = request_irq(spm_virq, spm_irq, 0, "spm", NULL);
	if (ret) {
		spm_virq = 0;
		return ret;
	}
	enable_irq_wake(spm_virq);
	smc(MTK_SIP_LPM_CONTROL, LPM_SMC(LPM_USER_SPM, SPM_SET_PENDING_IRQ_INIT), ACT_SET,
	    SPM_IRQ_SPI + 32);
	return 0;
}

static int __init jelly_spm_init(void)
{
	int ret;

	spm = ioremap(SPM_BASE, 0x1000);
	if (!spm)
		return -ENOMEM;
	show_last_sleep();
	if (flight) {
		smc(MTK_SIP_KERNEL_CCCI_CONTROL, MD_FLIGHT_MODE_SET, 1, 0);
		show_requests("after flight mode");
	}
	if (dump)
		dump_tfa();
	if (mdmask)
		md_mask_off();
	if (spmirq) {
		ret = spm_irq_setup();
		if (ret)
			pr_warn("jelly-spm: spm irq setup failed: %d\n", ret);
	}
	ret = platform_driver_register(&jelly_spm_driver);
	if (ret)
		goto err;
	jelly_spm_pdev = platform_device_register_simple("jelly-spm", -1, NULL, 0);
	if (IS_ERR(jelly_spm_pdev)) {
		ret = PTR_ERR(jelly_spm_pdev);
		platform_driver_unregister(&jelly_spm_driver);
		goto err;
	}
	return 0;
err:
	if (spm_virq) {
		disable_irq_wake(spm_virq);
		free_irq(spm_virq, NULL);
	}
	iounmap(spm);
	return ret;
}

static void __exit jelly_spm_exit(void)
{
	platform_device_unregister(jelly_spm_pdev);
	platform_driver_unregister(&jelly_spm_driver);
	if (spm_virq) {
		disable_irq_wake(spm_virq);
		free_irq(spm_virq, NULL);
	}
	iounmap(spm);
}

module_init(jelly_spm_init);
module_exit(jelly_spm_exit);
MODULE_DESCRIPTION("jelly star spm sleep helper and diagnostics");
MODULE_LICENSE("GPL");
