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

/* a sensor mode */
struct jc_mode {
	unsigned width, height;
};

/* what we know about one camera module */
struct jc_sensor {
	const char *name;
	const char *video;	/* capture node name in /sys/class/video4linux */
	const char *subdev;	/* sensor subdev name prefix (node numbers change between boots) */
	unsigned width, height;	/* in jc_cam's copy: the mode it runs */
	struct jc_mode photo;	/* full resolution */
	struct jc_mode video169, video43;	/* video sources by aspect ratio */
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
	const struct jc_sensor *s;	/* points at mode: the module, sized to the running mode */
	struct jc_sensor mode;
	int fd, sd;
	unsigned stride;
	unsigned nbuf;
	int dmabuf[JC_NBUF];
	int exposure_min, exposure_max;
	int focus_max;		/* lens positions 0..focus_max; 0: no focus control */
	double line_time;	/* seconds per sensor line */
	double fps;		/* frame rate the sensor runs at */
	int64_t ts[JC_NBUF];	/* capture time of each buffer, microseconds, CLOCK_MONOTONIC */
	float crop[4];		/* part of the upright picture in use: x, y, w, h (picture pixels) */
	int pending;		/* newest dequeued frame, not drawn yet (-1: none) */
	int shown;		/* frame on screen, the gpu may still read it (-1: none) */
	unsigned frames;
	/*
	 * optional hooks: on_frame sees every good frame as it is dequeued (before it can be
	 * handed back); on_requeue runs just before a buffer goes back to the driver
	 */
	void (*on_frame)(int index, int64_t ts_us, void *user);
	void (*on_requeue)(int index, void *user);
	void *user;
};

int jc_cam_open(struct jc_cam *c, const struct jc_sensor *s, struct jc_mode m, double fps);
void jc_cam_set_crop(struct jc_cam *c, double aspect);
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
	GLuint preview, stats, photo, dpc, sharp, yplane, uvplane, rgbview;
	GLuint vao;
	GLuint tex[JC_NBUF];
	EGLImage img[JC_NBUF];
	unsigned ntex;
	GLuint stats_fbo, stats_tex;
	GLuint sharp_fbo, sharp_tex;
	int vw, vh;		/* video size; 0: no video targets */
	GLuint rgb_fbo, rgb_tex;
	/*
	 * nv12 out: with udmabuf the gpu draws the planes straight into cached system memory,
	 * double buffered and read one frame behind; otherwise one plain read-back
	 */
	GLuint y_fbo[2], y_tex[2], uv_fbo[2], uv_tex[2];
	bool zero_copy;
	int vbuf_fd[2];		/* memfd behind each udmabuf */
	int vbuf_dmabuf[2];
	uint8_t *vbuf_map[2];
	size_t vbuf_size;
	unsigned vbuf_pitch;	/* bytes per row in the buffer, 64-byte aligned */
	EGLImage vbuf_img[4];
	GLsync vbuf_fence[2];
	int64_t vbuf_ts[2];
	int vbuf_cur;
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
		     float scale, int *w, int *h);
int jc_gl_video_setup(struct jc_gl *g, int w, int h);
void jc_gl_video_release(struct jc_gl *g);
bool jc_gl_video_frame(struct jc_gl *g, const struct jc_cam *c, int index, const struct jc_proc *p,
		       int64_t ts, uint8_t *nv12, int64_t *nv12_ts);
void jc_gl_video_reset(struct jc_gl *g);
void jc_gl_preview_video(struct jc_gl *g, const struct jc_cam *c, const struct jc_proc *p,
			 int view_w, int view_h);

/* settings, kept in ~/.config/jellycam/settings.ini */
enum { JC_WB_AUTO, JC_WB_DAYLIGHT, JC_WB_CLOUDY, JC_WB_TUNGSTEN, JC_WB_FLUORESCENT };

struct jc_settings {
	/* photo */
	int photo_aspect;	/* 0 4:3, 1 16:9, 2 1:1 */
	int photo_size;		/* 0 full, 1 half */
	int photo_quality;	/* jpeg */
	/* exposure, photo and video */
	int wb;			/* JC_WB_* */
	int iso;		/* 0 auto */
	int shutter;		/* 0 auto, else 1/shutter s */
	double ev;		/* exposure compensation, stops */
	/* video */
	int video_res;		/* 1080 or 720 (short side) */
	int video_fps;
	int video_aspect;	/* 0 16:9, 1 4:3 */
	int video_quality;	/* 0 standard, 1 high */
	bool audio;
	bool audio_separate;	/* sound in its own .m4a next to the video */
	/* last state */
	int camera;		/* index into jc_sensors */
	int mode;		/* 0 photo, 1 video */
};

void jc_settings_load(struct jc_settings *s);
void jc_settings_save(const struct jc_settings *s);
double jc_photo_aspect(const struct jc_settings *s);	/* width / height, upright portrait */
double jc_video_aspect(const struct jc_settings *s);
void jc_video_size(const struct jc_settings *s, int *w, int *h);	/* portrait */

/* automatic exposure and white balance */
struct jc_ctrl {
	double exposure;	/* lines */
	double gain;		/* analogue, factor */
	double dgain;		/* digital, in the shaders */
	float wb[3];
	bool exposure_dirty;
	int settled;		/* updates in a row with the exposure near its target */
	char info[96];
	/* manual settings, from jc_settings */
	int wb_mode, iso, shutter;
	double ev;
};

void jc_ctrl_reset(struct jc_ctrl *a, const struct jc_cam *c);
void jc_ctrl_settings(struct jc_ctrl *a, const struct jc_settings *s);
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
	bool hold;		/* exposure still moving: sharpness means little, don't refocus */
	unsigned since;		/* frames since the last state change */
};

void jc_af_reset(struct jc_af *f, const struct jc_cam *c);
void jc_af_start(struct jc_af *f, const struct jc_cam *c, const float *roi);
void jc_af_update(struct jc_af *f, struct jc_cam *c, double sharpness);
bool jc_af_scanning(const struct jc_af *f);

/* jpeg writer, runs in a worker thread; frees rgba */
void jc_save_async(uint8_t *rgba, int w, int h, int quality, void (*done)(const char *path,
		   void *thumb_rgba, int tw, int th, void *user), void *user);
char *jc_media_path(const char *dir_kind, const char *prefix, const char *ext);

/* video recorder: h.264 (x264) + aac in mp4, encoding and sound capture in their own threads */
struct jc_rec;

struct jc_rec *jc_rec_start(int w, int h, double fps, int quality, bool audio, bool separate,
			    char **err);
void jc_rec_frame(struct jc_rec *r, const uint8_t *nv12, int64_t t_us);	/* copies */
/* finishes in the background, then calls done(path) on the main loop */
void jc_rec_stop(struct jc_rec *r, void (*done)(const char *path, void *user), void *user);
