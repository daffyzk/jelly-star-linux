// SPDX-License-Identifier: MIT
/*
 * contrast autofocus. the lens moves through its range in coarse steps while the gpu measures
 * the sharpness of the focus region; then a fine sweep around the best coarse position, and the
 * lens stays at the sharpest one. while locked, a lasting drop in sharpness starts it again.
 *
 * a lens move lands while a frame is being read out (rolling shutter), so after every move one
 * frame is skipped and the next one measured.
 */
#include "jellycam.h"

#include <linux/v4l2-controls.h>
#include <stdio.h>
#include <stdlib.h>

#define COARSE_STEP 64
#define FINE_HALF 48
#define FINE_STEP 16
#define SETTLE 1		/* frames skipped after a move */
#define MIN_CONTRAST 1.15	/* best / worst below this: nothing to focus on */
#define REFOCUS_DROP 0.6	/* locked: refocus below this share of the locked sharpness */
#define REFOCUS_FRAMES 20

static void move(struct jc_af *f, struct jc_cam *c, int pos)
{
	if (pos < 0)
		pos = 0;
	if (pos > c->focus_max)
		pos = c->focus_max;
	f->pos = pos;
	f->wait = SETTLE;
	jc_cam_set_ctrl(c, V4L2_CID_FOCUS_ABSOLUTE, pos);
}

static void sweep(struct jc_af *f, struct jc_cam *c, enum jc_af_state st, int lo, int hi, int step)
{
	f->state = st;
	f->since = 0;
	f->lo = lo < 0 ? 0 : lo;
	f->hi = hi > c->focus_max ? c->focus_max : hi;
	f->step = step;
	f->best = -1;
	f->worst = 1e30;
	f->falling = 0;
	move(f, c, f->lo);
}

void jc_af_reset(struct jc_af *f, const struct jc_cam *c)
{
	const struct jc_sensor *s = c->s;

	*f = (struct jc_af){ .state = JC_AF_OFF };
	/* default region: the middle quarter of the picture */
	f->roi[0] = s->width * 0.375f;
	f->roi[1] = s->height * 0.375f;
	f->roi[2] = s->width * 0.25f;
	f->roi[3] = s->height * 0.25f;
}

void jc_af_start(struct jc_af *f, const struct jc_cam *c, const float *roi)
{
	if (!c->focus_max)
		return;
	if (roi)
		for (int i = 0; i < 4; i++)
			f->roi[i] = roi[i];
	f->state = JC_AF_COARSE;
	f->since = 0;
	f->pos = -1;
	f->wait = 0;
}

bool jc_af_scanning(const struct jc_af *f)
{
	return f->state == JC_AF_COARSE || f->state == JC_AF_FINE;
}

void jc_af_update(struct jc_af *f, struct jc_cam *c, double v)
{
	f->since++;
	if (!c->focus_max || f->state == JC_AF_OFF)
		return;

	if (f->state == JC_AF_LOCKED || f->state == JC_AF_FAILED) {
		if (f->hold)
			f->low_frames = 0;
		else if (f->state == JC_AF_LOCKED && f->since > 10) {
			f->low_frames = v < f->ref * REFOCUS_DROP ? f->low_frames + 1 : 0;
			if (f->low_frames >= REFOCUS_FRAMES) {
				f->low_frames = 0;
				jc_af_start(f, c, NULL);
			}
		}
		return;
	}

	/* first frame of a scan: start the coarse sweep */
	if (f->pos < 0) {
		sweep(f, c, JC_AF_COARSE, 0, c->focus_max, COARSE_STEP);
		return;
	}
	if (f->wait > 0) {
		f->wait--;
		return;
	}

	if (getenv("JELLYCAM_DEBUG"))
		fprintf(stderr, "af %s pos %4d sharp %.4f\n",
			f->state == JC_AF_COARSE ? "coarse" : "fine", f->pos, v);
	if (v > f->best) {
		f->best = v;
		f->best_pos = f->pos;
		f->falling = 0;
	} else if (v < f->best * 0.8) {
		f->falling++;
	}
	if (v < f->worst)
		f->worst = v;

	/* coarse: stop early two steps past a clear peak */
	if (f->pos + f->step <= f->hi && !(f->state == JC_AF_COARSE && f->falling >= 2)) {
		move(f, c, f->pos + f->step);
		return;
	}

	if (f->state == JC_AF_COARSE) {
		if (f->best <= 1e-4 || f->best < f->worst * MIN_CONTRAST) {
			/* flat scene: leave the lens near infinity */
			f->state = JC_AF_FAILED;
			f->since = 0;
			move(f, c, 0);
			return;
		}
		sweep(f, c, JC_AF_FINE, f->best_pos - FINE_HALF, f->best_pos + FINE_HALF, FINE_STEP);
		return;
	}

	/* fine sweep done */
	if (getenv("JELLYCAM_DEBUG"))
		fprintf(stderr, "af locked at %d (best %.4f, worst %.4f)\n", f->best_pos, f->best,
			f->worst);
	move(f, c, f->best_pos);
	f->state = JC_AF_LOCKED;
	f->since = 0;
	f->ref = f->best;
	f->low_frames = 0;
}
