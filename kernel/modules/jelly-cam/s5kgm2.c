// SPDX-License-Identifier: GPL-2.0
/*
 * samsung s5kgm2 (isocell gm2, 48 mp) v4l2 sensor driver
 *
 * the jelly star's main camera. 4-lane mipi csi-2, raw10. the sensor's
 * full 8000x6000 array is a quad-bayer (4-cell) one; both modes here bin it
 * 2x2, which gives an ordinary bayer image:
 *   - 4000x3000 (full field of view)
 *   - 1984x1112 (cropped to 16:9, for fast video)
 *
 * the register sequences come from mediatek's gpl imgsensor driver (see
 * s5kgm2_regs.h). they assume a 26 mhz mclk; at the jelly star's 24 mhz
 * every rate scales by 24/26, which the driver accounts for.
 *
 * registers (smia style): 0x0100 mode select, 0x0101 orientation,
 * 0x0202 coarse integration time (lines), 0x0204 analogue gain
 * (32 = 1x), 0x0340 frame length (lines), 0x0342 line length (pclk),
 * 0x0600 test pattern.
 *
 * the lens actuator, a dongwoon dw9800w at 0x0c on the same bus, is powered
 * from the sensor's rails (it only answers while the sensor is on), so this
 * driver runs it too and offers V4L2_CID_FOCUS_ABSOLUTE on the sensor subdev.
 * dw9800w registers: 0x00 id (0xf2), 0x02 control (1 shutdown, 0 standby,
 * 2 active with ringing control), 0x03/0x04 10-bit position, 0x06 mode,
 * 0x07 vcm frequency. init sequence from mediatek's gpl DW9800WAF.c.
 */
#include <linux/clk.h>
#include <linux/delay.h>
#include <linux/gpio/consumer.h>
#include <linux/i2c.h>
#include <linux/module.h>
#include <linux/pm_runtime.h>
#include <linux/regulator/consumer.h>
#include <media/v4l2-cci.h>
#include <media/v4l2-ctrls.h>
#include <media/v4l2-device.h>
#include <media/v4l2-fwnode.h>
#include <media/v4l2-mediabus.h>
#include <media/v4l2-subdev.h>

#include "s5kgm2_regs.h"

#define S5KGM2_REG_CHIP_ID		CCI_REG16(0x0000)
#define  S5KGM2_CHIP_ID			0x08d2
#define S5KGM2_REG_MODE_SELECT		CCI_REG16(0x0100)
#define  S5KGM2_MODE_STANDBY		0x0000
#define  S5KGM2_MODE_STREAMING		0x0100
#define S5KGM2_REG_EXPOSURE		CCI_REG16(0x0202)
#define S5KGM2_REG_ANALOG_GAIN		CCI_REG16(0x0204)
#define S5KGM2_REG_FRAME_LENGTH		CCI_REG16(0x0340)
#define S5KGM2_REG_TEST_PATTERN		CCI_REG16(0x0600)
#define S5KGM2_REG_TEMP_EN		CCI_REG8(0x0138)
/* page select and soft reset before the init sequence */
#define S5KGM2_REG_PAGE			CCI_REG16(0xfcfc)
#define S5KGM2_REG_RESET		CCI_REG16(0x6010)

#define S5KGM2_NATIVE_WIDTH		8000
#define S5KGM2_NATIVE_HEIGHT		6000

#define S5KGM2_EXPOSURE_MIN		8
#define S5KGM2_EXPOSURE_MARGIN		10
#define S5KGM2_FLL_MAX			0xffff
#define S5KGM2_GAIN_MIN			32	/* 1x */
#define S5KGM2_GAIN_MAX			1024	/* 32x */
#define S5KGM2_GAIN_DEFAULT		64

/* the tables' rates are for this mclk */
#define S5KGM2_MCLK_REF			26000000
/* 540.8 mpixel/s of raw10 over 4 lanes at the reference mclk */
#define S5KGM2_LINK_FREQ_REF		676000000ULL

static const char * const s5kgm2_supply_names[] = {
	"vio",		/* 1.8 v io */
	"vana",		/* 2.8 v analogue */
	"vdig",		/* core */
};

struct s5kgm2_mode {
	u32 width, height;
	u32 line_length;	/* pixel clocks */
	u32 frame_length;	/* lines, the minimum */
	u64 pixel_rate_ref;	/* at the reference mclk */
	struct v4l2_rect crop;	/* in the native array */
	const struct cci_reg_sequence *regs;
	unsigned int nregs;
};

static const struct s5kgm2_mode s5kgm2_modes[] = {
	{
		.width = 4000, .height = 3000,
		.line_length = 9984, .frame_length = 3186,
		.pixel_rate_ref = 962000000,
		.crop = { 0, 0, 8000, 6000 },
		.regs = s5kgm2_pre_regs, .nregs = ARRAY_SIZE(s5kgm2_pre_regs),
	},
	{
		.width = 1984, .height = 1112,
		.line_length = 4224, .frame_length = 1264,
		.pixel_rate_ref = 641330000,
		.crop = { 32, 776, 7936, 4448 },
		.regs = s5kgm2_hs_regs, .nregs = ARRAY_SIZE(s5kgm2_hs_regs),
	},
};

static const char * const s5kgm2_test_pattern_menu[] = {
	"Disabled",
	"Solid Colour",
	"Colour Bars",
	"Fade to Grey Colour Bars",
	"PN9",
};

/* bayer order of the binned output (the 4-cell pattern starts on gr) */
#define S5KGM2_MBUS_CODE		MEDIA_BUS_FMT_SGRBG10_1X10

struct s5kgm2 {
	struct device *dev;
	struct v4l2_subdev sd;
	struct media_pad pad;
	struct regmap *regmap;
	struct clk *mclk;
	u32 mclk_rate;
	struct regulator_bulk_data supplies[ARRAY_SIZE(s5kgm2_supply_names)];
	struct gpio_desc *reset;
	struct gpio_desc *pwdn;

	struct v4l2_ctrl_handler ctrls;
	struct v4l2_ctrl *pixel_rate;
	struct v4l2_ctrl *link_freq;
	struct v4l2_ctrl *hblank;
	struct v4l2_ctrl *vblank;
	struct v4l2_ctrl *exposure;
	struct v4l2_ctrl *focus;
	s64 link_freq_menu[1];

	struct i2c_client *lens;	/* dw9800w, null if absent */
	bool lens_ready;
};

static inline struct s5kgm2 *to_s5kgm2(struct v4l2_subdev *sd)
{
	return container_of(sd, struct s5kgm2, sd);
}

/* ------------------------------------------------------------------ lens */

#define DW9800W_ADDR		0x0c
#define DW9800W_ID		0xf2
#define DW9800W_REG_ID		0x00
#define DW9800W_REG_CONTROL	0x02
#define DW9800W_REG_POS_MSB	0x03
#define DW9800W_REG_POS_LSB	0x04
#define DW9800W_REG_MODE	0x06
#define DW9800W_REG_FREQ	0x07
#define DW9800W_POS_MAX		1023
#define DW9800W_PARK_STEP	64

static int s5kgm2_lens_pos(struct s5kgm2 *s, int pos)
{
	int ret;

	ret = i2c_smbus_write_byte_data(s->lens, DW9800W_REG_POS_MSB, (pos >> 8) & 3);
	if (!ret)
		ret = i2c_smbus_write_byte_data(s->lens, DW9800W_REG_POS_LSB, pos & 0xff);
	return ret;
}

/* wake the actuator; called with the sensor powered */
static void s5kgm2_lens_init(struct s5kgm2 *s)
{
	int ret;

	s->lens_ready = false;
	if (!s->lens)
		return;
	ret = i2c_smbus_write_byte_data(s->lens, DW9800W_REG_CONTROL, 0x01);
	usleep_range(1000, 1500);
	if (!ret)
		ret = i2c_smbus_write_byte_data(s->lens, DW9800W_REG_CONTROL, 0x00);
	usleep_range(1000, 1500);
	if (!ret)
		ret = i2c_smbus_write_byte_data(s->lens, DW9800W_REG_CONTROL, 0x02);
	if (!ret)
		ret = i2c_smbus_write_byte_data(s->lens, DW9800W_REG_MODE, 0x40);
	if (!ret)
		ret = i2c_smbus_write_byte_data(s->lens, DW9800W_REG_FREQ, 0x60);
	if (ret) {
		dev_warn_once(s->dev, "lens actuator init failed: %d\n", ret);
		return;
	}
	s->lens_ready = true;
}

/* walk the lens back to rest before power goes, so it does not click */
static void s5kgm2_lens_park(struct s5kgm2 *s)
{
	int pos = s->focus ? s->focus->val : 0;

	if (!s->lens_ready)
		return;
	while (pos > 0) {
		pos = max(pos - DW9800W_PARK_STEP, 0);
		if (s5kgm2_lens_pos(s, pos))
			break;
		usleep_range(1000, 1500);
	}
	i2c_smbus_write_byte_data(s->lens, DW9800W_REG_CONTROL, 0x01);
	s->lens_ready = false;
}

static u64 s5kgm2_scale(struct s5kgm2 *s, u64 ref)
{
	return div_u64(ref * s->mclk_rate, S5KGM2_MCLK_REF);
}

static const struct s5kgm2_mode *s5kgm2_mode_of(const struct v4l2_mbus_framefmt *fmt)
{
	return v4l2_find_nearest_size(s5kgm2_modes, ARRAY_SIZE(s5kgm2_modes),
				      width, height, fmt->width, fmt->height);
}

/* ------------------------------------------------------------------ controls */

static int s5kgm2_set_ctrl(struct v4l2_ctrl *ctrl)
{
	struct s5kgm2 *s = container_of(ctrl->handler, struct s5kgm2, ctrls);
	struct v4l2_subdev_state *state = v4l2_subdev_get_locked_active_state(&s->sd);
	const struct v4l2_mbus_framefmt *fmt = v4l2_subdev_state_get_format(state, 0);
	int ret = 0;

	if (ctrl->id == V4L2_CID_VBLANK) {
		int max = fmt->height + ctrl->val - S5KGM2_EXPOSURE_MARGIN;

		__v4l2_ctrl_modify_range(s->exposure, S5KGM2_EXPOSURE_MIN, max, 1,
					 min(s->exposure->val, max));
	}

	if (!pm_runtime_get_if_in_use(s->dev))
		return 0;

	switch (ctrl->id) {
	case V4L2_CID_EXPOSURE:
		cci_write(s->regmap, S5KGM2_REG_EXPOSURE, ctrl->val, &ret);
		break;
	case V4L2_CID_ANALOGUE_GAIN:
		cci_write(s->regmap, S5KGM2_REG_ANALOG_GAIN, ctrl->val, &ret);
		break;
	case V4L2_CID_VBLANK:
		cci_write(s->regmap, S5KGM2_REG_FRAME_LENGTH, fmt->height + ctrl->val, &ret);
		break;
	case V4L2_CID_TEST_PATTERN:
		cci_write(s->regmap, S5KGM2_REG_TEST_PATTERN, ctrl->val, &ret);
		break;
	case V4L2_CID_FOCUS_ABSOLUTE:
		if (s->lens_ready)
			ret = s5kgm2_lens_pos(s, ctrl->val);
		break;
	default:
		ret = -EINVAL;
	}

	pm_runtime_put(s->dev);
	return ret;
}

static const struct v4l2_ctrl_ops s5kgm2_ctrl_ops = {
	.s_ctrl = s5kgm2_set_ctrl,
};

/* blanking, pixel rate and exposure limits for a mode */
static void s5kgm2_update_limits(struct s5kgm2 *s, const struct s5kgm2_mode *m)
{
	int vbl = m->frame_length - m->height;
	int hbl = m->line_length - m->width;

	__v4l2_ctrl_s_ctrl_int64(s->pixel_rate, s5kgm2_scale(s, m->pixel_rate_ref));
	__v4l2_ctrl_modify_range(s->hblank, hbl, hbl, 1, hbl);
	__v4l2_ctrl_modify_range(s->vblank, vbl, S5KGM2_FLL_MAX - m->height, 1, vbl);
	__v4l2_ctrl_s_ctrl(s->vblank, vbl);
	__v4l2_ctrl_modify_range(s->exposure, S5KGM2_EXPOSURE_MIN,
				 m->frame_length - S5KGM2_EXPOSURE_MARGIN, 1,
				 m->frame_length - S5KGM2_EXPOSURE_MARGIN);
}

static int s5kgm2_init_controls(struct s5kgm2 *s)
{
	const struct s5kgm2_mode *m = &s5kgm2_modes[0];
	struct v4l2_ctrl_handler *h = &s->ctrls;
	struct v4l2_fwnode_device_properties props;
	int ret;

	v4l2_ctrl_handler_init(h, 11);

	s->pixel_rate = v4l2_ctrl_new_std(h, &s5kgm2_ctrl_ops, V4L2_CID_PIXEL_RATE,
					  1, INT_MAX, 1, s5kgm2_scale(s, m->pixel_rate_ref));
	s->link_freq = v4l2_ctrl_new_int_menu(h, &s5kgm2_ctrl_ops, V4L2_CID_LINK_FREQ,
					      0, 0, s->link_freq_menu);
	if (s->link_freq)
		s->link_freq->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	s->hblank = v4l2_ctrl_new_std(h, &s5kgm2_ctrl_ops, V4L2_CID_HBLANK,
				      m->line_length - m->width, m->line_length - m->width, 1,
				      m->line_length - m->width);
	if (s->hblank)
		s->hblank->flags |= V4L2_CTRL_FLAG_READ_ONLY;
	s->vblank = v4l2_ctrl_new_std(h, &s5kgm2_ctrl_ops, V4L2_CID_VBLANK,
				      m->frame_length - m->height, S5KGM2_FLL_MAX - m->height, 1,
				      m->frame_length - m->height);
	s->exposure = v4l2_ctrl_new_std(h, &s5kgm2_ctrl_ops, V4L2_CID_EXPOSURE,
					S5KGM2_EXPOSURE_MIN,
					m->frame_length - S5KGM2_EXPOSURE_MARGIN, 1, 0x3d0);
	v4l2_ctrl_new_std(h, &s5kgm2_ctrl_ops, V4L2_CID_ANALOGUE_GAIN,
			  S5KGM2_GAIN_MIN, S5KGM2_GAIN_MAX, 1, S5KGM2_GAIN_DEFAULT);
	v4l2_ctrl_new_std_menu_items(h, &s5kgm2_ctrl_ops, V4L2_CID_TEST_PATTERN,
				     ARRAY_SIZE(s5kgm2_test_pattern_menu) - 1, 0, 0,
				     s5kgm2_test_pattern_menu);
	if (s->lens)
		s->focus = v4l2_ctrl_new_std(h, &s5kgm2_ctrl_ops, V4L2_CID_FOCUS_ABSOLUTE,
					     0, DW9800W_POS_MAX, 1, 0);

	ret = v4l2_fwnode_device_parse(s->dev, &props);
	if (!ret)
		v4l2_ctrl_new_fwnode_properties(h, &s5kgm2_ctrl_ops, &props);

	if (h->error) {
		ret = h->error;
		v4l2_ctrl_handler_free(h);
		return ret;
	}
	s->sd.ctrl_handler = h;
	return 0;
}

/* ------------------------------------------------------------------ pads */

static int s5kgm2_enum_mbus_code(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
				 struct v4l2_subdev_mbus_code_enum *code)
{
	if (code->index)
		return -EINVAL;
	code->code = S5KGM2_MBUS_CODE;
	return 0;
}

static int s5kgm2_enum_frame_size(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
				  struct v4l2_subdev_frame_size_enum *fse)
{
	if (fse->code != S5KGM2_MBUS_CODE || fse->index >= ARRAY_SIZE(s5kgm2_modes))
		return -EINVAL;
	fse->min_width = fse->max_width = s5kgm2_modes[fse->index].width;
	fse->min_height = fse->max_height = s5kgm2_modes[fse->index].height;
	return 0;
}

static void s5kgm2_fill_fmt(const struct s5kgm2_mode *m, struct v4l2_mbus_framefmt *f)
{
	f->width = m->width;
	f->height = m->height;
	f->code = S5KGM2_MBUS_CODE;
	f->field = V4L2_FIELD_NONE;
	f->colorspace = V4L2_COLORSPACE_RAW;
	f->ycbcr_enc = V4L2_YCBCR_ENC_601;
	f->quantization = V4L2_QUANTIZATION_FULL_RANGE;
	f->xfer_func = V4L2_XFER_FUNC_NONE;
}

static int s5kgm2_set_fmt(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
			  struct v4l2_subdev_format *fmt)
{
	struct s5kgm2 *s = to_s5kgm2(sd);
	const struct s5kgm2_mode *m = s5kgm2_mode_of(&fmt->format);

	s5kgm2_fill_fmt(m, &fmt->format);
	*v4l2_subdev_state_get_format(state, 0) = fmt->format;
	*v4l2_subdev_state_get_crop(state, 0) = m->crop;
	if (fmt->which == V4L2_SUBDEV_FORMAT_ACTIVE)
		s5kgm2_update_limits(s, m);
	return 0;
}

static int s5kgm2_get_selection(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
				struct v4l2_subdev_selection *sel)
{
	switch (sel->target) {
	case V4L2_SEL_TGT_CROP:
		sel->r = *v4l2_subdev_state_get_crop(state, 0);
		return 0;
	case V4L2_SEL_TGT_NATIVE_SIZE:
	case V4L2_SEL_TGT_CROP_DEFAULT:
	case V4L2_SEL_TGT_CROP_BOUNDS:
		sel->r = (struct v4l2_rect){ 0, 0, S5KGM2_NATIVE_WIDTH, S5KGM2_NATIVE_HEIGHT };
		return 0;
	}
	return -EINVAL;
}

static int s5kgm2_init_state(struct v4l2_subdev *sd, struct v4l2_subdev_state *state)
{
	struct v4l2_subdev_format fmt = {
		.which = V4L2_SUBDEV_FORMAT_TRY,
		.format = { .width = s5kgm2_modes[0].width, .height = s5kgm2_modes[0].height },
	};

	return s5kgm2_set_fmt(sd, state, &fmt);
}

/* ------------------------------------------------------------------ streaming */

static int s5kgm2_enable_streams(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
				 u32 pad, u64 streams_mask)
{
	struct s5kgm2 *s = to_s5kgm2(sd);
	const struct s5kgm2_mode *m = s5kgm2_mode_of(v4l2_subdev_state_get_format(state, 0));
	int ret;

	ret = pm_runtime_resume_and_get(s->dev);
	if (ret < 0)
		return ret;

	/* soft reset, then the global init and the mode sequence on every start */
	ret = cci_write(s->regmap, S5KGM2_REG_PAGE, 0x4000, NULL);
	cci_write(s->regmap, S5KGM2_REG_RESET, 0x0001, &ret);
	if (ret)
		goto err;
	usleep_range(11000, 12000);
	ret = cci_multi_reg_write(s->regmap, s5kgm2_init_regs, ARRAY_SIZE(s5kgm2_init_regs), NULL);
	cci_write(s->regmap, S5KGM2_REG_TEMP_EN, 1, &ret);
	if (ret) {
		dev_err(s->dev, "init sequence failed: %d\n", ret);
		goto err;
	}
	ret = cci_multi_reg_write(s->regmap, m->regs, m->nregs, NULL);
	if (ret) {
		dev_err(s->dev, "register sequence failed: %d\n", ret);
		goto err;
	}

	s5kgm2_lens_init(s);
	ret = __v4l2_ctrl_handler_setup(&s->ctrls);
	if (ret)
		goto err;

	ret = cci_write(s->regmap, S5KGM2_REG_MODE_SELECT, S5KGM2_MODE_STREAMING, NULL);
	if (ret)
		goto err;
	return 0;

err:
	pm_runtime_put_autosuspend(s->dev);
	return ret;
}

static int s5kgm2_disable_streams(struct v4l2_subdev *sd, struct v4l2_subdev_state *state,
				  u32 pad, u64 streams_mask)
{
	struct s5kgm2 *s = to_s5kgm2(sd);
	int ret;

	ret = cci_write(s->regmap, S5KGM2_REG_MODE_SELECT, S5KGM2_MODE_STANDBY, NULL);
	s5kgm2_lens_park(s);
	/* let the current frame finish before power can go */
	msleep(40);
	pm_runtime_put_autosuspend(s->dev);
	return ret;
}

static const struct v4l2_subdev_video_ops s5kgm2_video_ops = {
	.s_stream = v4l2_subdev_s_stream_helper,
};

static const struct v4l2_subdev_pad_ops s5kgm2_pad_ops = {
	.enum_mbus_code = s5kgm2_enum_mbus_code,
	.get_fmt = v4l2_subdev_get_fmt,
	.set_fmt = s5kgm2_set_fmt,
	.get_selection = s5kgm2_get_selection,
	.enum_frame_size = s5kgm2_enum_frame_size,
	.enable_streams = s5kgm2_enable_streams,
	.disable_streams = s5kgm2_disable_streams,
};

static const struct v4l2_subdev_ops s5kgm2_subdev_ops = {
	.video = &s5kgm2_video_ops,
	.pad = &s5kgm2_pad_ops,
};

static const struct v4l2_subdev_internal_ops s5kgm2_internal_ops = {
	.init_state = s5kgm2_init_state,
};

/* ------------------------------------------------------------------ power */

static int s5kgm2_power_on(struct device *dev)
{
	struct s5kgm2 *s = to_s5kgm2(dev_get_drvdata(dev));
	int ret;

	ret = regulator_bulk_enable(ARRAY_SIZE(s->supplies), s->supplies);
	if (ret)
		return ret;
	usleep_range(1000, 1500);
	ret = clk_prepare_enable(s->mclk);
	if (ret) {
		regulator_bulk_disable(ARRAY_SIZE(s->supplies), s->supplies);
		return ret;
	}
	usleep_range(1000, 1500);
	gpiod_set_value_cansleep(s->pwdn, 0);
	gpiod_set_value_cansleep(s->reset, 0);
	/* the probe script waited 20 ms before the first i2c access */
	usleep_range(10000, 11000);
	return 0;
}

static int s5kgm2_power_off(struct device *dev)
{
	struct s5kgm2 *s = to_s5kgm2(dev_get_drvdata(dev));

	gpiod_set_value_cansleep(s->reset, 1);
	gpiod_set_value_cansleep(s->pwdn, 1);
	clk_disable_unprepare(s->mclk);
	regulator_bulk_disable(ARRAY_SIZE(s->supplies), s->supplies);
	return 0;
}

static DEFINE_RUNTIME_DEV_PM_OPS(s5kgm2_pm_ops, s5kgm2_power_off, s5kgm2_power_on, NULL);

/* ------------------------------------------------------------------ probe */

static int s5kgm2_parse_endpoint(struct s5kgm2 *s)
{
	struct v4l2_fwnode_endpoint ep = { .bus_type = V4L2_MBUS_CSI2_DPHY };
	struct fwnode_handle *epn;
	int ret;

	epn = fwnode_graph_get_next_endpoint(dev_fwnode(s->dev), NULL);
	if (!epn)
		return dev_err_probe(s->dev, -EINVAL, "no endpoint\n");
	ret = v4l2_fwnode_endpoint_alloc_parse(epn, &ep);
	fwnode_handle_put(epn);
	if (ret)
		return dev_err_probe(s->dev, ret, "bad endpoint\n");
	if (ep.bus.mipi_csi2.num_data_lanes != 4)
		ret = dev_err_probe(s->dev, -EINVAL, "needs 4 data lanes\n");
	v4l2_fwnode_endpoint_free(&ep);
	return ret;
}

static int s5kgm2_probe(struct i2c_client *client)
{
	struct device *dev = &client->dev;
	struct s5kgm2 *s;
	u64 id = 0;
	int i, ret;

	s = devm_kzalloc(dev, sizeof(*s), GFP_KERNEL);
	if (!s)
		return -ENOMEM;
	s->dev = dev;
	v4l2_i2c_subdev_init(&s->sd, client, &s5kgm2_subdev_ops);
	s->sd.internal_ops = &s5kgm2_internal_ops;

	ret = s5kgm2_parse_endpoint(s);
	if (ret)
		return ret;

	s->regmap = devm_cci_regmap_init_i2c(client, 16);
	if (IS_ERR(s->regmap))
		return dev_err_probe(dev, PTR_ERR(s->regmap), "cci\n");

	s->mclk = devm_v4l2_sensor_clk_get(dev, NULL);
	if (IS_ERR(s->mclk))
		return dev_err_probe(dev, PTR_ERR(s->mclk), "mclk\n");
	s->mclk_rate = clk_get_rate(s->mclk);
	if (s->mclk_rate < 6000000 || s->mclk_rate > 27000000)
		return dev_err_probe(dev, -EINVAL, "mclk %u Hz not supported\n", s->mclk_rate);
	s->link_freq_menu[0] = s5kgm2_scale(s, S5KGM2_LINK_FREQ_REF);

	for (i = 0; i < ARRAY_SIZE(s->supplies); i++)
		s->supplies[i].supply = s5kgm2_supply_names[i];
	ret = devm_regulator_bulk_get(dev, ARRAY_SIZE(s->supplies), s->supplies);
	if (ret)
		return dev_err_probe(dev, ret, "regulators\n");

	s->reset = devm_gpiod_get_optional(dev, "reset", GPIOD_OUT_HIGH);
	if (IS_ERR(s->reset))
		return dev_err_probe(dev, PTR_ERR(s->reset), "reset gpio\n");
	s->pwdn = devm_gpiod_get_optional(dev, "powerdown", GPIOD_OUT_HIGH);
	if (IS_ERR(s->pwdn))
		return dev_err_probe(dev, PTR_ERR(s->pwdn), "powerdown gpio\n");

	ret = s5kgm2_power_on(dev);
	if (ret)
		return dev_err_probe(dev, ret, "power on\n");
	ret = cci_read(s->regmap, S5KGM2_REG_CHIP_ID, &id, NULL);
	if (ret || id != S5KGM2_CHIP_ID) {
		ret = dev_err_probe(dev, ret ?: -ENODEV, "chip id %04llx, want %04x\n",
				    id, S5KGM2_CHIP_ID);
		goto err_power;
	}

	/* the lens actuator is optional: look for it while the rails are up */
	s->lens = i2c_new_dummy_device(client->adapter, DW9800W_ADDR);
	if (IS_ERR(s->lens)) {
		s->lens = NULL;
	} else {
		ret = i2c_smbus_read_byte_data(s->lens, DW9800W_REG_ID);
		if (ret != DW9800W_ID) {
			dev_info(dev, "no dw9800w lens actuator (id %d)\n", ret);
			i2c_unregister_device(s->lens);
			s->lens = NULL;
		}
	}

	ret = s5kgm2_init_controls(s);
	if (ret)
		goto err_power;

	s->sd.flags |= V4L2_SUBDEV_FL_HAS_DEVNODE;
	s->sd.entity.function = MEDIA_ENT_F_CAM_SENSOR;
	s->pad.flags = MEDIA_PAD_FL_SOURCE;
	ret = media_entity_pads_init(&s->sd.entity, 1, &s->pad);
	if (ret)
		goto err_ctrls;

	s->sd.state_lock = s->ctrls.lock;
	ret = v4l2_subdev_init_finalize(&s->sd);
	if (ret)
		goto err_entity;

	pm_runtime_set_active(dev);
	pm_runtime_enable(dev);

	ret = v4l2_async_register_subdev_sensor(&s->sd);
	if (ret)
		goto err_pm;

	pm_runtime_idle(dev);
	pm_runtime_set_autosuspend_delay(dev, 1000);
	pm_runtime_use_autosuspend(dev);
	dev_info(dev, "s5kgm2, mclk %u Hz, link %lld Hz%s\n", s->mclk_rate,
		 s->link_freq_menu[0], s->lens ? ", dw9800w lens" : "");
	return 0;

err_pm:
	pm_runtime_disable(dev);
	pm_runtime_set_suspended(dev);
	v4l2_subdev_cleanup(&s->sd);
err_entity:
	media_entity_cleanup(&s->sd.entity);
err_ctrls:
	v4l2_ctrl_handler_free(&s->ctrls);
	i2c_unregister_device(s->lens);
err_power:
	s5kgm2_power_off(dev);
	return ret;
}

static void s5kgm2_remove(struct i2c_client *client)
{
	struct v4l2_subdev *sd = i2c_get_clientdata(client);
	struct s5kgm2 *s = to_s5kgm2(sd);

	v4l2_async_unregister_subdev(sd);
	v4l2_subdev_cleanup(sd);
	media_entity_cleanup(&sd->entity);
	v4l2_ctrl_handler_free(&s->ctrls);
	i2c_unregister_device(s->lens);
	pm_runtime_disable(&client->dev);
	if (!pm_runtime_status_suspended(&client->dev)) {
		s5kgm2_power_off(&client->dev);
		pm_runtime_set_suspended(&client->dev);
	}
}

static const struct of_device_id s5kgm2_of_match[] = {
	{ .compatible = "samsung,s5kgm2" },
	{ }
};
MODULE_DEVICE_TABLE(of, s5kgm2_of_match);

static struct i2c_driver s5kgm2_driver = {
	.driver = {
		.name = "s5kgm2",
		.of_match_table = s5kgm2_of_match,
		.pm = pm_ptr(&s5kgm2_pm_ops),
	},
	.probe = s5kgm2_probe,
	.remove = s5kgm2_remove,
};
module_i2c_driver(s5kgm2_driver);

MODULE_DESCRIPTION("Samsung S5KGM2 image sensor");
MODULE_LICENSE("GPL");
