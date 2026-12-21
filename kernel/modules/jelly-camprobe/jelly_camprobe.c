// SPDX-License-Identifier: GPL-2.0
/*
 * jelly star camera bring-up helper. powers the mt6789 camera block (cam
 * power domain plus the seninf/camsv clocks) while bound, and exposes the
 * register windows read-only in debugfs so their reset values can be checked
 * against the mt8183 seninf and isp7 camsv layouts:
 *
 *   /sys/kernel/debug/jelly-camprobe/<window>   nonzero words as "offset value"
 *
 * reading a window that is not powered can hang the bus, which is why the
 * windows are separate files and nothing is read at probe time.
 */
#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/io.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_clk.h>
#include <linux/platform_device.h>
#include <linux/pm_runtime.h>
#include <linux/seq_file.h>

#define MAX_WIN 4

struct jcp_win {
	const char *name;
	void __iomem *base;
	resource_size_t phys;
	resource_size_t size;
};

struct jcp {
	struct device *dev;
	struct clk_bulk_data *clks;
	int nclks;
	struct jcp_win win[MAX_WIN];
	int nwin;
	struct dentry *dir;
	struct clk *mm_bus;
};

/*
 * the camera block reaches the cpu through the multimedia bus, clocked by
 * disp_sel (topckgen 99). with it off (screen off) every camsys register
 * reads 0x000107b0. same fix as the video decoder.
 */
static struct clk *jcp_mm_bus_clk(void)
{
	struct of_phandle_args args = { .args_count = 1, .args = { 99 /* CLK_TOP_DISP_SEL */ } };
	struct clk *c;

	args.np = of_find_compatible_node(NULL, NULL, "mediatek,mt6789-topckgen");
	if (!args.np)
		return NULL;
	c = of_clk_get_from_provider(&args);
	of_node_put(args.np);
	return IS_ERR(c) ? NULL : c;
}

static int jcp_show(struct seq_file *s, void *unused)
{
	struct jcp_win *w = s->private;
	resource_size_t off;

	seq_printf(s, "# %s at %pa, %pa bytes, nonzero words\n", w->name, &w->phys, &w->size);
	for (off = 0; off < w->size; off += 4) {
		u32 v = readl(w->base + off);

		if (v)
			seq_printf(s, "%05llx %08x\n", (unsigned long long)off, v);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(jcp);

static int jcp_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct jcp *jc;
	int i, ret;

	jc = devm_kzalloc(dev, sizeof(*jc), GFP_KERNEL);
	if (!jc)
		return -ENOMEM;
	jc->dev = dev;

	for (i = 0; i < MAX_WIN; i++) {
		struct resource *r = platform_get_resource(pdev, IORESOURCE_MEM, i);
		const char *name;

		if (!r)
			break;
		if (of_property_read_string_index(dev->of_node, "reg-names", i, &name))
			name = devm_kasprintf(dev, GFP_KERNEL, "win%d", i);
		/* plain ioremap: other drivers may claim parts of these windows later */
		jc->win[i].base = devm_ioremap(dev, r->start, resource_size(r));
		if (!jc->win[i].base)
			return -ENOMEM;
		jc->win[i].name = name;
		jc->win[i].phys = r->start;
		jc->win[i].size = resource_size(r);
		jc->nwin++;
	}

	ret = devm_clk_bulk_get_all(dev, &jc->clks);
	if (ret < 0)
		return dev_err_probe(dev, ret, "clocks\n");
	jc->nclks = ret;

	jc->mm_bus = jcp_mm_bus_clk();
	if (!jc->mm_bus || clk_prepare_enable(jc->mm_bus))
		dev_warn(dev, "no disp_sel: camsys registers may read garbage\n");

	pm_runtime_enable(dev);
	ret = pm_runtime_resume_and_get(dev);
	if (ret) {
		pm_runtime_disable(dev);
		return dev_err_probe(dev, ret, "cam power domain\n");
	}
	ret = clk_bulk_prepare_enable(jc->nclks, jc->clks);
	if (ret) {
		pm_runtime_put_sync(dev);
		pm_runtime_disable(dev);
		return dev_err_probe(dev, ret, "clock enable\n");
	}

	jc->dir = debugfs_create_dir("jelly-camprobe", NULL);
	for (i = 0; i < jc->nwin; i++)
		debugfs_create_file(jc->win[i].name, 0400, jc->dir, &jc->win[i], &jcp_fops);

	platform_set_drvdata(pdev, jc);
	dev_info(dev, "camera block powered, %d clocks, %d windows\n", jc->nclks, jc->nwin);
	return 0;
}

static void jcp_remove(struct platform_device *pdev)
{
	struct jcp *jc = platform_get_drvdata(pdev);

	debugfs_remove_recursive(jc->dir);
	clk_bulk_disable_unprepare(jc->nclks, jc->clks);
	pm_runtime_put_sync(&pdev->dev);
	pm_runtime_disable(&pdev->dev);
	if (jc->mm_bus) {
		clk_disable_unprepare(jc->mm_bus);
		clk_put(jc->mm_bus);
	}
}

static const struct of_device_id jcp_of[] = {
	{ .compatible = "jelly,mt6789-camprobe" },
	{ }
};
MODULE_DEVICE_TABLE(of, jcp_of);

static struct platform_driver jcp_driver = {
	.probe = jcp_probe,
	.remove = jcp_remove,
	.driver = {
		.name = "jelly-camprobe",
		.of_match_table = jcp_of,
	},
};
module_platform_driver(jcp_driver);

MODULE_DESCRIPTION("Jelly Star camera block bring-up helper");
MODULE_LICENSE("GPL");
