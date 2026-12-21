// SPDX-License-Identifier: MIT
/*
 * gpu side: camera buffers imported as r16 textures (no copies), and three passes
 *   preview  2x2 binned debayer, scaled into the window
 *   stats    64x48 grid of raw channel means for exposure and white balance
 *   sharp    focus measure: gradient energy over the focus region, in blocks
 *   photo    full resolution demosaic (malvar-he-cutler), read back for the jpeg
 */
#define _GNU_SOURCE
#include "jellycam.h"

#include <drm_fourcc.h>
#include <fcntl.h>
#include <glib.h>
#include <linux/dma-buf.h>
#include <linux/udmabuf.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char vs_src[] =
	"#version 300 es\n"
	"void main() {\n"
	"	vec2 p = vec2(gl_VertexID == 1 ? 3.0 : -1.0, gl_VertexID == 2 ? 3.0 : -1.0);\n"
	"	gl_Position = vec4(p, 0.0, 1.0);\n"
	"}\n";

/* shared by all fragment shaders */
static const char fs_common[] =
	"#version 300 es\n"
	"precision highp float;\n"
	"precision highp int;\n"
	"uniform highp sampler2D raw;\n"
	"uniform ivec2 size;\n"		/* sensor pixels */
	"uniform ivec2 red;\n"		/* red site in the bayer cell */
	"uniform int turns;\n"		/* clockwise quarter turns, sensor to picture */
	"uniform bool mirror;\n"
	"uniform float black;\n"
	"uniform vec3 wb;\n"
	"uniform mat3 ccm;\n"
	"uniform float flash;\n"
	"uniform float dgain;\n"
	"uniform float rawscale;\n"	/* 65535 for the camera's r16 buffers, 1 for float copies */
	"uniform vec4 crop;\n"		/* part of the upright picture in use */
	"out vec4 color;\n"
	"float px(ivec2 p) {\n"
	"	p = clamp(p, ivec2(0), size - 1);\n"
	"	return texelFetch(raw, p, 0).r * rawscale;\n"
	"}\n"
	/* picture position (top-left origin, picture size osz) to sensor position */
	"vec2 to_sensor(vec2 o, vec2 osz) {\n"
	"	if (mirror) o.x = osz.x - o.x;\n"
	"	vec2 s = vec2(size);\n"
	"	if (turns == 1) return vec2(o.y, s.y - o.x);\n"
	"	if (turns == 2) return vec2(s.x - o.x, s.y - o.y);\n"
	"	if (turns == 3) return vec2(s.x - o.y, o.x);\n"
	"	return o;\n"
	"}\n"
	"vec2 picture_size() {\n"
	"	return (turns & 1) == 1 ? vec2(size.yx) : vec2(size);\n"
	"}\n"
	/* raw 10-bit rgb to display srgb */
	"vec3 process(vec3 c) {\n"
	"	vec3 n = max(c - black, 0.0) / (1023.0 - black);\n"
	"	float hi = smoothstep(0.85, 0.98, max(n.r, max(n.g, n.b)));\n"
	"	vec3 o = max(ccm * (n * dgain * wb), 0.0);\n"
	/* near clipping the channel ratios are wrong: fade towards white instead of tinting */
	"	o = mix(o, vec3(max(o.r, max(o.g, o.b))), hi);\n"
	"	o = clamp(o, 0.0, 1.0);\n"
	"	vec3 s = mix(12.92 * o, 1.055 * pow(o, vec3(1.0 / 2.4)) - 0.055, step(0.0031308, o));\n"
	"	return mix(s, vec3(1.0), flash);\n"
	"}\n"
	/* debayer one 2x2 cell (top-left at p, even) */
	"vec3 cell(ivec2 p) {\n"
	"	ivec2 b = ivec2(1) - red;\n"
	"	float r = px(p + red), bl = px(p + b);\n"
	"	float g = 0.5 * (px(p + ivec2(b.x, red.y)) + px(p + ivec2(red.x, b.y)));\n"
	"	return vec3(r, g, bl);\n"
	"}\n"
	"vec3 med3(vec3 a, vec3 b, vec3 c) {\n"
	"	return max(min(a, b), min(max(a, b), c));\n"
	"}\n"
	/*
	 * per channel median of five cells spread over what one screen pixel covers: drops hot
	 * pixels and most colour speckle, which a single cell per screen pixel shows
	 */
	"vec3 cell_clean(ivec2 p, int st) {\n"
	"	vec3 a = cell(p + ivec2(-st, 0)), b = cell(p + ivec2(st, 0));\n"
	"	vec3 c = cell(p + ivec2(0, -st)), d = cell(p + ivec2(0, st));\n"
	"	return med3(cell(p), max(min(a, b), min(c, d)), min(max(a, b), max(c, d)));\n"
	"}\n";

static const char fs_preview[] =
	"uniform vec4 rect;\n"	/* picture area in window pixels: x, y (top), w, h */
	"uniform float view_h;\n"
	"uniform int step2;\n"	/* cell spacing for the median, even */
	"uniform vec4 fbox;\n"	/* focus marker, window pixels */
	"uniform vec4 fcol;\n"
	"void main() {\n"
	"	vec2 w = vec2(gl_FragCoord.x, view_h - gl_FragCoord.y);\n"
	"	vec2 uv = (w - rect.xy) / rect.zw;\n"
	"	if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {\n"
	"		color = vec4(0.0, 0.0, 0.0, 1.0);\n"
	"		return;\n"
	"	}\n"
	"	vec2 s = to_sensor(crop.xy + uv * crop.zw, picture_size());\n"
	"	ivec2 p = (ivec2(s) / 2) * 2;\n"
	"	color = vec4(process(cell_clean(p, step2)), 1.0);\n"
	/* focus marker: corner brackets, 3 px thick, a quarter of the side long */
	"	if (fcol.a > 0.0) {\n"
	"		vec2 d = w - fbox.xy;\n"
	"		vec2 e = fbox.zw - d;\n"
	"		bool in_box = all(greaterThanEqual(d, vec2(0.0))) && all(greaterThanEqual(e, vec2(0.0)));\n"
	"		vec2 m = min(d, e);\n"
	"		float len = fbox.z * 0.25;\n"
	"		bool edge = min(m.x, m.y) < 3.0;\n"
	"		bool corner = max(m.x, m.y) < len;\n"
	"		if (in_box && edge && corner) color = vec4(mix(color.rgb, fcol.rgb, fcol.a), 1.0);\n"
	"	}\n"
	"}\n";

/*
 * focus measure. the region (sensor pixels) is split into n x n blocks; each texel samples an
 * 8x8 grid of 2x2 cells in its block and sums the luminance differences to the cells two pixels
 * right and down. r: gradient, g: luminance, both scaled down so fp16 holds them.
 */
static const char fs_sharp[] =
	"uniform vec4 roi;\n"
	"float lum(ivec2 p) {\n"
	"	return px(p) + px(p + ivec2(1, 0)) + px(p + ivec2(0, 1)) + px(p + ivec2(1, 1)) - 4.0 * black;\n"
	"}\n"
	"void main() {\n"
	"	vec2 bs = roi.zw / " G_STRINGIFY(JC_SHARP_N) ".0;\n"
	"	vec2 o = roi.xy + floor(gl_FragCoord.xy) * bs;\n"
	"	float g = 0.0, l = 0.0;\n"
	"	for (int j = 0; j < 8; j++)\n"
	"		for (int i = 0; i < 8; i++) {\n"
	"			ivec2 p = (ivec2(o + (vec2(i, j) + 0.5) * bs / 8.0) / 2) * 2;\n"
	"			float c = lum(p);\n"
	"			g += abs(c - lum(p + ivec2(2, 0))) + abs(c - lum(p + ivec2(0, 2)));\n"
	"			l += c;\n"
	"		}\n"
	"	color = vec4(g / 64.0 / 4096.0, l / 64.0 / 4096.0, 0.0, 1.0);\n"
	"}\n";

/* each stats texel averages a 4x4 grid of bayer cells from its part of the (unrotated) sensor */
static const char fs_stats[] =
	"void main() {\n"
	"	vec2 cellsz = vec2(size) / vec2(" G_STRINGIFY(JC_STATS_W) ".0, " G_STRINGIFY(JC_STATS_H) ".0);\n"
	"	vec2 o = floor(gl_FragCoord.xy) * cellsz;\n"
	"	vec3 sum = vec3(0.0);\n"
	"	float clipped = 0.0;\n"
	"	for (int j = 0; j < 4; j++)\n"
	"		for (int i = 0; i < 4; i++) {\n"
	"			ivec2 p = (ivec2(o + (vec2(i, j) + 0.5) * cellsz / 4.0) / 2) * 2;\n"
	"			vec3 c = max(cell(p) - black, 0.0) / (1023.0 - black);\n"
	"			sum += c;\n"
	"			clipped += step(0.95, max(c.r, max(c.g, c.b)));\n"
	"		}\n"
	"	color = vec4(sum / 16.0, clipped / 16.0);\n"
	"}\n";

/*
 * hot and dead pixels: clamp each pixel to the range of its eight same-colour neighbours (two
 * pixels away), plus some slack so real detail survives. writes raw counts to a float texture.
 */
static const char fs_dpc[] =
	"void main() {\n"
	"	ivec2 p = ivec2(gl_FragCoord.xy);\n"
	"	float c = px(p);\n"
	"	float lo = 1e9, hi = 0.0;\n"
	"	for (int j = -2; j <= 2; j += 2)\n"
	"		for (int i = -2; i <= 2; i += 2) {\n"
	"			if (i == 0 && j == 0) continue;\n"
	"			float v = px(p + ivec2(i, j));\n"
	"			lo = min(lo, v);\n"
	"			hi = max(hi, v);\n"
	"		}\n"
	"	float slack = 16.0 + 0.25 * (hi - black);\n"
	"	color = vec4(clamp(c, lo - slack, hi + slack), 0.0, 0.0, 1.0);\n"
	"}\n";

/* malvar, he and cutler, "high-quality linear interpolation for demosaicing of bayer images" */
static const char fs_photo[] =
	"vec3 demosaic(ivec2 p) {\n"
	"	float C = px(p);\n"
	"	float N = px(p + ivec2(0, -1)), S = px(p + ivec2(0, 1));\n"
	"	float W = px(p + ivec2(-1, 0)), E = px(p + ivec2(1, 0));\n"
	"	float NN = px(p + ivec2(0, -2)), SS = px(p + ivec2(0, 2));\n"
	"	float WW = px(p + ivec2(-2, 0)), EE = px(p + ivec2(2, 0));\n"
	"	float D = px(p + ivec2(-1, -1)) + px(p + ivec2(1, -1)) +\n"
	"		  px(p + ivec2(-1, 1)) + px(p + ivec2(1, 1));\n"
	"	ivec2 ph = (p - red + 2) & 1;\n"
	"	float cross = (4.0 * C + 2.0 * (N + S + E + W) - (NN + SS + EE + WW)) / 8.0;\n"
	"	float diag = (6.0 * C + 2.0 * D - 1.5 * (NN + SS + EE + WW)) / 8.0;\n"
	"	float horiz = (5.0 * C + 4.0 * (W + E) - (WW + EE) - D + 0.5 * (NN + SS)) / 8.0;\n"
	"	float vert = (5.0 * C + 4.0 * (N + S) - (NN + SS) - D + 0.5 * (WW + EE)) / 8.0;\n"
	"	if (ph == ivec2(0, 0)) return vec3(C, cross, diag);\n"	/* red site */
	"	if (ph == ivec2(1, 1)) return vec3(diag, cross, C);\n"	/* blue site */
	"	if (ph == ivec2(1, 0)) return vec3(horiz, C, vert);\n"	/* green, red row */
	"	return vec3(vert, C, horiz);\n"				/* green, blue row */
	"}\n"
	"uniform vec2 outsize;\n"
	"uniform int sampling;\n"	/* 0 demosaic, 1 one 2x2 cell, 2 median of cells */
	"uniform int step2;\n"
	"void main() {\n"
	/* row 0 of the framebuffer is the first row read back: the top of the picture */
	"	vec2 o = crop.xy + (floor(gl_FragCoord.xy) + 0.5) * crop.zw / outsize;\n"
	"	vec2 s = to_sensor(o, picture_size());\n"
	"	vec3 c;\n"
	"	if (sampling == 0) c = demosaic(ivec2(floor(s)));\n"
	"	else if (sampling == 1) c = cell((ivec2(s) / 2) * 2);\n"
	"	else c = cell_clean((ivec2(s) / 2) * 2, step2);\n"
	"	color = vec4(process(c), 1.0);\n"
	"}\n";

/*
 * video: rgb (rows from the top) to nv12, bt.709 limited range. each output texel packs four
 * bytes, so a plain rgba read-back gives the planes byte for byte. y: w/4 x h; uv: w/4 x h/2,
 * two cb/cr pairs per texel, each the mean of a 2x2 block.
 */
static const char fs_yplane[] =
	"uniform highp sampler2D rgb;\n"
	"float luma(ivec2 p) {\n"
	"	vec3 c = texelFetch(rgb, p, 0).rgb;\n"
	"	return (16.0 + 219.0 * dot(c, vec3(0.2126, 0.7152, 0.0722))) / 255.0;\n"
	"}\n"
	"void main() {\n"
	"	ivec2 p = ivec2(gl_FragCoord.xy) * ivec2(4, 1);\n"
	"	color = vec4(luma(p), luma(p + ivec2(1, 0)), luma(p + ivec2(2, 0)), luma(p + ivec2(3, 0)));\n"
	"}\n";

/* the preview while recording: the finished video picture, scaled into the window */
static const char fs_rgbview[] =
	"uniform highp sampler2D rgb;\n"
	"uniform vec4 rect;\n"
	"uniform float view_h;\n"
	"uniform vec4 fbox;\n"
	"uniform vec4 fcol;\n"
	"void main() {\n"
	"	vec2 w = vec2(gl_FragCoord.x, view_h - gl_FragCoord.y);\n"
	"	vec2 uv = (w - rect.xy) / rect.zw;\n"
	"	if (any(lessThan(uv, vec2(0.0))) || any(greaterThan(uv, vec2(1.0)))) {\n"
	"		color = vec4(0.0, 0.0, 0.0, 1.0);\n"
	"		return;\n"
	"	}\n"
	"	color = vec4(texture(rgb, uv).rgb, 1.0);\n"
	"	if (fcol.a > 0.0) {\n"
	"		vec2 d = w - fbox.xy;\n"
	"		vec2 e = fbox.zw - d;\n"
	"		vec2 m = min(d, e);\n"
	"		if (min(m.x, m.y) >= 0.0 && min(m.x, m.y) < 3.0 && max(m.x, m.y) < fbox.z * 0.25)\n"
	"			color = vec4(mix(color.rgb, fcol.rgb, fcol.a), 1.0);\n"
	"	}\n"
	"}\n";

static const char fs_uvplane[] =
	"uniform highp sampler2D rgb;\n"
	"vec2 chroma(ivec2 p) {\n"
	"	vec3 c = 0.25 * (texelFetch(rgb, p, 0).rgb + texelFetch(rgb, p + ivec2(1, 0), 0).rgb +\n"
	"		texelFetch(rgb, p + ivec2(0, 1), 0).rgb + texelFetch(rgb, p + ivec2(1, 1), 0).rgb);\n"
	"	float cb = dot(c, vec3(-0.1146, -0.3854, 0.5));\n"
	"	float cr = dot(c, vec3(0.5, -0.4542, -0.0458));\n"
	"	return (128.0 + 224.0 * vec2(cb, cr)) / 255.0;\n"
	"}\n"
	"void main() {\n"
	"	ivec2 p = ivec2(gl_FragCoord.xy) * ivec2(4, 2);\n"
	"	color = vec4(chroma(p), chroma(p + ivec2(2, 0)));\n"
	"}\n";

static GLuint compile(GLenum type, const char *a, const char *b)
{
	const char *src[2] = { a, b };
	GLuint s = glCreateShader(type);
	GLint ok;

	glShaderSource(s, b ? 2 : 1, src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[2048];

		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		fprintf(stderr, "jellycam: shader: %s\n", log);
		return 0;
	}
	return s;
}

static GLuint program(const char *fs)
{
	GLuint v = compile(GL_VERTEX_SHADER, vs_src, NULL);
	GLuint f = compile(GL_FRAGMENT_SHADER, fs_common, fs);
	GLuint p;
	GLint ok;

	if (!v || !f)
		return 0;
	p = glCreateProgram();
	glAttachShader(p, v);
	glAttachShader(p, f);
	glLinkProgram(p);
	glDeleteShader(v);
	glDeleteShader(f);
	glGetProgramiv(p, GL_LINK_STATUS, &ok);
	if (!ok) {
		char log[2048];

		glGetProgramInfoLog(p, sizeof(log), NULL, log);
		fprintf(stderr, "jellycam: link: %s\n", log);
		return 0;
	}
	return p;
}

int jc_gl_init(struct jc_gl *g)
{
	g->preview = program(fs_preview);
	g->stats = program(fs_stats);
	g->photo = program(fs_photo);
	g->dpc = program(fs_dpc);
	g->sharp = program(fs_sharp);
	g->yplane = program(fs_yplane);
	g->uvplane = program(fs_uvplane);
	g->rgbview = program(fs_rgbview);
	if (!g->preview || !g->stats || !g->photo || !g->dpc || !g->sharp || !g->yplane ||
	    !g->uvplane || !g->rgbview)
		return -1;
	glGenVertexArrays(1, &g->vao);

	glGenTextures(1, &g->stats_tex);
	glBindTexture(GL_TEXTURE_2D, g->stats_tex);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA8, JC_STATS_W, JC_STATS_H);
	glGenFramebuffers(1, &g->stats_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, g->stats_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->stats_tex, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
		return -1;

	glGenTextures(1, &g->sharp_tex);
	glBindTexture(GL_TEXTURE_2D, g->sharp_tex);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_RGBA16F, JC_SHARP_N, JC_SHARP_N);
	glGenFramebuffers(1, &g->sharp_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, g->sharp_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, g->sharp_tex, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		/* no float render target: autofocus is off, the camera still works */
		fprintf(stderr, "jellycam: no fp16 render target, autofocus disabled\n");
		glDeleteFramebuffers(1, &g->sharp_fbo);
		g->sharp_fbo = 0;
	}
	return 0;
}

int jc_gl_import(struct jc_gl *g, const struct jc_cam *c)
{
	EGLDisplay d = eglGetCurrentDisplay();

	for (unsigned i = 0; i < c->nbuf; i++) {
		EGLAttrib a[] = {
			EGL_WIDTH, c->s->width, EGL_HEIGHT, c->s->height,
			EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_R16,
			EGL_DMA_BUF_PLANE0_FD_EXT, c->dmabuf[i],
			EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
			EGL_DMA_BUF_PLANE0_PITCH_EXT, c->stride,
			EGL_NONE,
		};

		g->img[i] = eglCreateImage(d, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
		if (!g->img[i]) {
			fprintf(stderr, "jellycam: dma-buf import failed (0x%x)\n", eglGetError());
			return -1;
		}
		glGenTextures(1, &g->tex[i]);
		glBindTexture(GL_TEXTURE_2D, g->tex[i]);
		glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, g->img[i]);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
		g->ntex = i + 1;
	}
	return 0;
}

void jc_gl_release(struct jc_gl *g)
{
	EGLDisplay d = eglGetCurrentDisplay();

	for (unsigned i = 0; i < g->ntex; i++) {
		glDeleteTextures(1, &g->tex[i]);
		eglDestroyImage(d, g->img[i]);
	}
	g->ntex = 0;
}

static void setup(GLuint prog, GLuint tex, const struct jc_cam *c, const struct jc_proc *p)
{
	const struct jc_sensor *s = c->s;

	glUseProgram(prog);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, tex);
	glUniform1i(glGetUniformLocation(prog, "raw"), 0);
	glUniform2i(glGetUniformLocation(prog, "size"), s->width, s->height);
	glUniform2i(glGetUniformLocation(prog, "red"), s->red_x, s->red_y);
	glUniform1i(glGetUniformLocation(prog, "turns"), s->quarter_turns);
	glUniform1i(glGetUniformLocation(prog, "mirror"), s->mirror);
	glUniform1f(glGetUniformLocation(prog, "black"), s->black);
	glUniform1f(glGetUniformLocation(prog, "rawscale"), 65535.0f);
	glUniform4fv(glGetUniformLocation(prog, "crop"), 1, c->crop);
	if (p) {
		glUniform1f(glGetUniformLocation(prog, "dgain"), p->dgain);
		glUniform3fv(glGetUniformLocation(prog, "wb"), 1, p->wb);
		glUniformMatrix3fv(glGetUniformLocation(prog, "ccm"), 1, GL_TRUE, p->ccm);
		glUniform1f(glGetUniformLocation(prog, "flash"), p->flash);
	}
}

static void draw(GLuint vao)
{
	glBindVertexArray(vao);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glBindVertexArray(0);
}

/* where the picture sits in the window: fitted, at the top so the controls sit below it */
static void picture_rect(const struct jc_cam *c, int view_w, int view_h, float rect[4],
			 float *pw_out, float *ph_out)
{
	const struct jc_sensor *s = c->s;
	float pw = (s->quarter_turns & 1) ? s->height : s->width;
	float ph = (s->quarter_turns & 1) ? s->width : s->height;
	float cw = c->crop[2], ch = c->crop[3];
	float k = view_w / cw < view_h / ch ? view_w / cw : view_h / ch;
	float rw = cw * k, rh = ch * k;

	rect[0] = (view_w - rw) / 2;
	rect[1] = rh < view_h * 0.8f ? (view_h - rh) / 2 : 0;
	rect[2] = rw;
	rect[3] = rh;
	*pw_out = pw;
	*ph_out = ph;
}

/* same mapping as to_sensor() in the shaders */
void jc_gl_view_to_sensor(const struct jc_cam *c, int view_w, int view_h, float x, float y,
			  float *sx, float *sy)
{
	const struct jc_sensor *s = c->s;
	float rect[4], pw, ph, ox, oy, W = s->width, H = s->height;

	picture_rect(c, view_w, view_h, rect, &pw, &ph);
	ox = c->crop[0] + (x - rect[0]) / rect[2] * c->crop[2];
	oy = c->crop[1] + (y - rect[1]) / rect[3] * c->crop[3];
	if (s->mirror)
		ox = pw - ox;
	switch (s->quarter_turns) {
	case 1: *sx = oy; *sy = H - ox; break;
	case 2: *sx = W - ox; *sy = H - oy; break;
	case 3: *sx = W - oy; *sy = ox; break;
	default: *sx = ox; *sy = oy; break;
	}
}

void jc_gl_sensor_to_view(const struct jc_cam *c, int view_w, int view_h, float sx, float sy,
			  float *x, float *y)
{
	const struct jc_sensor *s = c->s;
	float rect[4], pw, ph, ox, oy, W = s->width, H = s->height;

	picture_rect(c, view_w, view_h, rect, &pw, &ph);
	switch (s->quarter_turns) {
	case 1: ox = H - sy; oy = sx; break;
	case 2: ox = W - sx; oy = H - sy; break;
	case 3: ox = sy; oy = W - sx; break;
	default: ox = sx; oy = sy; break;
	}
	if (s->mirror)
		ox = pw - ox;
	*x = rect[0] + (ox - c->crop[0]) / c->crop[2] * rect[2];
	*y = rect[1] + (oy - c->crop[1]) / c->crop[3] * rect[3];
}

void jc_gl_preview(struct jc_gl *g, const struct jc_cam *c, int index, const struct jc_proc *p,
		   int view_w, int view_h)
{
	float rect[4], pw, ph, rw;

	picture_rect(c, view_w, view_h, rect, &pw, &ph);
	rw = rect[2];
	pw = c->crop[2];
	glViewport(0, 0, view_w, view_h);
	setup(g->preview, g->tex[index], c, p);
	glUniform4fv(glGetUniformLocation(g->preview, "rect"), 1, rect);
	glUniform1f(glGetUniformLocation(g->preview, "view_h"), view_h);
	glUniform4fv(glGetUniformLocation(g->preview, "fbox"), 1, p->fbox);
	glUniform4fv(glGetUniformLocation(g->preview, "fcol"), 1, p->fcol);
	/* sensor pixels per screen pixel, half of it rounded to whole bayer cells */
	{
		int st = (int)(pw / rw / 2.0f) & ~1;

		glUniform1i(glGetUniformLocation(g->preview, "step2"), st < 2 ? 2 : st);
	}
	draw(g->vao);
}

void jc_gl_stats(struct jc_gl *g, const struct jc_cam *c, int index, uint8_t *out)
{
	glBindFramebuffer(GL_FRAMEBUFFER, g->stats_fbo);
	glViewport(0, 0, JC_STATS_W, JC_STATS_H);
	setup(g->stats, g->tex[index], c, NULL);
	draw(g->vao);
	glReadPixels(0, 0, JC_STATS_W, JC_STATS_H, GL_RGBA, GL_UNSIGNED_BYTE, out);
}

double jc_gl_sharpness(struct jc_gl *g, const struct jc_cam *c, int index, const float roi[4])
{
	float out[JC_SHARP_N * JC_SHARP_N * 4];
	double gs = 0, ls = 0;

	if (!g->sharp_fbo)
		return 0;
	glBindFramebuffer(GL_FRAMEBUFFER, g->sharp_fbo);
	glViewport(0, 0, JC_SHARP_N, JC_SHARP_N);
	setup(g->sharp, g->tex[index], c, NULL);
	glUniform4fv(glGetUniformLocation(g->sharp, "roi"), 1, roi);
	draw(g->vao);
	glReadPixels(0, 0, JC_SHARP_N, JC_SHARP_N, GL_RGBA, GL_FLOAT, out);
	for (int i = 0; i < JC_SHARP_N * JC_SHARP_N; i++) {
		gs += out[4 * i];
		ls += out[4 * i + 1];
	}
	/* contrast relative to brightness, so exposure changes move it little */
	return ls > 1e-3 ? gs / ls : 0;
}

/* the picture pass, shared by photos and video: crop, scale and colour into the bound target */
static void picture_pass(struct jc_gl *g, const struct jc_cam *c, GLuint src, bool float_src,
			 const struct jc_proc *p, int w, int h)
{
	float k = c->crop[2] / w;	/* sensor pixels per output pixel */
	int sampling = k < 1.4f ? 0 : k < 2.6f ? 1 : 2;
	int st = (int)(k / 2) & ~1;

	glViewport(0, 0, w, h);
	setup(g->photo, src, c, p);
	if (float_src)
		glUniform1f(glGetUniformLocation(g->photo, "rawscale"), 1.0f);
	glUniform2f(glGetUniformLocation(g->photo, "outsize"), (float)w, (float)h);
	glUniform1i(glGetUniformLocation(g->photo, "sampling"), sampling);
	glUniform1i(glGetUniformLocation(g->photo, "step2"), st < 2 ? 2 : st);
	draw(g->vao);
}

uint8_t *jc_gl_photo(struct jc_gl *g, const struct jc_cam *c, int index, const struct jc_proc *p,
		     float scale, int *w, int *h)
{
	const struct jc_sensor *s = c->s;
	int pw = ((int)(c->crop[2] * scale)) & ~1;
	int ph = ((int)(c->crop[3] * scale)) & ~1;
	GLuint fbo, rb, fixed = 0, fixed_fbo = 0, src = g->tex[index];
	uint8_t *rgba = malloc((size_t)pw * ph * 4);
	struct jc_proc q = *p;

	if (!rgba)
		return NULL;
	q.flash = 0;

	/* pass 1: hot pixel clean-up into a float copy of the raw frame */
	glGenTextures(1, &fixed);
	glBindTexture(GL_TEXTURE_2D, fixed);
	glTexStorage2D(GL_TEXTURE_2D, 1, GL_R16F, s->width, s->height);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glGenFramebuffers(1, &fixed_fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fixed_fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, fixed, 0);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE) {
		glViewport(0, 0, s->width, s->height);
		setup(g->dpc, src, c, &q);
		draw(g->vao);
		src = fixed;
	} else {
		fprintf(stderr, "jellycam: no float render target, photo without hot pixel fix\n");
	}

	/* pass 2: demosaic and colour, rotated to the upright picture */
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, pw, ph);
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		fprintf(stderr, "jellycam: photo framebuffer %dx%d incomplete\n", pw, ph);
		free(rgba);
		rgba = NULL;
	} else {
		picture_pass(g, c, src, src == fixed, &q, pw, ph);
		glReadPixels(0, 0, pw, ph, GL_RGBA, GL_UNSIGNED_BYTE, rgba);
	}
	glDeleteFramebuffers(1, &fbo);
	glDeleteRenderbuffers(1, &rb);
	glDeleteFramebuffers(1, &fixed_fbo);
	glDeleteTextures(1, &fixed);
	*w = pw;
	*h = ph;
	return rgba;
}

static GLuint target(GLenum fmt, int w, int h, GLuint *fbo)
{
	GLuint t;

	glGenTextures(1, &t);
	glBindTexture(GL_TEXTURE_2D, t);
	glTexStorage2D(GL_TEXTURE_2D, 1, fmt, w, h);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
	glGenFramebuffers(1, fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t, 0);
	return t;
}

/* a linear rgba8 render target in a udmabuf, at offset */
static int vbuf_target(struct jc_gl *g, int buf, int plane, int w, int h, size_t offset)
{
	EGLDisplay d = eglGetCurrentDisplay();
	EGLAttrib a[] = {
		EGL_WIDTH, w, EGL_HEIGHT, h,
		EGL_LINUX_DRM_FOURCC_EXT, DRM_FORMAT_ABGR8888,
		EGL_DMA_BUF_PLANE0_FD_EXT, g->vbuf_dmabuf[buf],
		EGL_DMA_BUF_PLANE0_OFFSET_EXT, (EGLAttrib)offset,
		EGL_DMA_BUF_PLANE0_PITCH_EXT, g->vbuf_pitch,
		EGL_NONE,
	};
	EGLImage img = eglCreateImage(d, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, NULL, a);
	GLuint *tex = plane ? &g->uv_tex[buf] : &g->y_tex[buf];
	GLuint *fbo = plane ? &g->uv_fbo[buf] : &g->y_fbo[buf];

	if (!img)
		return -1;
	g->vbuf_img[buf * 2 + plane] = img;
	glGenTextures(1, tex);
	glBindTexture(GL_TEXTURE_2D, *tex);
	glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
	glGenFramebuffers(1, fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, *fbo);
	glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, *tex, 0);
	return glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE ? 0 : -1;
}

/* the nv12 planes in two udmabufs: memfd pages the cpu reads cached, the gpu writes directly */
static int vbuf_setup(struct jc_gl *g, int w, int h)
{
	int u = open("/dev/udmabuf", O_RDWR | O_CLOEXEC);

	if (u < 0)
		return -1;
	g->vbuf_pitch = ((unsigned)w + 63) & ~63u;
	g->vbuf_size = ((size_t)g->vbuf_pitch * h * 3 / 2 + 4095) & ~(size_t)4095;
	for (int b = 0; b < 2; b++) {
		struct udmabuf_create c = { 0 };
		int fd = memfd_create("jellycam-nv12", MFD_ALLOW_SEALING | MFD_CLOEXEC);

		g->vbuf_fd[b] = fd;
		if (fd < 0 || ftruncate(fd, (off_t)g->vbuf_size) < 0 ||
		    fcntl(fd, F_ADD_SEALS, F_SEAL_SHRINK) < 0)
			goto fail;
		c.memfd = fd;
		c.flags = UDMABUF_FLAGS_CLOEXEC;
		c.size = g->vbuf_size;
		g->vbuf_dmabuf[b] = ioctl(u, UDMABUF_CREATE, &c);
		if (g->vbuf_dmabuf[b] < 0)
			goto fail;
		g->vbuf_map[b] = mmap(NULL, g->vbuf_size, PROT_READ, MAP_SHARED, fd, 0);
		if (g->vbuf_map[b] == MAP_FAILED) {
			g->vbuf_map[b] = NULL;
			goto fail;
		}
		if (vbuf_target(g, b, 0, w / 4, h, 0) < 0 ||
		    vbuf_target(g, b, 1, w / 4, h / 2, (size_t)g->vbuf_pitch * h) < 0)
			goto fail;
	}
	close(u);
	return 0;
fail:
	close(u);
	return -1;
}

int jc_gl_video_setup(struct jc_gl *g, int w, int h)
{
	jc_gl_video_release(g);
	if (w % 4 || h % 2)
		return -1;
	g->vw = w;
	g->vh = h;
	g->rgb_tex = target(GL_RGBA8, w, h, &g->rgb_fbo);
	/* the preview scales it while recording */
	glBindTexture(GL_TEXTURE_2D, g->rgb_tex);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
	glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
	for (int b = 0; b < 2; b++)
		g->vbuf_fd[b] = g->vbuf_dmabuf[b] = -1;
	g->zero_copy = !getenv("JELLYCAM_NO_UDMABUF") && vbuf_setup(g, w, h) == 0;
	if (!g->zero_copy) {
		fprintf(stderr, "jellycam: no udmabuf render target, video uses read-back\n");
		jc_gl_video_release(g);
		g->vw = w;
		g->vh = h;
		for (int b = 0; b < 2; b++)
			g->vbuf_fd[b] = g->vbuf_dmabuf[b] = -1;
		g->rgb_tex = target(GL_RGBA8, w, h, &g->rgb_fbo);
		glBindTexture(GL_TEXTURE_2D, g->rgb_tex);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
		glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
		g->y_tex[0] = target(GL_RGBA8, w / 4, h, &g->y_fbo[0]);
		g->uv_tex[0] = target(GL_RGBA8, w / 4, h / 2, &g->uv_fbo[0]);
		if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
			jc_gl_video_release(g);
			return -1;
		}
	}
	g->vbuf_cur = 0;
	return 0;
}

void jc_gl_video_release(struct jc_gl *g)
{
	EGLDisplay d = eglGetCurrentDisplay();

	if (!g->vw)
		return;
	glDeleteFramebuffers(1, &g->rgb_fbo);
	glDeleteTextures(1, &g->rgb_tex);
	glDeleteFramebuffers(2, g->y_fbo);
	glDeleteFramebuffers(2, g->uv_fbo);
	glDeleteTextures(2, g->y_tex);
	glDeleteTextures(2, g->uv_tex);
	memset(g->y_fbo, 0, sizeof(g->y_fbo));
	memset(g->uv_fbo, 0, sizeof(g->uv_fbo));
	memset(g->y_tex, 0, sizeof(g->y_tex));
	memset(g->uv_tex, 0, sizeof(g->uv_tex));
	for (int i = 0; i < 4; i++) {
		if (g->vbuf_img[i])
			eglDestroyImage(d, g->vbuf_img[i]);
		g->vbuf_img[i] = NULL;
	}
	for (int b = 0; b < 2; b++) {
		if (g->vbuf_fence[b])
			glDeleteSync(g->vbuf_fence[b]);
		g->vbuf_fence[b] = NULL;
		if (g->vbuf_map[b])
			munmap(g->vbuf_map[b], g->vbuf_size);
		g->vbuf_map[b] = NULL;
		if (g->vbuf_dmabuf[b] >= 0)
			close(g->vbuf_dmabuf[b]);
		if (g->vbuf_fd[b] >= 0)
			close(g->vbuf_fd[b]);
		g->vbuf_dmabuf[b] = g->vbuf_fd[b] = -1;
	}
	g->zero_copy = false;
	g->vw = g->vh = 0;
}

static void plane(struct jc_gl *g, GLuint prog, GLuint fbo, int w, int h)
{
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glViewport(0, 0, w, h);
	glUseProgram(prog);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, g->rgb_tex);
	glUniform1i(glGetUniformLocation(prog, "rgb"), 0);
	draw(g->vao);
}

/* copies buffer b out as packed nv12, once the gpu is done with it */
static void vbuf_read(struct jc_gl *g, int b, uint8_t *nv12)
{
	struct dma_buf_sync s = { .flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_READ };
	const uint8_t *src = g->vbuf_map[b];
	size_t w = (size_t)g->vw;

	glClientWaitSync(g->vbuf_fence[b], GL_SYNC_FLUSH_COMMANDS_BIT, 1000000000);
	glDeleteSync(g->vbuf_fence[b]);
	g->vbuf_fence[b] = NULL;
	/* drop stale cpu cache lines over what the gpu wrote */
	ioctl(g->vbuf_dmabuf[b], DMA_BUF_IOCTL_SYNC, &s);
	for (int y = 0; y < g->vh * 3 / 2; y++)
		memcpy(nv12 + y * w, src + (size_t)y * g->vbuf_pitch, w);
	s.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_READ;
	ioctl(g->vbuf_dmabuf[b], DMA_BUF_IOCTL_SYNC, &s);
}

/*
 * renders this frame's video picture as nv12. with udmabuf the result is handed over one
 * frame later (the previous frame's comes back now); with read-back it is this frame.
 * returns false when there is nothing to hand over yet.
 */
bool jc_gl_video_frame(struct jc_gl *g, const struct jc_cam *c, int index, const struct jc_proc *p,
		       int64_t ts, uint8_t *nv12, int64_t *nv12_ts)
{
	struct jc_proc q = *p;
	int b = g->vbuf_cur, prev = b ^ 1;
	bool got = false;

	q.flash = 0;
	glBindFramebuffer(GL_FRAMEBUFFER, g->rgb_fbo);
	picture_pass(g, c, g->tex[index], false, &q, g->vw, g->vh);
	if (!g->zero_copy) {
		plane(g, g->yplane, g->y_fbo[0], g->vw / 4, g->vh);
		glReadPixels(0, 0, g->vw / 4, g->vh, GL_RGBA, GL_UNSIGNED_BYTE, nv12);
		plane(g, g->uvplane, g->uv_fbo[0], g->vw / 4, g->vh / 2);
		glReadPixels(0, 0, g->vw / 4, g->vh / 2, GL_RGBA, GL_UNSIGNED_BYTE,
			     nv12 + (size_t)g->vw * g->vh);
		*nv12_ts = ts;
		return true;
	}
	if (g->vbuf_fence[b])	/* not handed over yet: drop it */
		glDeleteSync(g->vbuf_fence[b]);
	plane(g, g->yplane, g->y_fbo[b], g->vw / 4, g->vh);
	plane(g, g->uvplane, g->uv_fbo[b], g->vw / 4, g->vh / 2);
	g->vbuf_fence[b] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	g->vbuf_ts[b] = ts;
	glFlush();
	if (g->vbuf_fence[prev]) {
		vbuf_read(g, prev, nv12);
		*nv12_ts = g->vbuf_ts[prev];
		got = true;
	}
	g->vbuf_cur = prev;
	return got;
}

/* forget frames still in the read-back pipeline (a new recording starts clean) */
void jc_gl_video_reset(struct jc_gl *g)
{
	for (int b = 0; b < 2; b++) {
		if (g->vbuf_fence[b])
			glDeleteSync(g->vbuf_fence[b]);
		g->vbuf_fence[b] = NULL;
	}
}

/* the preview from this frame's video picture */
void jc_gl_preview_video(struct jc_gl *g, const struct jc_cam *c, const struct jc_proc *p,
			 int view_w, int view_h)
{
	float rect[4], pw, ph;

	picture_rect(c, view_w, view_h, rect, &pw, &ph);
	glViewport(0, 0, view_w, view_h);
	glUseProgram(g->rgbview);
	glActiveTexture(GL_TEXTURE0);
	glBindTexture(GL_TEXTURE_2D, g->rgb_tex);
	glUniform1i(glGetUniformLocation(g->rgbview, "rgb"), 0);
	glUniform4fv(glGetUniformLocation(g->rgbview, "rect"), 1, rect);
	glUniform1f(glGetUniformLocation(g->rgbview, "view_h"), view_h);
	glUniform4fv(glGetUniformLocation(g->rgbview, "fbox"), 1, p->fbox);
	glUniform4fv(glGetUniformLocation(g->rgbview, "fcol"), 1, p->fcol);
	draw(g->vao);
}
