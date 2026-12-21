/* SPDX-License-Identifier: MIT */
/*
 * jellycam: camera app for the unihertz jelly star. reads raw bayer frames straight from the
 * jelly-cam v4l2 driver, imports them into the gpu without copies (dma-buf), and does all image
 * processing in shaders. the sensor stays in one mode, so the shutter takes the frame on screen.
 */
#pragma once

#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <stdbool.h>
#include <stdint.h>

#define JC_NBUF 5
#define JC_STATS_W 64
#define JC_STATS_H 48
#define JC_SHARP_N 16	/* focus region split into n x n blocks */

/* what we know about one camera module */
struct jc_sensor {
	const char *name;
	const char *video;	/* capture node name in /sys/class/video4linux */
	const char *subdev;	/* sensor subdev name prefix (node numbers change between boots) */
	unsigned width, height;
	uint32_t mbus_code;	/* sensor output format */
	uint32_t fourcc;	/* v4l2 pixel format of the capture node */
	int red_x, red_y;	/* red site within the 2x2 bayer cell */
	int quarter_turns;	/* clockwise rotation from sensor to upright picture */
	bool mirror;		/* selfie view */
	float black;		/* black level, 10-bit */
	int gain_min, gain_max;
	double (*gain_factor)(int code);
	int (*gain_code)(double factor);
	float ccm[9];		/* row major, camera rgb to srgb */
};

extern const struct jc_sensor jc_sensors[2];

/* an open, streaming camera */
struct jc_cam {
	const struct jc_sensor *s;
	int fd, sd;
	unsigned stride;
	unsigned nbuf;
	int dmabuf[JC_NBUF];
	int exposure_min, exposure_max;
	int focus_max;		/* lens positions 0..focus_max; 0: no focus control */
	int pending;		/* newest dequeued frame, not drawn yet (-1: none) */
	int shown;		/* frame on screen, the gpu may still read it (-1: none) */
	unsigned frames;
};

int jc_cam_open(struct jc_cam *c, const struct jc_sensor *s);
void jc_cam_close(struct jc_cam *c);
bool jc_cam_dequeue(struct jc_cam *c);
void jc_cam_requeue(struct jc_cam *c, int index);
int jc_cam_set_ctrl(struct jc_cam *c, uint32_t id, int value);

/* image processing settings shared by all shaders */
struct jc_proc {
	float wb[3];
	float ccm[9];
	float black;
	float dgain;		/* digital gain, after the sensor's analogue gain runs out */
	float flash;		/* shutter feedback, fades from 1 to 0 */
	float fbox[4];		/* focus marker in window pixels: x, y (top), w, h */
	float fcol[4];		/* its colour; alpha 0 hides it */
};

struct jc_gl {
	GLuint preview, stats, photo, dpc, sharp;
	GLuint vao;
	GLuint tex[JC_NBUF];
	EGLImage img[JC_NBUF];
	unsigned ntex;
	GLuint stats_fbo, stats_tex;
	GLuint sharp_fbo, sharp_tex;
};

int jc_gl_init(struct jc_gl *g);
int jc_gl_import(struct jc_gl *g, const struct jc_cam *c);
void jc_gl_release(struct jc_gl *g);
void jc_gl_preview(struct jc_gl *g, const struct jc_cam *c, int index, const struct jc_proc *p,
		   int view_w, int view_h);
void jc_gl_stats(struct jc_gl *g, const struct jc_cam *c, int index, uint8_t *out);
double jc_gl_sharpness(struct jc_gl *g, const struct jc_cam *c, int index, const float roi[4]);
void jc_gl_view_to_sensor(const struct jc_cam *c, int view_w, int view_h, float x, float y,
			  float *sx, float *sy);
void jc_gl_sensor_to_view(const struct jc_cam *c, int view_w, int view_h, float sx, float sy,
			  float *x, float *y);
uint8_t *jc_gl_photo(struct jc_gl *g, const struct jc_cam *c, int index, const struct jc_proc *p,
		     int *w, int *h);

/* automatic exposure and white balance */
struct jc_ctrl {
	double exposure;	/* lines */
	double gain;		/* analogue, factor */
	double dgain;		/* digital, in the shaders */
	float wb[3];
	bool exposure_dirty;
	char info[96];
};

void jc_ctrl_reset(struct jc_ctrl *a, const struct jc_cam *c);
void jc_ctrl_update(struct jc_ctrl *a, const struct jc_cam *c, const uint8_t *stats);
void jc_ctrl_apply(struct jc_ctrl *a, struct jc_cam *c);

/* contrast autofocus: sweeps the lens and keeps the sharpest position */
enum jc_af_state { JC_AF_OFF, JC_AF_COARSE, JC_AF_FINE, JC_AF_LOCKED, JC_AF_FAILED };

struct jc_af {
	enum jc_af_state state;
	float roi[4];		/* focus region in sensor pixels: x, y, w, h */
	int pos;		/* position the lens was told */
	int wait;		/* frames to skip before measuring */
	int lo, hi, step;	/* current sweep */
	int best_pos, falling;
	double best, worst, ref;
	int low_frames;		/* locked: frames in a row well below the locked sharpness */
	unsigned since;		/* frames since the last state change */
};

void jc_af_reset(struct jc_af *f, const struct jc_cam *c);
void jc_af_start(struct jc_af *f, const struct jc_cam *c, const float *roi);
void jc_af_update(struct jc_af *f, struct jc_cam *c, double sharpness);
bool jc_af_scanning(const struct jc_af *f);

/* jpeg writer, runs in a worker thread; frees rgba */
void jc_save_async(uint8_t *rgba, int w, int h, void (*done)(const char *path, void *thumb_rgba,
		   int tw, int th, void *user), void *user);
