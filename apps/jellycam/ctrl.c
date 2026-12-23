// SPDX-License-Identifier: MIT
/*
 * exposure (time first, then analogue gain, then digital gain) and grey-world white balance.
 * iso, shutter time and white balance can each be fixed in the settings; the rest stays automatic.
 * iso 100 is taken as 1x total gain.
 */
#include "jellycam.h"

#include <linux/v4l2-controls.h>
#include <math.h>
#include <stdio.h>

#define TARGET 0.18	/* mean raw level, centre weighted, before white balance */
#define CLIP_FREE 0.03	/* clipped share of the frame that does not lower the target */
#define CLIP_SLOPE 2.5	/* target lowered by this times the clipped share above that */
#define DGAIN_MAX 4.0	/* most digital gain on top of the sensor's analogue gain */

void jc_ctrl_reset(struct jc_ctrl *a, const struct jc_cam *c)
{
	a->exposure = c->exposure_max / 2.0;
	a->gain = 2.0;
	a->dgain = 1.0;
	a->wb[0] = 1.8f;
	a->wb[1] = 1.0f;
	a->wb[2] = 1.6f;
	a->exposure_dirty = true;
	a->settled = 0;
	a->info[0] = 0;
}

/* white balance presets: red and blue gains (green 1), rough values for these sensors */
static const float wb_presets[][2] = {
	[JC_WB_DAYLIGHT] = { 1.95f, 1.55f },
	[JC_WB_CLOUDY] = { 2.15f, 1.40f },
	[JC_WB_TUNGSTEN] = { 1.25f, 2.60f },
	[JC_WB_FLUORESCENT] = { 1.60f, 2.15f },
};

void jc_ctrl_settings(struct jc_ctrl *a, const struct jc_settings *s)
{
	a->wb_mode = s->wb;
	a->iso = s->iso;
	a->shutter = s->shutter;
	a->ev = s->ev;
	if (a->wb_mode != JC_WB_AUTO) {
		a->wb[0] = wb_presets[a->wb_mode][0];
		a->wb[2] = wb_presets[a->wb_mode][1];
	}
	a->exposure_dirty = true;
}

static double clampd(double v, double lo, double hi)
{
	return v < lo ? lo : v > hi ? hi : v;
}

void jc_ctrl_update(struct jc_ctrl *a, const struct jc_cam *c, const uint8_t *stats)
{
	const struct jc_sensor *s = c->s;
	double ysum = 0, wsum = 0, clip = 0, r = 0, g = 0, b = 0;
	double gmin = s->gain_factor(s->gain_min), gmax = s->gain_factor(s->gain_max);
	double total, ratio, mean, target;

	for (int y = 0; y < JC_STATS_H; y++)
		for (int x = 0; x < JC_STATS_W; x++) {
			const uint8_t *p = stats + 4 * (y * JC_STATS_W + x);
			double cr = p[0] / 255.0, cg = p[1] / 255.0, cb = p[2] / 255.0;
			double dx = (x + 0.5) / JC_STATS_W - 0.5, dy = (y + 0.5) / JC_STATS_H - 0.5;
			double w = exp(-(dx * dx + dy * dy) * 6.0);
			double lum = 0.25 * cr + 0.5 * cg + 0.25 * cb;

			ysum += w * lum;
			wsum += w;
			clip += p[3] / 255.0;
			/* white balance only from cells that are neither dark nor near clipping */
			if (lum > 0.02 && p[3] == 0 && cg < 0.9) {
				r += cr;
				g += cg;
				b += cb;
			}
		}
	/* the stats are taken before digital gain */
	mean = ysum / wsum * a->dgain;
	clip /= JC_STATS_W * JC_STATS_H;

	/*
	 * exposure. a bright light or window in the frame clips whatever we do:
	 * as the clipped share grows the target comes down smoothly, at most to
	 * half. a hard "clipped: darken" rule made a limit cycle (dark until the
	 * light stopped clipping, then far too dark, then back up, ~5 s period).
	 * steps go part of the way and are capped, since the sensor applies them a
	 * few frames late and a big step overshoots.
	 */
	target = TARGET * pow(2.0, a->ev);
	if (clip > CLIP_FREE)
		target *= clampd(1.0 - CLIP_SLOPE * (clip - CLIP_FREE), 0.5, 1.0);
	ratio = target / (mean > 1e-4 ? mean : 1e-4);
	a->settled = fabs(ratio - 1.0) < 0.2 ? a->settled + 1 : 0;
	ratio = clampd(pow(ratio, 0.4), 0.8, 1.25);
	if (fabs(ratio - 1.0) > 0.02 || a->exposure_dirty) {
		total = a->exposure * a->gain * a->dgain * ratio;
		if (a->shutter > 0)
			a->exposure = clampd(1.0 / a->shutter / c->line_time, c->exposure_min,
					     c->exposure_max);
		if (a->iso > 0) {
			double want = a->iso / 100.0;

			a->gain = clampd(want, gmin, gmax);
			a->dgain = clampd(want / a->gain, 1.0, DGAIN_MAX);
			if (a->shutter <= 0)
				a->exposure = clampd(total / (a->gain * a->dgain), c->exposure_min,
						     c->exposure_max);
		} else {
			if (a->shutter <= 0)
				a->exposure = clampd(total / gmin, c->exposure_min, c->exposure_max);
			a->gain = clampd(total / a->exposure, gmin, gmax);
			a->dgain = clampd(total / (a->exposure * a->gain), 1.0, DGAIN_MAX);
		}
		a->exposure_dirty = true;
	}

	/* white balance: grey world, smoothed, unless a preset is chosen */
	if (a->wb_mode == JC_WB_AUTO && g > 1.0 && r > 0.01 && b > 0.01) {
		float tr = (float)clampd(g / r, 0.5, 4.0), tb = (float)clampd(g / b, 0.5, 4.0);

		a->wb[0] += 0.15f * (tr - a->wb[0]);
		a->wb[2] += 0.15f * (tb - a->wb[2]);
	}
	snprintf(a->info, sizeof(a->info), "1/%.0f s iso %.0f wb %.2f %.2f mean %.3f clip %.3f",
		 1.0 / (a->exposure * c->line_time), 100 * a->gain * a->dgain, a->wb[0], a->wb[2],
		 mean, clip);
}

void jc_ctrl_apply(struct jc_ctrl *a, struct jc_cam *c)
{
	const struct jc_sensor *s = c->s;
	int code;

	if (!a->exposure_dirty)
		return;
	code = s->gain_code(a->gain);
	code = code < s->gain_min ? s->gain_min : code > s->gain_max ? s->gain_max : code;
	jc_cam_set_ctrl(c, V4L2_CID_EXPOSURE, (int)a->exposure);
	jc_cam_set_ctrl(c, V4L2_CID_ANALOGUE_GAIN, code);
	a->exposure_dirty = false;
}
