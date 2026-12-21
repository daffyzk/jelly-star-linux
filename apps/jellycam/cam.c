// SPDX-License-Identifier: MIT
/* v4l2 side: sensor modes, buffers exported as dma-bufs, sensor controls */
#include "jellycam.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/v4l2-subdev.h>
#include <linux/videodev2.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

/* s5kgm2 analogue gain register: 32 = 1x */
static double gm2_factor(int code) { return code / 32.0; }
static int gm2_code(double f) { return (int)(f * 32.0 + 0.5); }

/* imx219 analogue gain: factor = 256 / (256 - code) */
static double imx_factor(int code) { return 256.0 / (256 - code); }
static int imx_code(double f) { return (int)(256.0 - 256.0 / f + 0.5); }

/*
 * colour matrix: libcamera's raspberry pi imx219 tuning at 4650 k (also what our libcamera tuning
 * files use for both modules until they are calibrated)
 */
#define CCM_4650 { 2.182f, -0.709f, -0.473f, -0.702f, 2.764f, -1.062f, -0.252f, -0.720f, 1.971f }

const struct jc_sensor jc_sensors[2] = {
	{
		.name = "main", .video = "jelly-cam main", .subdev = "s5kgm2 ",
		.width = 4000, .height = 3000,
		.photo = { 4000, 3000 },
		/* 16:9 centre crop, up to 120 fps; the full mode runs at 29.75 fps */
		.video169 = { 1984, 1112 }, .video43 = { 4000, 3000 },
		.mbus_code = 0x300a /* SGRBG10_1X10 */, .fourcc = V4L2_PIX_FMT_SGRBG10,
		.red_x = 1, .red_y = 0, .quarter_turns = 1, .mirror = false, .black = 64,
		.gain_min = 32, .gain_max = 1024, .gain_factor = gm2_factor, .gain_code = gm2_code,
		.ccm = CCM_4650,
	},
	{
		.name = "front", .video = "jelly-cam front", .subdev = "imx219 ",
		.width = 3280, .height = 2464,
		.photo = { 3280, 2464 },
		/* 1920x1080 crop at 30 fps, 1640x1232 binned at up to 55 fps */
		.video169 = { 1920, 1080 }, .video43 = { 1640, 1232 },
		.mbus_code = 0x300f /* SRGGB10_1X10 */, .fourcc = V4L2_PIX_FMT_SRGGB10,
		.red_x = 0, .red_y = 0, .quarter_turns = 1, .mirror = true, .black = 64,
		.gain_min = 0, .gain_max = 232, .gain_factor = imx_factor, .gain_code = imx_code,
		.ccm = CCM_4650,
	},
};

/* open the /dev node whose video4linux name starts with prefix */
static int open_by_name(const char *prefix, int flags)
{
	DIR *d = opendir("/sys/class/video4linux");
	struct dirent *e;
	int fd = -1;

	if (!d)
		return -1;
	while (fd < 0 && (e = readdir(d))) {
		char path[300], name[64] = "";
		FILE *f;

		if (e->d_name[0] == '.')
			continue;
		snprintf(path, sizeof(path), "/sys/class/video4linux/%s/name", e->d_name);
		f = fopen(path, "r");
		if (!f)
			continue;
		if (fgets(name, sizeof(name), f) && strncmp(name, prefix, strlen(prefix)) == 0) {
			snprintf(path, sizeof(path), "/dev/%s", e->d_name);
			fd = open(path, flags);
		}
		fclose(f);
	}
	closedir(d);
	return fd;
}

static int xioctl(int fd, unsigned long req, void *arg)
{
	int r;

	do
		r = ioctl(fd, req, arg);
	while (r < 0 && errno == EINTR);
	return r;
}

int jc_cam_set_ctrl(struct jc_cam *c, uint32_t id, int value)
{
	struct v4l2_control ctl = { .id = id, .value = value };

	return xioctl(c->sd, VIDIOC_S_CTRL, &ctl);
}

static void ctrl_range(int fd, uint32_t id, int *min, int *max)
{
	struct v4l2_queryctrl q = { .id = id };

	if (xioctl(fd, VIDIOC_QUERYCTRL, &q) == 0) {
		*min = q.minimum;
		*max = q.maximum;
	}
}

static int get_ctrl(int fd, uint32_t id, int64_t *v)
{
	struct v4l2_ext_control ec = { .id = id };
	struct v4l2_ext_controls ecs = { .which = V4L2_CTRL_WHICH_CUR_VAL, .count = 1, .controls = &ec };

	if (xioctl(fd, VIDIOC_G_EXT_CTRLS, &ecs) < 0)
		return -1;
	/* pixel rate is a 64-bit control, the rest are 32-bit */
	*v = id == V4L2_CID_PIXEL_RATE ? ec.value64 : ec.value;
	return 0;
}

/* frame rate through vertical blanking; fps 0 keeps the mode's own (fastest) rate */
static void set_rate(struct jc_cam *c, double fps)
{
	int64_t rate = 0, hblank = 0, vblank = 0;
	int vmin = 0, vmax = 0;
	double line_len;

	if (get_ctrl(c->sd, V4L2_CID_PIXEL_RATE, &rate) < 0 || rate <= 0 ||
	    get_ctrl(c->sd, V4L2_CID_HBLANK, &hblank) < 0) {
		c->line_time = 1.0 / 30 / (c->s->height + 100);
		c->fps = 30;
		return;
	}
	line_len = (double)c->s->width + hblank;
	ctrl_range(c->sd, V4L2_CID_VBLANK, &vmin, &vmax);
	if (fps > 0 && vmax > 0) {
		int want = (int)(rate / (line_len * fps) + 0.5) - (int)c->s->height;

		want = want < vmin ? vmin : want > vmax ? vmax : want;
		jc_cam_set_ctrl(c, V4L2_CID_VBLANK, want);
	}
	get_ctrl(c->sd, V4L2_CID_VBLANK, &vblank);
	c->line_time = line_len / rate;
	c->fps = rate / (line_len * (c->s->height + vblank));
}

void jc_cam_set_crop(struct jc_cam *c, double aspect)
{
	const struct jc_sensor *s = c->s;
	float pw = (s->quarter_turns & 1) ? s->height : s->width;
	float ph = (s->quarter_turns & 1) ? s->width : s->height;
	float w = pw, h = ph;

	if (aspect > 0) {
		if (pw / ph > aspect)
			w = ph * aspect;
		else
			h = pw / aspect;
	}
	/* whole bayer cells, centred */
	w = (float)((int)w & ~1);
	h = (float)((int)h & ~1);
	c->crop[0] = (float)((int)((pw - w) / 2) & ~1);
	c->crop[1] = (float)((int)((ph - h) / 2) & ~1);
	c->crop[2] = w;
	c->crop[3] = h;
}

int jc_cam_open(struct jc_cam *c, const struct jc_sensor *sensor, struct jc_mode m, double fps)
{
	const struct jc_sensor *s;
	struct v4l2_subdev_format sf = { .which = V4L2_SUBDEV_FORMAT_ACTIVE, .pad = 0 };
	struct v4l2_format f = { .type = V4L2_BUF_TYPE_VIDEO_CAPTURE };
	struct v4l2_requestbuffers rb = {
		.count = JC_NBUF, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
	};
	int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;

	memset(c, 0, sizeof(*c));
	c->mode = *sensor;
	c->mode.width = m.width;
	c->mode.height = m.height;
	c->s = s = &c->mode;
	c->pending = c->shown = -1;
	for (unsigned i = 0; i < JC_NBUF; i++)
		c->dmabuf[i] = -1;
	c->fd = open_by_name(s->video, O_RDWR | O_NONBLOCK | O_CLOEXEC);
	c->sd = open_by_name(s->subdev, O_RDWR | O_CLOEXEC);
	if (c->fd < 0 || c->sd < 0) {
		fprintf(stderr, "jellycam: open %s: %s\n", s->name, strerror(errno));
		goto fail;
	}

	sf.format.width = s->width;
	sf.format.height = s->height;
	sf.format.code = s->mbus_code;
	sf.format.field = V4L2_FIELD_NONE;
	if (xioctl(c->sd, VIDIOC_SUBDEV_S_FMT, &sf) < 0) {
		fprintf(stderr, "jellycam: %s sensor format: %s\n", s->name, strerror(errno));
		goto fail;
	}
	f.fmt.pix.width = s->width;
	f.fmt.pix.height = s->height;
	f.fmt.pix.pixelformat = s->fourcc;
	f.fmt.pix.field = V4L2_FIELD_NONE;
	if (xioctl(c->fd, VIDIOC_S_FMT, &f) < 0 || f.fmt.pix.width != s->width ||
	    f.fmt.pix.height != s->height) {
		fprintf(stderr, "jellycam: %s capture format refused\n", s->name);
		goto fail;
	}
	c->stride = f.fmt.pix.bytesperline;

	if (xioctl(c->fd, VIDIOC_REQBUFS, &rb) < 0 || rb.count < 3) {
		fprintf(stderr, "jellycam: %s buffers: %s\n", s->name, strerror(errno));
		goto fail;
	}
	c->nbuf = rb.count > JC_NBUF ? JC_NBUF : rb.count;
	for (unsigned i = 0; i < c->nbuf; i++) {
		struct v4l2_exportbuffer e = {
			.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .index = i, .flags = O_RDONLY | O_CLOEXEC,
		};

		if (xioctl(c->fd, VIDIOC_EXPBUF, &e) < 0) {
			fprintf(stderr, "jellycam: export buffer: %s\n", strerror(errno));
			goto fail;
		}
		c->dmabuf[i] = e.fd;
		jc_cam_requeue(c, i);
	}

	set_rate(c, fps);
	/* the exposure limit follows the frame length */
	c->exposure_min = 1;
	c->exposure_max = 1000;
	ctrl_range(c->sd, V4L2_CID_EXPOSURE, &c->exposure_min, &c->exposure_max);
	jc_cam_set_crop(c, 0);
	{
		int fmin = 0;

		c->focus_max = 0;
		ctrl_range(c->sd, V4L2_CID_FOCUS_ABSOLUTE, &fmin, &c->focus_max);
	}

	if (xioctl(c->fd, VIDIOC_STREAMON, &type) < 0) {
		fprintf(stderr, "jellycam: %s stream on: %s\n", s->name, strerror(errno));
		goto fail;
	}
	return 0;

fail:
	jc_cam_close(c);
	return -1;
}

void jc_cam_close(struct jc_cam *c)
{
	int type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
	struct v4l2_requestbuffers rb = {
		.count = 0, .type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
	};

	if (c->fd > 0) {
		xioctl(c->fd, VIDIOC_STREAMOFF, &type);
		for (unsigned i = 0; i < JC_NBUF; i++)
			if (c->dmabuf[i] >= 0)
				close(c->dmabuf[i]);
		xioctl(c->fd, VIDIOC_REQBUFS, &rb);
		close(c->fd);
	}
	if (c->sd > 0)
		close(c->sd);
	c->fd = c->sd = -1;
	for (unsigned i = 0; i < JC_NBUF; i++)
		c->dmabuf[i] = -1;
	c->nbuf = 0;
	c->pending = c->shown = -1;
}

void jc_cam_requeue(struct jc_cam *c, int index)
{
	struct v4l2_buffer b = {
		.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP, .index = index,
	};

	if (index >= 0 && c->on_requeue)
		c->on_requeue(index, c->user);
	if (index >= 0 && xioctl(c->fd, VIDIOC_QBUF, &b) < 0)
		fprintf(stderr, "jellycam: requeue %d: %s\n", index, strerror(errno));
}

/*
 * take every finished frame, keep the newest as pending and hand older undrawn ones straight
 * back to the driver. returns true when a new frame is waiting.
 */
bool jc_cam_dequeue(struct jc_cam *c)
{
	bool got = false;

	for (;;) {
		struct v4l2_buffer b = {
			.type = V4L2_BUF_TYPE_VIDEO_CAPTURE, .memory = V4L2_MEMORY_MMAP,
		};

		if (xioctl(c->fd, VIDIOC_DQBUF, &b) < 0)
			break;
		if (b.flags & V4L2_BUF_FLAG_ERROR) {
			jc_cam_requeue(c, b.index);
			continue;
		}
		if (c->pending >= 0)
			jc_cam_requeue(c, c->pending);
		c->pending = b.index;
		if (b.index < JC_NBUF)
			c->ts[b.index] = (int64_t)b.timestamp.tv_sec * 1000000 + b.timestamp.tv_usec;
		c->frames++;
		if (c->on_frame && b.index < JC_NBUF)
			c->on_frame(b.index, c->ts[b.index], c->user);
		got = true;
	}
	return got;
}
