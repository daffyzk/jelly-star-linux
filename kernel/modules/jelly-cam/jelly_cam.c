// SPDX-License-Identifier: GPL-2.0
/*
 * jelly star camera capture: mt6789 seninf (csi-2 receiver) + camsv (raw dma)
 *
 * raw bayer capture for both cameras, one at a time: a sensor streams over
 * its csi port (front: port 0, 2 lanes; main: port 1, 4 lanes), the
 * matching seninf interface decodes csi-2, seninf mux 0 forwards it to cam
 * mux 5, which feeds camsv2. camsv2 writes raw10 in 16-bit words to memory.
 * each camera has its own video node; they share the hardware, so only one
 * streams at a time. no isp: libcamera's software isp turns the bayer
 * frames into pictures.
 *
 * camsv register map (mt6789 / isp6s), from the stock kernel's few known
 * offsets plus reset values, against mediatek's isp 7.1 camsv:
 *   top block = isp7.1 - 0x30: module_en 0x10, fmt_sel 0x14, int_en 0x18,
 *     int_status 0x1c, sw_ctl 0x20, clk_en 0x30, pak 0x4c
 *   tg block = isp7.1 + 0x30: sen_mode 0x130, vf_con 0x134, grab_pxl 0x138,
 *     grab_lin 0x13c, frmsize_st 0x168, inter_st 0x16c
 *   imgo dma: base 0x420, xsize 0x430, ysize 0x434, stride 0x438
 *   fbc: imgo_ctl1 0xa00, imgo_ctl2 0xa04 (stock kernel)
 * pak modes found by sweeping the sensor's colour bars: 136 raw8, 137/138/
 * 139 raw10/12/14 bit-packed, 140-143 raw8/10/12/14 in 16-bit words.
 * the camsv2 <- cam mux 5 link was found by sweeping the seninf test model.
 */
#include <linux/clk.h>
#include <linux/debugfs.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/interrupt.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/irqdomain.h>
#include <linux/module.h>
#include <linux/of.h>
#include <linux/of_clk.h>
#include <linux/of_irq.h>
#include <linux/platform_device.h>
#include <linux/of_platform.h>
#include <linux/pm_runtime.h>
#include <linux/seq_file.h>
#include <media/media-device.h>
#include <media/v4l2-async.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-event.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-ioctl.h>
#include <media/v4l2-subdev.h>
#include <media/videobuf2-dma-contig.h>

#include "jelly_cam_csi.h"
#include "mtk_cam-seninf-regs.h"
#include "mtk_cam-seninf-top-ctrl.h"
#include "mtk_cam-seninf-seninf1.h"
#include "mtk_cam-seninf-seninf1-mux.h"
#include "mtk_cam-seninf-seninf1-csi2.h"
#include "mtk_cam-seninf-cammux.h"

#define MAX_WIN 4
#define MAX_PATHS 2


/* seninf page layout (csi phy 2.0) */
#define SENINF_IF_MUX(i)	(0x0d00 + 0x1000 * (i))
#define SENINF_CAM_MUX_BASE	0x0400
#define MUX_SRC_MIPI		8
#define CAMSV2_CAM_MUX		5

/* camsv (see above) */
#define SV_MODULE_EN		0x0010
#define  SV_MOD_TG_EN		BIT(0)
#define  SV_MOD_PAK_EN		BIT(2)
#define  SV_MOD_IMGO_EN		BIT(4)
#define SV_FMT_SEL		0x0014
#define  SV_FMT_RAW8		0
#define  SV_FMT_RAW10		1
#define SV_INT_EN		0x0018
#define SV_INT_STATUS		0x001c
#define  SV_INT_VS		BIT(0)
#define  SV_INT_TG_ERR		BIT(4)
#define  SV_INT_TG_GBERR	BIT(5)
#define  SV_INT_SOF		BIT(6)
#define  SV_INT_PASS1_DON	BIT(11)
#define  SV_INT_DMA_ERR		BIT(16)
#define SV_SW_CTL		0x0020
#define SV_CLK_EN		0x0030
#define  SV_CLK_TG_DP		BIT(0)
#define  SV_CLK_PAK_DP		BIT(2)
#define  SV_CLK_IMGO_DP		BIT(15)
#define SV_PAK			0x004c
#define  SV_PAK_RAW8		136
#define  SV_PAK_RAW10_16BIT	141
/* pixels per clock (log2) in bits 6:5, matching the tg; found by sweeping */
#define  SV_PAK_PIX(n)		((n) << 5)
/* pak input width (bits 20:16); resets to 12 but the tg delivers 14-bit msb-aligned samples */
#define SV_PAK_CON		0x02d0
#define  SV_PAK_CON_IN_BIT(n)	((n) << 16)
#define  SV_PAK_CON_DEFAULT	0x10
#define SV_TG_SEN_MODE		0x0130
#define  SV_TG_CMOS_EN		BIT(0)
#define  SV_TG_DBL_DATA_BUS	BIT(1)	/* 2 pixels per clock */
#define SV_TG_VF_CON		0x0134
#define  SV_TG_VFDATA_EN	BIT(0)
#define SV_TG_GRAB_PXL		0x0138
#define SV_TG_PATH_CFG		0x0140
#define SV_TG_GRAB_LIN		0x013c
#define SV_TG_FRMSIZE_ST	0x0168
#define SV_IMGO_BASE		0x0420
#define SV_IMGO_XSIZE		0x0430
#define SV_IMGO_YSIZE		0x0434
#define SV_IMGO_STRIDE		0x0438
#define SV_FBC_IMGO_CTL1	0x0a00

/* camsv dma reaches memory through smi larb13/14; nothing programs the iommu */
#define LARB13_BASE		0x1a001000
#define LARB14_BASE		0x1a002000
#define LARB_NONSEC_CON(p)	(0x380 + 4 * (p))
#define LARB_PORTS		32

/* camsys main clock gates: larb13 bit 0, larb14 bit 2 (clr register) */
#define CAMSYS_CG_CLR		0x8

#define CAMSV2_IRQ_SPI		0x167	/* stock dt: camsv2_legacy */

#define JCAM_MIN_W		64
#define JCAM_MIN_H		64
#define JCAM_MAX_W		4096
#define JCAM_MAX_H		3072


/* bring-up overrides, -1 keeps the format's value */

struct jcam_win {
	const char *name;
	void __iomem *base;
	resource_size_t phys;
	resource_size_t size;
};

struct jcam_fmt {
	u32 fourcc;
	u32 code;
	u8 dt;		/* csi-2 data type */
	u8 bpp;		/* bytes per pixel in memory */
	u8 pak;
	u8 fmt_sel;
};

/* raw10 from the sensor, stored by camsv as 10 bits in 16 */
static const struct jcam_fmt jcam_formats[] = {
	{ V4L2_PIX_FMT_SRGGB10, MEDIA_BUS_FMT_SRGGB10_1X10, 0x2b, 2, SV_PAK_RAW10_16BIT, SV_FMT_RAW10 },
	{ V4L2_PIX_FMT_SGRBG10, MEDIA_BUS_FMT_SGRBG10_1X10, 0x2b, 2, SV_PAK_RAW10_16BIT, SV_FMT_RAW10 },
	{ V4L2_PIX_FMT_SGBRG10, MEDIA_BUS_FMT_SGBRG10_1X10, 0x2b, 2, SV_PAK_RAW10_16BIT, SV_FMT_RAW10 },
	{ V4L2_PIX_FMT_SBGGR10, MEDIA_BUS_FMT_SBGGR10_1X10, 0x2b, 2, SV_PAK_RAW10_16BIT, SV_FMT_RAW10 },
};

struct jcam_buf {
	struct vb2_v4l2_buffer vb;
	struct list_head list;
};

struct jcam;

/* one camera: its sensor, video node and buffer queue */
struct jcam_path {
	struct jcam *jc;
	const char *name;
	struct device_node *np;		/* the sensor */
	struct v4l2_subdev *sensor;
	struct media_pad pad;
	struct video_device vdev;
	struct vb2_queue queue;
	struct mutex lock;		/* video device and queue */
	struct v4l2_pix_format fmt;
	struct list_head bufs;		/* under jc->qlock */
	struct jcam_buf *cur;
	u32 sequence;
	int csi_port;
	int lanes;
	s64 link_freq;
	int pix;		/* log2 pixels per receiver clock */
};

struct jcam {
	struct device *dev;
	struct clk_bulk_data *clks;
	int nclks;
	struct clk *mm_bus;
	struct clk *larb[2];
	struct jcam_win win[MAX_WIN];
	int nwin;
	void __iomem *seninf;
	void __iomem *mipi_rx;
	void __iomem *camsv;
	void __iomem *camsys;
	int irq;
	struct dentry *dir;

	struct media_device mdev;
	struct v4l2_device v4l2_dev;
	struct v4l2_async_notifier nf;
	struct jcam_path path[MAX_PATHS];
	int npaths;

	spinlock_t qlock;		/* buffer lists, current buffers, active */
	struct jcam_path *active;	/* the path streaming, if any */
	u32 dma_errs;

	struct seninf_ctx csi;
};

static int jcam_win_show(struct seq_file *s, void *unused)
{
	struct jcam_win *w = s->private;
	resource_size_t off;

	seq_printf(s, "# %s at %pa, %pa bytes, nonzero words\n", w->name, &w->phys, &w->size);
	for (off = 0; off < w->size; off += 4) {
		u32 v = readl(w->base + off);

		if (v)
			seq_printf(s, "%05llx %08x\n", (unsigned long long)off, v);
	}
	return 0;
}
DEFINE_SHOW_ATTRIBUTE(jcam_win);

static const struct jcam_fmt *jcam_find_fourcc(u32 fourcc)
{
	int i;

	for (i = 0; i < ARRAY_SIZE(jcam_formats); i++)
		if (jcam_formats[i].fourcc == fourcc)
			return &jcam_formats[i];
	return NULL;
}

static void jcam_fill_fmt(struct v4l2_pix_format *pix)
{
	if (!jcam_find_fourcc(pix->pixelformat))
		pix->pixelformat = jcam_formats[0].fourcc;
	pix->width = clamp_t(u32, ALIGN(pix->width, 2), JCAM_MIN_W, JCAM_MAX_W);
	pix->height = clamp_t(u32, ALIGN(pix->height, 2), JCAM_MIN_H, JCAM_MAX_H);
	pix->field = V4L2_FIELD_NONE;
	/* 64-byte rows: the gpu (panfrost) only imports dma-bufs with 64-byte aligned pitches */
	pix->bytesperline = ALIGN(pix->width * jcam_find_fourcc(pix->pixelformat)->bpp, 64);
	pix->sizeimage = pix->bytesperline * pix->height;
	pix->colorspace = V4L2_COLORSPACE_RAW;
	pix->xfer_func = V4L2_XFER_FUNC_NONE;
	pix->ycbcr_enc = V4L2_YCBCR_ENC_601;
	pix->quantization = V4L2_QUANTIZATION_FULL_RANGE;
}

/* ---------------------------------------------------------------- hardware */

static void jcam_larb_bypass(struct jcam *jc)
{
	static const phys_addr_t larbs[] = { LARB13_BASE, LARB14_BASE };
	int i, p;

	/* the clock framework's larb gate state can go stale across power cycles */
	writel(BIT(0) | BIT(2), jc->camsys + CAMSYS_CG_CLR);
	for (i = 0; i < ARRAY_SIZE(larbs); i++) {
		void __iomem *l = ioremap(larbs[i], 0x1000);

		if (!l)
			continue;
		for (p = 0; p < LARB_PORTS; p++)
			writel(readl(l + LARB_NONSEC_CON(p)) & ~BIT(0), l + LARB_NONSEC_CON(p));
		iounmap(l);
	}
}

static void jcam_camsv_reset(struct jcam *jc)
{
	void __iomem *sv = jc->camsv;
	u32 v;

	writel(0, sv + SV_SW_CTL);
	writel(1, sv + SV_SW_CTL);
	if (readl_poll_timeout_atomic(sv + SV_SW_CTL, v, v & 0x2, 1, 100000))
		dev_warn(jc->dev, "camsv reset timeout (sw_ctl %08x)\n", v);
	writel(0x100, sv + SV_FBC_IMGO_CTL1);
	writel(0, sv + SV_SW_CTL);
}

/* seninf interface "intf" -> seninf mux 0 -> cam mux "cam_mux" */
static void jcam_route(struct jcam *jc, int intf, int cam_mux, u32 w, u32 h, u32 dt, int pix)
{
	void __iomem *base = jc->seninf;
	void __iomem *mux = base + SENINF_IF_MUX(0);
	void __iomem *cm = base + SENINF_CAM_MUX_BASE;
	void __iomem *opt = cm + SENINF_CAM_MUX0_OPT + 4 * cam_mux;
	void __iomem *chk = cm + SENINF_CAM_MUX0_CHK_CTL_0 + 0x10 * cam_mux;
	void __iomem *ctl = cm + SENINF_CAM_MUX_CTRL_0 + 4 * (cam_mux / 4);
	int sh = 8 * (cam_mux % 4);

	SENINF_BITS(mux, SENINF_MUX_CTRL_0, SENINF_MUX_EN, 1);
	SENINF_BITS(mux, SENINF_MUX_CTRL_1, RG_SENINF_MUX_SRC_SEL, MUX_SRC_MIPI);
	SENINF_BITS(mux, SENINF_MUX_CTRL_1, RG_SENINF_MUX_PIX_MODE_SEL, pix);
	SENINF_BITS(mux, SENINF_MUX_OPT, RG_SENINF_MUX_HSYNC_POL, 0);
	SENINF_BITS(mux, SENINF_MUX_OPT, RG_SENINF_MUX_VSYNC_POL, 0);
	writel(readl(mux + SENINF_MUX_CTRL_0) | 0x6, mux + SENINF_MUX_CTRL_0);
	writel(readl(mux + SENINF_MUX_CTRL_0) & ~0x6, mux + SENINF_MUX_CTRL_0);
	SENINF_BITS(base, SENINF_TOP_MUX_CTRL_0, RG_SENINF_MUX1_SRC_SEL, intf);

	/* pass only the image data type on virtual channel 0 */
	writel((dt << 16) | 0x3, opt);
	writel(readl(ctl) & ~(0xf << sh), ctl);		/* source: seninf mux 0 */
	writel((readl(chk) & ~0x3) | pix, chk);		/* pixels per clock */
	writel((h << 16) | w, chk + 4);
	writel(0xffffffff, cm + SENINF_CAM_MUX_IRQ_STATUS);
	writel(BIT(cam_mux), cm + SENINF_CAM_MUX_EN);
}

static int jcam_csi_start(struct jcam_path *pa, u32 dt)
{
	struct jcam *jc = pa->jc;
	struct seninf_ctx *ctx = &jc->csi;
	void __iomem *csi2;
	int bpp = 10;

	memset(ctx, 0, sizeof(*ctx));
	ctx->dev = jc->dev;
	mtk_cam_seninf_init_iomem(ctx, jc->seninf, jc->mipi_rx);
	if (mtk_cam_seninf_init_port(ctx, pa->csi_port))
		return -EINVAL;
	ctx->num_data_lanes = pa->lanes;
	ctx->bit_depth = bpp;
	/* the phy code wants a pixel rate; derive it from the link frequency */
	ctx->mipi_pixel_rate = div_u64((u64)pa->link_freq * 2 * pa->lanes, bpp);
	ctx->dphy_settle_delay_dt = SENINF_DPHY_SETTLE_DELAY_DT;
	ctx->cphy_settle_delay_dt = SENINF_CPHY_SETTLE_DELAY_DT;
	ctx->settle_delay_ck = SENINF_SETTLE_DELAY_CK;
	ctx->hs_trail_parameter = SENINF_HS_TRAIL_PARAMETER;

	SENINF_BITS(ctx->reg_if_ctrl[ctx->seninfIdx], SENINF_CSI2_CTRL, SENINF_CSI2_SW_RST, 1);
	udelay(1);
	SENINF_BITS(ctx->reg_if_ctrl[ctx->seninfIdx], SENINF_CSI2_CTRL, SENINF_CSI2_SW_RST, 0);

	csi2 = ctx->reg_if_csi2[ctx->seninfIdx];
	writel(0, csi2 + SENINF_CSI2_CH0_CTRL);
	/* stream 0: data type dt on vc 0, interleaving on */
	writel((dt << 16) | BIT(4) | BIT(0), csi2 + SENINF_CSI2_S0_DI_CTRL);
	SENINF_BITS(csi2, SENINF_CSI2_CH0_CTRL, RG_CSI2_CH0_S0_GRP_EN, 1);
	mtk_cam_seninf_set_csi_mipi(ctx);
	/*
	 * the csi-2 data type of each raw width resets to 0 here, so the
	 * receiver unpacked raw10 as raw8 (low byte only); name them all
	 */
	writel(0x2e2d2c2b, csi2 + SENINF_CSI2_DT0);	/* raw10, 12, 14, 16 */
	SENINF_BITS(csi2, SENINF_CSI2_DT1, RG_CSI2_RAW20_DT, 0x2f);
	writel(0xffffffff, csi2 + SENINF_CSI2_IRQ_STATUS);
	return 0;
}

static void jcam_csi_stop(struct jcam *jc)
{
	struct seninf_ctx *ctx = &jc->csi;

	mtk_cam_seninf_poweroff(ctx);
	SENINF_BITS(ctx->reg_if_ctrl[ctx->seninfIdx], SENINF_CTRL, SENINF_EN, 0);
	SENINF_BITS(jc->seninf + SENINF_IF_MUX(0), SENINF_MUX_CTRL_0, SENINF_MUX_EN, 0);
	writel(0, jc->seninf + SENINF_CAM_MUX_BASE + SENINF_CAM_MUX_EN);
}

static void jcam_camsv_start(struct jcam_path *pa, dma_addr_t addr)
{
	struct jcam *jc = pa->jc;
	void __iomem *sv = jc->camsv;
	const struct jcam_fmt *f = jcam_find_fourcc(pa->fmt.pixelformat);
	u32 w = pa->fmt.width, h = pa->fmt.height;

	jcam_camsv_reset(jc);
	writel(0, sv + SV_TG_SEN_MODE);
	writel(SV_MOD_TG_EN | SV_MOD_PAK_EN | SV_MOD_IMGO_EN, sv + SV_MODULE_EN);
	writel(f->pak | SV_PAK_PIX(pa->pix), sv + SV_PAK);
	writel(SV_PAK_CON_IN_BIT(14) | SV_PAK_CON_DEFAULT, sv + SV_PAK_CON);
	writel(f->fmt_sel, sv + SV_FMT_SEL);
	writel(SV_INT_PASS1_DON | SV_INT_DMA_ERR, sv + SV_INT_EN);
	writel(SV_CLK_TG_DP | SV_CLK_PAK_DP | SV_CLK_IMGO_DP, sv + SV_CLK_EN);
	writel(w << 16, sv + SV_TG_GRAB_PXL);
	writel(h << 16, sv + SV_TG_GRAB_LIN);
	writel(lower_32_bits(addr), sv + SV_IMGO_BASE);
	writel(w * f->bpp - 1, sv + SV_IMGO_XSIZE);
	writel(h - 1, sv + SV_IMGO_YSIZE);
	writel(pa->fmt.bytesperline, sv + SV_IMGO_STRIDE);
	writel(0, sv + SV_FBC_IMGO_CTL1);
	readl(sv + SV_INT_STATUS);
	writel(SV_TG_CMOS_EN | (pa->pix ? SV_TG_DBL_DATA_BUS : 0), sv + SV_TG_SEN_MODE);
	writel(SV_TG_VFDATA_EN, sv + SV_TG_VF_CON);
}

static void jcam_camsv_stop(struct jcam *jc)
{
	writel(0, jc->camsv + SV_INT_EN);
	writel(0, jc->camsv + SV_TG_VF_CON);
	writel(0, jc->camsv + SV_TG_SEN_MODE);
	jcam_camsv_reset(jc);
	writel(0, jc->camsv + SV_MODULE_EN);
	readl(jc->camsv + SV_INT_STATUS);
}

static irqreturn_t jcam_irq(int irq, void *data)
{
	struct jcam *jc = data;
	struct jcam_buf *done = NULL, *next;
	struct jcam_path *pa;
	u32 st = readl(jc->camsv + SV_INT_STATUS);	/* read clears */
	u32 seq = 0;

	if (!st)
		return IRQ_NONE;
	if (st & SV_INT_DMA_ERR) {
		/* a dma error repeats on every clock: count it, then mask it for this stream */
		jc->dma_errs++;
		writel(SV_INT_PASS1_DON, jc->camsv + SV_INT_EN);
	}
	if (!(st & SV_INT_PASS1_DON))
		return IRQ_HANDLED;

	spin_lock(&jc->qlock);
	pa = jc->active;
	if (pa && pa->cur) {
		next = list_first_entry_or_null(&pa->bufs, struct jcam_buf, list);
		if (next) {
			/* the frame just ended: point the dma at the next buffer */
			list_del(&next->list);
			writel(lower_32_bits(vb2_dma_contig_plane_dma_addr(&next->vb.vb2_buf, 0)),
			       jc->camsv + SV_IMGO_BASE);
			done = pa->cur;
			pa->cur = next;
		}
		/* without a free buffer the current one is overwritten (frame dropped) */
		seq = pa->sequence++;
	}
	spin_unlock(&jc->qlock);

	if (done) {
		done->vb.vb2_buf.timestamp = ktime_get_ns();
		done->vb.sequence = seq;
		done->vb.field = V4L2_FIELD_NONE;
		vb2_buffer_done(&done->vb.vb2_buf, VB2_BUF_STATE_DONE);
	}
	return IRQ_HANDLED;
}

/* ------------------------------------------------------------------- power */

static int jcam_runtime_resume(struct device *dev)
{
	struct jcam *jc = dev_get_drvdata(dev);
	int i, ret;

	if (jc->mm_bus) {
		ret = clk_prepare_enable(jc->mm_bus);
		if (ret)
			return ret;
	}
	ret = clk_bulk_prepare_enable(jc->nclks, jc->clks);
	if (ret)
		goto err_mm;
	for (i = 0; i < 2; i++)
		if (jc->larb[i])
			clk_prepare_enable(jc->larb[i]);
	jcam_larb_bypass(jc);
	return 0;

err_mm:
	if (jc->mm_bus)
		clk_disable_unprepare(jc->mm_bus);
	return ret;
}

static int jcam_runtime_suspend(struct device *dev)
{
	struct jcam *jc = dev_get_drvdata(dev);
	int i;

	for (i = 0; i < 2; i++)
		if (jc->larb[i])
			clk_disable_unprepare(jc->larb[i]);
	clk_bulk_disable_unprepare(jc->nclks, jc->clks);
	if (jc->mm_bus)
		clk_disable_unprepare(jc->mm_bus);
	return 0;
}

static const struct dev_pm_ops jcam_pm_ops = {
	RUNTIME_PM_OPS(jcam_runtime_suspend, jcam_runtime_resume, NULL)
};

/* -------------------------------------------------------------------- vb2 */

static int jcam_queue_setup(struct vb2_queue *q, unsigned int *nbufs, unsigned int *nplanes,
			    unsigned int sizes[], struct device *alloc_devs[])
{
	struct jcam_path *pa = vb2_get_drv_priv(q);

	if (*nplanes)
		return sizes[0] < pa->fmt.sizeimage ? -EINVAL : 0;
	*nplanes = 1;
	sizes[0] = pa->fmt.sizeimage;
	return 0;
}

static int jcam_buf_prepare(struct vb2_buffer *vb)
{
	struct jcam_path *pa = vb2_get_drv_priv(vb->vb2_queue);

	if (vb2_plane_size(vb, 0) < pa->fmt.sizeimage)
		return -EINVAL;
	/* camsv takes 32-bit addresses; the larbs bypass the iommu */
	if (upper_32_bits(vb2_dma_contig_plane_dma_addr(vb, 0)))
		return -EINVAL;
	vb2_set_plane_payload(vb, 0, pa->fmt.sizeimage);
	return 0;
}

static void jcam_buf_queue(struct vb2_buffer *vb)
{
	struct jcam_path *pa = vb2_get_drv_priv(vb->vb2_queue);
	struct jcam_buf *buf = container_of(to_vb2_v4l2_buffer(vb), struct jcam_buf, vb);
	unsigned long flags;

	spin_lock_irqsave(&pa->jc->qlock, flags);
	list_add_tail(&buf->list, &pa->bufs);
	spin_unlock_irqrestore(&pa->jc->qlock, flags);
}

static void jcam_return_all(struct jcam_path *pa, enum vb2_buffer_state state)
{
	struct jcam_buf *buf, *tmp;
	unsigned long flags;

	spin_lock_irqsave(&pa->jc->qlock, flags);
	if (pa->cur) {
		vb2_buffer_done(&pa->cur->vb.vb2_buf, state);
		pa->cur = NULL;
	}
	list_for_each_entry_safe(buf, tmp, &pa->bufs, list) {
		list_del(&buf->list);
		vb2_buffer_done(&buf->vb.vb2_buf, state);
	}
	spin_unlock_irqrestore(&pa->jc->qlock, flags);
}

static int jcam_sensor_check(struct jcam_path *pa, u32 *dt)
{
	struct v4l2_subdev_format sfmt = {
		.which = V4L2_SUBDEV_FORMAT_ACTIVE,
		.pad = 0,
	};
	const struct jcam_fmt *f = jcam_find_fourcc(pa->fmt.pixelformat);
	struct v4l2_subdev_state *state;
	int ret;

	state = v4l2_subdev_lock_and_get_active_state(pa->sensor);
	ret = v4l2_subdev_call(pa->sensor, pad, get_fmt, state, &sfmt);
	v4l2_subdev_unlock_state(state);
	if (ret)
		return ret;
	if (sfmt.format.width != pa->fmt.width || sfmt.format.height != pa->fmt.height ||
	    !f || sfmt.format.code != f->code) {
		dev_dbg(pa->jc->dev, "sensor %ux%u %04x vs video %ux%u %.4s\n",
			sfmt.format.width, sfmt.format.height, sfmt.format.code,
			pa->fmt.width, pa->fmt.height, (char *)&pa->fmt.pixelformat);
		return -EPIPE;
	}
	*dt = f->dt;
	return 0;
}

static int jcam_start_streaming(struct vb2_queue *q, unsigned int count)
{
	struct jcam_path *pa = vb2_get_drv_priv(q);
	struct jcam *jc = pa->jc;
	struct v4l2_ctrl *ctrl;
	struct jcam_buf *first;
	unsigned long flags;
	u32 dt;
	int ret;

	if (!pa->sensor) {
		ret = -ENODEV;
		goto err_return;
	}
	ret = jcam_sensor_check(pa, &dt);
	if (ret)
		goto err_return;

	ctrl = v4l2_ctrl_find(pa->sensor->ctrl_handler, V4L2_CID_LINK_FREQ);
	if (ctrl) {
		struct v4l2_querymenu qm = { .id = V4L2_CID_LINK_FREQ,
					     .index = v4l2_ctrl_g_ctrl(ctrl) };

		if (!v4l2_querymenu(pa->sensor->ctrl_handler, &qm))
			pa->link_freq = qm.value;
	}

	/* one camera at a time: they share the receiver and camsv2 */
	spin_lock_irqsave(&jc->qlock, flags);
	if (jc->active) {
		spin_unlock_irqrestore(&jc->qlock, flags);
		ret = -EBUSY;
		goto err_return;
	}
	first = list_first_entry(&pa->bufs, struct jcam_buf, list);
	list_del(&first->list);
	pa->cur = first;
	pa->sequence = 0;
	jc->dma_errs = 0;
	jc->active = pa;
	spin_unlock_irqrestore(&jc->qlock, flags);

	ret = video_device_pipeline_alloc_start(&pa->vdev);
	if (ret)
		goto err_active;

	ret = pm_runtime_resume_and_get(jc->dev);
	if (ret)
		goto err_pipe;

	ret = jcam_csi_start(pa, dt);
	if (ret)
		goto err_pm;
	/*
	 * the seninf clock runs at 312 mhz (above that the camsv side fails,
	 * checked on the phone): links faster than that move two pixels per clock
	 */
	pa->pix = div_u64((u64)pa->link_freq * 2 * pa->lanes, 10) > 300000000 ? 1 : 0;
	jcam_route(jc, jc->csi.seninfIdx, CAMSV2_CAM_MUX, pa->fmt.width, pa->fmt.height, dt, pa->pix);
	jcam_camsv_start(pa, vb2_dma_contig_plane_dma_addr(&first->vb.vb2_buf, 0));

	ret = v4l2_subdev_enable_streams(pa->sensor, 0, BIT(0));
	if (ret)
		goto err_hw;
	return 0;

err_hw:
	jcam_camsv_stop(jc);
	synchronize_irq(jc->irq);
	jcam_csi_stop(jc);
err_pm:
	pm_runtime_put(jc->dev);
err_pipe:
	video_device_pipeline_stop(&pa->vdev);
err_active:
	spin_lock_irqsave(&jc->qlock, flags);
	jc->active = NULL;
	spin_unlock_irqrestore(&jc->qlock, flags);
err_return:
	jcam_return_all(pa, VB2_BUF_STATE_QUEUED);
	return ret;
}

static void jcam_stop_streaming(struct vb2_queue *q)
{
	struct jcam_path *pa = vb2_get_drv_priv(q);
	struct jcam *jc = pa->jc;
	unsigned long flags;

	v4l2_subdev_disable_streams(pa->sensor, 0, BIT(0));
	jcam_camsv_stop(jc);
	synchronize_irq(jc->irq);
	spin_lock_irqsave(&jc->qlock, flags);
	jc->active = NULL;
	spin_unlock_irqrestore(&jc->qlock, flags);
	jcam_csi_stop(jc);
	pm_runtime_put(jc->dev);
	video_device_pipeline_stop(&pa->vdev);
	jcam_return_all(pa, VB2_BUF_STATE_ERROR);
	if (jc->dma_errs)
		dev_dbg(jc->dev, "%u dma error interrupts\n", jc->dma_errs);
}

static const struct vb2_ops jcam_vb2_ops = {
	.queue_setup = jcam_queue_setup,
	.buf_prepare = jcam_buf_prepare,
	.buf_queue = jcam_buf_queue,
	.start_streaming = jcam_start_streaming,
	.stop_streaming = jcam_stop_streaming,
};

/* ------------------------------------------------------------------ v4l2 */

static int jcam_querycap(struct file *file, void *fh, struct v4l2_capability *cap)
{
	strscpy(cap->driver, "jelly-cam", sizeof(cap->driver));
	struct jcam_path *pa = video_drvdata(file);

	snprintf(cap->card, sizeof(cap->card), "Jelly Star %s camera", pa->name);
	return 0;
}

static int jcam_enum_fmt(struct file *file, void *fh, struct v4l2_fmtdesc *f)
{
	int i, n = 0;

	for (i = 0; i < ARRAY_SIZE(jcam_formats); i++) {
		if (f->mbus_code && jcam_formats[i].code != f->mbus_code)
			continue;
		if (n++ == f->index) {
			f->pixelformat = jcam_formats[i].fourcc;
			return 0;
		}
	}
	return -EINVAL;
}

static int jcam_g_fmt(struct file *file, void *fh, struct v4l2_format *f)
{
	struct jcam_path *pa = video_drvdata(file);

	f->fmt.pix = pa->fmt;
	return 0;
}

static int jcam_try_fmt(struct file *file, void *fh, struct v4l2_format *f)
{
	jcam_fill_fmt(&f->fmt.pix);
	return 0;
}

static int jcam_s_fmt(struct file *file, void *fh, struct v4l2_format *f)
{
	struct jcam_path *pa = video_drvdata(file);

	if (vb2_is_busy(&pa->queue))
		return -EBUSY;
	jcam_fill_fmt(&f->fmt.pix);
	pa->fmt = f->fmt.pix;
	return 0;
}

static int jcam_enum_framesizes(struct file *file, void *fh, struct v4l2_frmsizeenum *fs)
{
	if (fs->index || !jcam_find_fourcc(fs->pixel_format))
		return -EINVAL;
	fs->type = V4L2_FRMSIZE_TYPE_STEPWISE;
	fs->stepwise.min_width = JCAM_MIN_W;
	fs->stepwise.max_width = JCAM_MAX_W;
	fs->stepwise.step_width = 2;
	fs->stepwise.min_height = JCAM_MIN_H;
	fs->stepwise.max_height = JCAM_MAX_H;
	fs->stepwise.step_height = 2;
	return 0;
}

static const struct v4l2_ioctl_ops jcam_ioctl_ops = {
	.vidioc_querycap = jcam_querycap,
	.vidioc_enum_fmt_vid_cap = jcam_enum_fmt,
	.vidioc_g_fmt_vid_cap = jcam_g_fmt,
	.vidioc_try_fmt_vid_cap = jcam_try_fmt,
	.vidioc_s_fmt_vid_cap = jcam_s_fmt,
	.vidioc_enum_framesizes = jcam_enum_framesizes,
	.vidioc_reqbufs = vb2_ioctl_reqbufs,
	.vidioc_create_bufs = vb2_ioctl_create_bufs,
	.vidioc_prepare_buf = vb2_ioctl_prepare_buf,
	.vidioc_querybuf = vb2_ioctl_querybuf,
	.vidioc_qbuf = vb2_ioctl_qbuf,
	.vidioc_dqbuf = vb2_ioctl_dqbuf,
	.vidioc_expbuf = vb2_ioctl_expbuf,
	.vidioc_streamon = vb2_ioctl_streamon,
	.vidioc_streamoff = vb2_ioctl_streamoff,
	.vidioc_subscribe_event = v4l2_ctrl_subscribe_event,
	.vidioc_unsubscribe_event = v4l2_event_unsubscribe,
};

static const struct v4l2_file_operations jcam_fops = {
	.owner = THIS_MODULE,
	.open = v4l2_fh_open,
	.release = vb2_fop_release,
	.unlocked_ioctl = video_ioctl2,
	.mmap = vb2_fop_mmap,
	.poll = vb2_fop_poll,
};

static int jcam_link_validate(struct media_link *link)
{
	/* the format check runs at stream start against the sensor */
	return 0;
}

static const struct media_entity_operations jcam_entity_ops = {
	.link_validate = jcam_link_validate,
};

static int jcam_video_register(struct jcam_path *pa)
{
	struct jcam *jc = pa->jc;
	struct video_device *vdev = &pa->vdev;
	struct vb2_queue *q = &pa->queue;
	int ret;

	mutex_init(&pa->lock);
	INIT_LIST_HEAD(&pa->bufs);

	pa->fmt.pixelformat = V4L2_PIX_FMT_SRGGB10;
	pa->fmt.width = 640;
	pa->fmt.height = 480;
	jcam_fill_fmt(&pa->fmt);

	q->type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	q->io_modes = VB2_MMAP | VB2_DMABUF;
	q->drv_priv = pa;
	q->buf_struct_size = sizeof(struct jcam_buf);
	q->ops = &jcam_vb2_ops;
	q->mem_ops = &vb2_dma_contig_memops;
	q->timestamp_flags = V4L2_BUF_FLAG_TIMESTAMP_MONOTONIC;
	q->lock = &pa->lock;
	q->min_queued_buffers = 2;
	q->dev = jc->dev;
	ret = vb2_queue_init(q);
	if (ret)
		return ret;

	pa->pad.flags = MEDIA_PAD_FL_SINK | MEDIA_PAD_FL_MUST_CONNECT;
	vdev->entity.ops = &jcam_entity_ops;
	ret = media_entity_pads_init(&vdev->entity, 1, &pa->pad);
	if (ret)
		return ret;

	snprintf(vdev->name, sizeof(vdev->name), "jelly-cam %s", pa->name);
	vdev->fops = &jcam_fops;
	vdev->ioctl_ops = &jcam_ioctl_ops;
	vdev->v4l2_dev = &jc->v4l2_dev;
	vdev->queue = q;
	vdev->lock = &pa->lock;
	vdev->release = video_device_release_empty;
	vdev->device_caps = V4L2_CAP_VIDEO_CAPTURE | V4L2_CAP_STREAMING | V4L2_CAP_IO_MC;
	vdev->vfl_dir = VFL_DIR_RX;
	video_set_drvdata(vdev, pa);
	return video_register_device(vdev, VFL_TYPE_VIDEO, -1);
}

static struct jcam_path *jcam_path_of(struct jcam *jc, struct v4l2_subdev *sd)
{
	int i;

	for (i = 0; i < jc->npaths; i++)
		if (sd->fwnode == of_fwnode_handle(jc->path[i].np))
			return &jc->path[i];
	return NULL;
}

static int jcam_nf_bound(struct v4l2_async_notifier *nf, struct v4l2_subdev *sd,
			 struct v4l2_async_connection *asc)
{
	struct jcam *jc = container_of(nf, struct jcam, nf);
	struct jcam_path *pa = jcam_path_of(jc, sd);
	int pad, ret;

	if (!pa)
		return -EINVAL;
	pad = media_entity_get_fwnode_pad(&sd->entity, sd->fwnode, MEDIA_PAD_FL_SOURCE);
	if (pad < 0)
		pad = 0;
	ret = media_create_pad_link(&sd->entity, pad, &pa->vdev.entity, 0,
				    MEDIA_LNK_FL_ENABLED | MEDIA_LNK_FL_IMMUTABLE);
	if (ret)
		return ret;
	pa->sensor = sd;
	dev_info(jc->dev, "%s sensor %s bound\n", pa->name, sd->name);
	/* each sensor gets its node as it binds: one missing must not hide the other */
	return v4l2_device_register_subdev_nodes(&jc->v4l2_dev);
}

static void jcam_nf_unbind(struct v4l2_async_notifier *nf, struct v4l2_subdev *sd,
			   struct v4l2_async_connection *asc)
{
	struct jcam *jc = container_of(nf, struct jcam, nf);
	struct jcam_path *pa = jcam_path_of(jc, sd);

	if (pa)
		pa->sensor = NULL;
}

static int jcam_nf_complete(struct v4l2_async_notifier *nf)
{
	return 0;
}

static const struct v4l2_async_notifier_operations jcam_nf_ops = {
	.bound = jcam_nf_bound,
	.unbind = jcam_nf_unbind,
	.complete = jcam_nf_complete,
};

/* the cameras, by sensor: name and csi port */
static const struct {
	const char *compat;
	const char *name;
	int port;
} jcam_sensors[] = {
	{ "sony,imx219", "front", CSI_PORT_0 },
	{ "samsung,s5kgm2", "main", CSI_PORT_1 },
};

/* the sensor endpoint gives the lane count and link frequency */
static int jcam_parse_sensor(struct jcam_path *pa, struct device_node *np)
{
	struct v4l2_fwnode_endpoint ep = { .bus_type = V4L2_MBUS_CSI2_DPHY };
	struct fwnode_handle *epn;
	int ret;

	epn = fwnode_graph_get_next_endpoint(of_fwnode_handle(np), NULL);
	if (!epn)
		return -EINVAL;
	ret = v4l2_fwnode_endpoint_alloc_parse(epn, &ep);
	fwnode_handle_put(epn);
	if (ret)
		return ret;
	pa->lanes = ep.bus.mipi_csi2.num_data_lanes;
	pa->link_freq = ep.nr_of_link_frequencies ? ep.link_frequencies[0] : 456000000;
	v4l2_fwnode_endpoint_free(&ep);
	return 0;
}

static void jcam_put_paths(struct jcam *jc)
{
	int i;

	for (i = 0; i < jc->npaths; i++) {
		if (video_is_registered(&jc->path[i].vdev))
			video_unregister_device(&jc->path[i].vdev);
		of_node_put(jc->path[i].np);
	}
}

static int jcam_v4l2_init(struct jcam *jc)
{
	struct v4l2_async_connection *asc;
	struct device_node *np;
	int i, ret;

	jc->mdev.dev = jc->dev;
	strscpy(jc->mdev.model, "Jelly Star camera", sizeof(jc->mdev.model));
	media_device_init(&jc->mdev);
	jc->v4l2_dev.mdev = &jc->mdev;
	ret = v4l2_device_register(jc->dev, &jc->v4l2_dev);
	if (ret)
		goto err_mdev;
	v4l2_async_nf_init(&jc->nf, &jc->v4l2_dev);
	jc->nf.ops = &jcam_nf_ops;

	for (i = 0; i < ARRAY_SIZE(jcam_sensors); i++) {
		struct jcam_path *pa = &jc->path[jc->npaths];

		np = of_find_compatible_node(NULL, NULL, jcam_sensors[i].compat);
		if (!np || !of_device_is_available(np)) {
			of_node_put(np);
			continue;
		}
		pa->jc = jc;
		pa->np = np;
		pa->name = jcam_sensors[i].name;
		pa->csi_port = jcam_sensors[i].port;
		jc->npaths++;
		ret = jcam_parse_sensor(pa, np);
		if (!ret)
			ret = jcam_video_register(pa);
		if (ret)
			goto err_paths;
		asc = v4l2_async_nf_add_fwnode(&jc->nf, of_fwnode_handle(np),
					       struct v4l2_async_connection);
		if (IS_ERR(asc)) {
			ret = PTR_ERR(asc);
			goto err_paths;
		}
		dev_info(jc->dev, "%s camera: %s, csi port %d, %d lanes\n",
			 pa->name, video_device_node_name(&pa->vdev), pa->csi_port, pa->lanes);
	}
	if (!jc->npaths) {
		ret = -ENODEV;
		goto err_paths;
	}

	ret = v4l2_async_nf_register(&jc->nf);
	if (ret)
		goto err_paths;

	ret = media_device_register(&jc->mdev);
	if (ret)
		goto err_nf_unreg;
	return 0;

err_nf_unreg:
	v4l2_async_nf_unregister(&jc->nf);
err_paths:
	v4l2_async_nf_cleanup(&jc->nf);
	jcam_put_paths(jc);
	v4l2_device_unregister(&jc->v4l2_dev);
err_mdev:
	media_device_cleanup(&jc->mdev);
	return ret;
}

static void jcam_v4l2_cleanup(struct jcam *jc)
{
	media_device_unregister(&jc->mdev);
	v4l2_async_nf_unregister(&jc->nf);
	v4l2_async_nf_cleanup(&jc->nf);
	jcam_put_paths(jc);
	v4l2_device_unregister(&jc->v4l2_dev);
	media_device_cleanup(&jc->mdev);
}

/* ------------------------------------------------------------------ probe */

static struct clk *jcam_provider_clk(const char *compat, int id)
{
	struct of_phandle_args args = { .args_count = 1, .args = { id } };
	struct clk *c;

	args.np = of_find_compatible_node(NULL, NULL, compat);
	if (!args.np)
		return NULL;
	c = of_clk_get_from_provider(&args);
	of_node_put(args.np);
	return IS_ERR(c) ? NULL : c;
}

/* the dt does not carry the camsv2 interrupt yet: map the stock one */
static int jcam_get_irq(struct platform_device *pdev)
{
	struct irq_fwspec spec = {
		.param_count = 3,
		.param = { 0 /* spi */, CAMSV2_IRQ_SPI, IRQ_TYPE_LEVEL_HIGH },
	};
	struct device_node *gic;
	int irq;

	irq = platform_get_irq_optional(pdev, 0);
	if (irq > 0)
		return irq;
	gic = of_find_compatible_node(NULL, NULL, "arm,gic-v3");
	if (!gic)
		return -ENODEV;
	spec.fwnode = of_fwnode_handle(gic);
	irq = irq_create_fwspec_mapping(&spec);
	of_node_put(gic);
	return irq ? irq : -EINVAL;
}

/*
 * the block reaches memory through the display's smi_common, and without an iommu nothing else
 * keeps its clocks running while the display is idle (the bootloader's clocks used to, with
 * clk_ignore_unused). link to the "mediatek,smi" node: it is resumed whenever this device is.
 */
static int jcam_link_smi(struct device *dev)
{
	struct device_node *np = of_parse_phandle(dev->of_node, "mediatek,smi", 0);
	struct platform_device *smi;
	struct device_link *link;

	if (!np)
		return 0;
	smi = of_find_device_by_node(np);
	of_node_put(np);
	if (!smi || !smi->dev.driver) {
		if (smi)
			put_device(&smi->dev);
		return -EPROBE_DEFER;
	}
	link = device_link_add(dev, &smi->dev, DL_FLAG_PM_RUNTIME | DL_FLAG_AUTOREMOVE_CONSUMER);
	put_device(&smi->dev);
	return link ? 0 : -EINVAL;
}

static int jcam_probe(struct platform_device *pdev)
{
	struct device *dev = &pdev->dev;
	struct jcam *jc;
	int i, ret;

	jc = devm_kzalloc(dev, sizeof(*jc), GFP_KERNEL);
	if (!jc)
		return -ENOMEM;
	jc->dev = dev;
	platform_set_drvdata(pdev, jc);
	spin_lock_init(&jc->qlock);

	for (i = 0; i < MAX_WIN; i++) {
		struct resource *r = platform_get_resource(pdev, IORESOURCE_MEM, i);
		const char *name;

		if (!r)
			break;
		if (of_property_read_string_index(dev->of_node, "reg-names", i, &name))
			name = devm_kasprintf(dev, GFP_KERNEL, "win%d", i);
		jc->win[i].base = devm_ioremap(dev, r->start, resource_size(r));
		if (!jc->win[i].base)
			return -ENOMEM;
		jc->win[i].name = name;
		jc->win[i].phys = r->start;
		jc->win[i].size = resource_size(r);
		if (!strcmp(name, "seninf"))
			jc->seninf = jc->win[i].base;
		else if (!strcmp(name, "mipi-rx"))
			jc->mipi_rx = jc->win[i].base;
		else if (!strcmp(name, "camsys"))
			jc->camsys = jc->win[i].base;
		else if (!strcmp(name, "camsv2"))
			jc->camsv = jc->win[i].base;
		jc->nwin++;
	}
	if (!jc->seninf || !jc->mipi_rx || !jc->camsv || !jc->camsys)
		return dev_err_probe(dev, -EINVAL, "need seninf, mipi-rx, camsv2, camsys\n");

	ret = devm_clk_bulk_get_all(dev, &jc->clks);
	if (ret < 0)
		return dev_err_probe(dev, ret, "clocks\n");
	jc->nclks = ret;

	/* the camera block sits behind the multimedia bus (disp_sel) */
	jc->mm_bus = jcam_provider_clk("mediatek,mt6789-topckgen", 99 /* disp_sel */);
	if (!jc->mm_bus)
		dev_warn(dev, "no disp_sel: camsys registers may read garbage\n");
	/* smi larb13/14 carry camsv dma (not in the dt clock list yet) */
	for (i = 0; i < 2; i++)
		jc->larb[i] = jcam_provider_clk("mediatek,mt6789-camsys", i);

	ret = dma_set_mask_and_coherent(dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;

	jc->irq = jcam_get_irq(pdev);
	if (jc->irq < 0)
		return dev_err_probe(dev, jc->irq, "irq\n");
	ret = devm_request_irq(dev, jc->irq, jcam_irq, 0, "jelly-cam", jc);
	if (ret)
		return dev_err_probe(dev, ret, "request irq %d\n", jc->irq);

	ret = jcam_link_smi(dev);
	if (ret)
		return dev_err_probe(dev, ret, "smi link\n");

	pm_runtime_enable(dev);

	/* quiet camsv2 before anything can raise its interrupt */
	ret = pm_runtime_resume_and_get(dev);
	if (!ret) {
		jcam_camsv_stop(jc);
		pm_runtime_put_sync(dev);
	}

	ret = jcam_v4l2_init(jc);
	if (ret) {
		pm_runtime_disable(dev);
		return dev_err_probe(dev, ret, "v4l2\n");
	}

	jc->dir = debugfs_create_dir("jelly-cam", NULL);
	for (i = 0; i < jc->nwin; i++)
		debugfs_create_file(jc->win[i].name, 0400, jc->dir, &jc->win[i], &jcam_win_fops);
	debugfs_create_u32("dma_errors", 0400, jc->dir, &jc->dma_errs);

	return 0;
}

static void jcam_remove(struct platform_device *pdev)
{
	struct jcam *jc = platform_get_drvdata(pdev);
	int i;

	debugfs_remove_recursive(jc->dir);
	jcam_v4l2_cleanup(jc);
	pm_runtime_disable(&pdev->dev);
	for (i = 0; i < 2; i++)
		if (jc->larb[i])
			clk_put(jc->larb[i]);
	if (jc->mm_bus)
		clk_put(jc->mm_bus);
}

static const struct of_device_id jcam_of[] = {
	{ .compatible = "jelly,mt6789-camera" },
	{ .compatible = "jelly,mt6789-camprobe" },
	{ }
};
MODULE_DEVICE_TABLE(of, jcam_of);

static struct platform_driver jcam_driver = {
	.probe = jcam_probe,
	.remove = jcam_remove,
	.driver = {
		.name = "jelly-cam",
		.of_match_table = jcam_of,
		.pm = pm_ptr(&jcam_pm_ops),
	},
};
module_platform_driver(jcam_driver);

MODULE_DESCRIPTION("Jelly Star camera capture (MT6789 seninf + camsv)");
MODULE_LICENSE("GPL");
