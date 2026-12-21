// SPDX-License-Identifier: MIT
/*
 * video recorder. the main loop hands over nv12 frames with their capture times; an encoder
 * thread turns them into h.264 (x264 through libavcodec) and a sound thread reads the microphone
 * (pulseaudio api, served by pipewire) into aac. both go into one mp4, or the sound into its own
 * .m4a next to it. timestamps: video from the camera's capture times, sound from the samples
 * read, placed on the same clock (CLOCK_MONOTONIC) once at the start.
 */
#include "jellycam.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <pulse/error.h>
#include <pulse/simple.h>
#include <stdio.h>
#include <string.h>

#define NSLOT 6
#define RATE 48000
#define CH 2

struct jc_rec {
	int w, h;
	double fps;
	char *path, *apath;

	AVFormatContext *oc, *aoc;	/* aoc: separate sound file, or null */
	AVCodecContext *venc, *aenc;
	AVStream *vst, *ast;
	GMutex mux;

	/* frames waiting for the encoder */
	GMutex lock;
	GCond cond;
	uint8_t *slot[NSLOT];
	int64_t slot_t[NSLOT];
	int head, count;
	bool stopping;
	int64_t t0;		/* capture time of the first frame, -1 before it */
	unsigned frames, dropped;

	pa_simple *pa;
	GThread *vthread, *athread;
	void (*done)(const char *path, void *user);
	void *user;
};

static void write_packet(struct jc_rec *r, AVFormatContext *oc, AVStream *st, AVCodecContext *enc,
			 AVPacket *pkt)
{
	av_packet_rescale_ts(pkt, enc->time_base, st->time_base);
	pkt->stream_index = st->index;
	g_mutex_lock(&r->mux);
	av_interleaved_write_frame(oc, pkt);
	g_mutex_unlock(&r->mux);
}

static void drain(struct jc_rec *r, AVCodecContext *enc, AVFormatContext *oc, AVStream *st,
		  AVFrame *f)
{
	AVPacket *pkt = av_packet_alloc();

	if (avcodec_send_frame(enc, f) >= 0)
		while (avcodec_receive_packet(enc, pkt) >= 0)
			write_packet(r, oc, st, enc, pkt);
	av_packet_free(&pkt);
}

static gpointer video_thread(gpointer data)
{
	struct jc_rec *r = data;
	AVFrame *f = av_frame_alloc();

	f->format = AV_PIX_FMT_NV12;
	f->width = r->w;
	f->height = r->h;
	f->linesize[0] = r->w;
	f->linesize[1] = r->w;
	for (;;) {
		uint8_t *buf;
		int64_t t;

		g_mutex_lock(&r->lock);
		while (!r->count && !r->stopping)
			g_cond_wait(&r->cond, &r->lock);
		if (!r->count) {
			g_mutex_unlock(&r->lock);
			break;
		}
		buf = r->slot[r->head];
		t = r->slot_t[r->head];
		g_mutex_unlock(&r->lock);

		f->data[0] = buf;
		f->data[1] = buf + (size_t)r->w * r->h;
		f->pts = t - r->t0;
		drain(r, r->venc, r->oc, r->vst, f);

		g_mutex_lock(&r->lock);
		r->head = (r->head + 1) % NSLOT;
		r->count--;
		g_mutex_unlock(&r->lock);
	}
	drain(r, r->venc, r->oc, r->vst, NULL);
	av_frame_free(&f);
	return NULL;
}

static gpointer audio_thread(gpointer data)
{
	struct jc_rec *r = data;
	AVFormatContext *oc = r->aoc ? r->aoc : r->oc;
	int n = r->aenc->frame_size > 0 ? r->aenc->frame_size : 1024;
	int16_t *pcm = g_new(int16_t, (size_t)n * CH);
	AVFrame *f = av_frame_alloc();
	int64_t next = -1;	/* pts of the next chunk, in samples */

	f->format = AV_SAMPLE_FMT_FLTP;
	f->nb_samples = n;
	f->sample_rate = RATE;
	av_channel_layout_default(&f->ch_layout, CH);
	av_frame_get_buffer(f, 0);
	for (;;) {
		int err;
		int64_t now, t0;
		bool stop;

		if (pa_simple_read(r->pa, pcm, (size_t)n * CH * 2, &err) < 0) {
			fprintf(stderr, "jellycam: microphone: %s\n", pa_strerror(err));
			break;
		}
		now = g_get_monotonic_time();
		g_mutex_lock(&r->lock);
		stop = r->stopping;
		t0 = r->t0;
		g_mutex_unlock(&r->lock);
		if (stop)
			break;
		if (t0 < 0)
			continue;	/* no picture yet */
		if (next < 0) {
			/* when this chunk's first sample was heard, on the camera's clock */
			int64_t lat = (int64_t)pa_simple_get_latency(r->pa, &err);
			int64_t start = now - lat - (int64_t)n * 1000000 / RATE;

			next = (start - t0) * RATE / 1000000;
		}
		if (next < 0) {
			/* sound from before the first frame: line up again on the next chunk */
			next = -1;
			continue;
		}
		av_frame_make_writable(f);
		for (int i = 0; i < n; i++)
			for (int c = 0; c < CH; c++)
				((float *)f->data[c])[i] = pcm[i * CH + c] / 32768.0f;
		f->pts = next;
		next += n;
		drain(r, r->aenc, oc, r->ast, f);
	}
	drain(r, r->aenc, oc, r->ast, NULL);
	av_frame_free(&f);
	g_free(pcm);
	return NULL;
}

static int open_muxer(AVFormatContext **oc, const char *path, const char *fmt)
{
	if (avformat_alloc_output_context2(oc, NULL, fmt, path) < 0)
		return -1;
	if (avio_open(&(*oc)->pb, path, AVIO_FLAG_WRITE) < 0)
		return -1;
	return 0;
}

static int start_muxer(AVFormatContext *oc)
{
	AVDictionary *o = NULL;
	int ret;

	/* index at the front, so the file plays while it is copied or streamed */
	av_dict_set(&o, "movflags", "+faststart", 0);
	ret = avformat_write_header(oc, &o);
	av_dict_free(&o);
	return ret;
}

static void close_muxer(AVFormatContext **oc, bool trailer)
{
	if (!*oc)
		return;
	if (trailer)
		av_write_trailer(*oc);
	if ((*oc)->pb)
		avio_closep(&(*oc)->pb);
	avformat_free_context(*oc);
	*oc = NULL;
}

static void free_rec(struct jc_rec *r)
{
	avcodec_free_context(&r->venc);
	avcodec_free_context(&r->aenc);
	if (r->pa)
		pa_simple_free(r->pa);
	for (int i = 0; i < NSLOT; i++)
		g_free(r->slot[i]);
	g_mutex_clear(&r->mux);
	g_mutex_clear(&r->lock);
	g_cond_clear(&r->cond);
	g_free(r->path);
	g_free(r->apath);
	g_free(r);
}

static int open_video(struct jc_rec *r, int quality, char **err)
{
	const AVCodec *codec = avcodec_find_encoder_by_name("libx264");
	AVCodecContext *e;
	double pixel_rate = (double)r->w * r->h * r->fps;

	if (!codec) {
		*err = g_strdup("No H.264 encoder (libx264) in ffmpeg.");
		return -1;
	}
	e = r->venc = avcodec_alloc_context3(codec);
	e->width = r->w;
	e->height = r->h;
	e->pix_fmt = AV_PIX_FMT_NV12;
	e->time_base = (AVRational){ 1, 1000000 };
	e->framerate = (AVRational){ (int)(r->fps + 0.5), 1 };
	e->gop_size = (int)(r->fps * 2 + 0.5);
	e->max_b_frames = 0;
	e->thread_count = 0;
	e->color_range = AVCOL_RANGE_MPEG;
	e->colorspace = AVCOL_SPC_BT709;
	e->color_primaries = AVCOL_PRI_BT709;
	e->color_trc = AVCOL_TRC_BT709;
	if (r->oc->oformat->flags & AVFMT_GLOBALHEADER)
		e->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	/* the cpu keeps up with 1080p30 only at x264's fastest preset */
	av_opt_set(e->priv_data, "preset", pixel_rate > 1280.0 * 720 * 30 ? "ultrafast" : "superfast",
		   0);
	av_opt_set(e->priv_data, "crf", quality ? "19" : "23", 0);
	/* noise at the fastest preset makes huge files: cap the rate (vbv) */
	e->rc_max_rate = quality ? 30000000 : 20000000;
	e->rc_buffer_size = (int)e->rc_max_rate * 2;
	if (avcodec_open2(e, codec, NULL) < 0) {
		*err = g_strdup("Could not start the H.264 encoder.");
		return -1;
	}
	r->vst = avformat_new_stream(r->oc, NULL);
	r->vst->time_base = e->time_base;
	avcodec_parameters_from_context(r->vst->codecpar, e);
	return 0;
}

static int open_audio(struct jc_rec *r, char **err)
{
	const AVCodec *codec = avcodec_find_encoder_by_name("aac");
	pa_sample_spec ss = { .format = PA_SAMPLE_S16LE, .rate = RATE, .channels = CH };
	pa_buffer_attr ba = { .maxlength = (uint32_t)-1, .fragsize = 1024 * CH * 2 };
	AVFormatContext *oc = r->aoc ? r->aoc : r->oc;
	AVCodecContext *e;
	int perr;

	r->pa = pa_simple_new(NULL, "Jellycam", PA_STREAM_RECORD, NULL, "video sound", &ss, NULL, &ba,
			      &perr);
	if (!r->pa) {
		*err = g_strdup_printf("Microphone unavailable: %s", pa_strerror(perr));
		return -1;
	}
	if (!codec) {
		*err = g_strdup("No AAC encoder in ffmpeg.");
		return -1;
	}
	e = r->aenc = avcodec_alloc_context3(codec);
	e->sample_fmt = AV_SAMPLE_FMT_FLTP;
	e->sample_rate = RATE;
	av_channel_layout_default(&e->ch_layout, CH);
	e->bit_rate = 128000;
	e->time_base = (AVRational){ 1, RATE };
	if (oc->oformat->flags & AVFMT_GLOBALHEADER)
		e->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
	if (avcodec_open2(e, codec, NULL) < 0) {
		*err = g_strdup("Could not start the AAC encoder.");
		return -1;
	}
	r->ast = avformat_new_stream(oc, NULL);
	r->ast->time_base = e->time_base;
	avcodec_parameters_from_context(r->ast->codecpar, e);
	return 0;
}

struct jc_rec *jc_rec_start(int w, int h, double fps, int quality, bool audio, bool separate,
			    char **err)
{
	struct jc_rec *r = g_new0(struct jc_rec, 1);

	*err = NULL;
	r->w = w;
	r->h = h;
	r->fps = fps;
	r->t0 = -1;
	g_mutex_init(&r->mux);
	g_mutex_init(&r->lock);
	g_cond_init(&r->cond);
	for (int i = 0; i < NSLOT; i++)
		r->slot[i] = g_malloc((size_t)w * h * 3 / 2);

	r->path = jc_media_path("videos", "VID", "mp4");
	if (open_muxer(&r->oc, r->path, "mp4") < 0) {
		*err = g_strdup_printf("Cannot write %s", r->path);
		goto fail;
	}
	if (audio && separate) {
		g_autofree char *stem = g_strndup(r->path, strlen(r->path) - 4);

		r->apath = g_strconcat(stem, ".m4a", NULL);
		if (open_muxer(&r->aoc, r->apath, "ipod") < 0) {
			*err = g_strdup_printf("Cannot write %s", r->apath);
			goto fail;
		}
	}
	if (open_video(r, quality, err) < 0)
		goto fail;
	if (audio && open_audio(r, err) < 0) {
		/* record without sound rather than not at all; err says why */
		avcodec_free_context(&r->aenc);
		if (r->pa) {
			pa_simple_free(r->pa);
			r->pa = NULL;
		}
		close_muxer(&r->aoc, false);
		if (r->apath)
			g_unlink(r->apath);
		g_clear_pointer(&r->apath, g_free);
		r->ast = NULL;
	}
	if (start_muxer(r->oc) < 0 || (r->aoc && start_muxer(r->aoc) < 0)) {
		g_free(*err);
		*err = g_strdup("Could not start the video file.");
		goto fail;
	}
	r->vthread = g_thread_new("jellycam-video", video_thread, r);
	if (r->aenc)
		r->athread = g_thread_new("jellycam-sound", audio_thread, r);
	return r;

fail:
	close_muxer(&r->oc, false);
	close_muxer(&r->aoc, false);
	g_unlink(r->path);
	if (r->apath)
		g_unlink(r->apath);
	free_rec(r);
	return NULL;
}

void jc_rec_frame(struct jc_rec *r, const uint8_t *nv12, int64_t t_us)
{
	g_mutex_lock(&r->lock);
	if (r->t0 < 0)
		r->t0 = t_us;
	if (r->count == NSLOT || t_us < r->t0) {
		/* the encoder fell behind: drop the frame, the file just holds the last one longer */
		r->dropped++;
	} else {
		int i = (r->head + r->count) % NSLOT;

		memcpy(r->slot[i], nv12, (size_t)r->w * r->h * 3 / 2);
		r->slot_t[i] = t_us;
		r->count++;
		r->frames++;
		g_cond_signal(&r->cond);
	}
	g_mutex_unlock(&r->lock);
}

static gboolean finished(gpointer data)
{
	struct jc_rec *r = data;

	if (r->done)
		r->done(r->frames ? r->path : NULL, r->user);
	free_rec(r);
	return G_SOURCE_REMOVE;
}

static gpointer finish_thread(gpointer data)
{
	struct jc_rec *r = data;

	g_mutex_lock(&r->lock);
	r->stopping = true;
	g_cond_signal(&r->cond);
	g_mutex_unlock(&r->lock);
	g_thread_join(r->vthread);
	if (r->athread)
		g_thread_join(r->athread);
	close_muxer(&r->oc, true);
	close_muxer(&r->aoc, true);
	fprintf(stderr, "jellycam: %s: %u frames, %u dropped\n", r->path, r->frames, r->dropped);
	/* no frames (the screen was off, say): keep no empty file */
	if (!r->frames) {
		g_unlink(r->path);
		if (r->apath)
			g_unlink(r->apath);
	}
	g_idle_add(finished, r);
	return NULL;
}

/* done gets the video's path, or NULL when nothing was recorded */
void jc_rec_stop(struct jc_rec *r, void (*done)(const char *path, void *user), void *user)
{
	r->done = done;
	r->user = user;
	g_thread_unref(g_thread_new("jellycam-finish", finish_thread, r));
}
