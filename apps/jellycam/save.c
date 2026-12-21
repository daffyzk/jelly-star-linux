// SPDX-License-Identifier: MIT
/* jpeg encoding in a worker thread, into ~/Pictures/Camera; file names for photos and videos */
#include "jellycam.h"

#include <glib.h>
#include <glib/gstdio.h>
#include <jpeglib.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

#define THUMB 160

struct job {
	uint8_t *rgba;
	int w, h, quality;
	void (*done)(const char *path, void *thumb, int tw, int th, void *user);
	void *user;
	char *path;
	uint8_t *thumb;
	int tw, th;
};

static gboolean finish(gpointer data)
{
	struct job *j = data;

	j->done(j->path, j->thumb, j->tw, j->th, j->user);
	g_free(j->path);
	g_free(j);
	return G_SOURCE_REMOVE;
}

/* <xdg dir>/Camera/<prefix>_<date>_<time>[_n].<ext>; dir_kind "pictures" or "videos" */
char *jc_media_path(const char *dir_kind, const char *prefix, const char *ext)
{
	bool video = g_str_equal(dir_kind, "videos");
	const char *base = g_get_user_special_dir(video ? G_USER_DIRECTORY_VIDEOS
						       : G_USER_DIRECTORY_PICTURES);
	g_autofree char *fallback = g_build_filename(g_get_home_dir(),
						     video ? "Videos" : "Pictures", NULL);
	g_autofree char *dir = g_build_filename(base ? base : fallback, "Camera", NULL);
	g_autoptr(GDateTime) now = g_date_time_new_now_local();
	g_autofree char *stamp = g_date_time_format(now, "%Y%m%d_%H%M%S");
	char *path;

	g_mkdir_with_parents(dir, 0755);
	path = g_strdup_printf("%s/%s_%s.%s", dir, prefix, stamp, ext);
	for (int n = 1; g_file_test(path, G_FILE_TEST_EXISTS); n++) {
		g_free(path);
		path = g_strdup_printf("%s/%s_%s_%d.%s", dir, prefix, stamp, n, ext);
	}
	return path;
}

static int write_jpeg(const char *path, const uint8_t *rgba, int w, int h, int quality)
{
	struct jpeg_compress_struct ci;
	struct jpeg_error_mgr err;
	char *tmp = g_strconcat(path, ".part", NULL);
	FILE *f = fopen(tmp, "wb");

	if (!f) {
		g_free(tmp);
		return -1;
	}
	ci.err = jpeg_std_error(&err);
	jpeg_create_compress(&ci);
	jpeg_stdio_dest(&ci, f);
	ci.image_width = w;
	ci.image_height = h;
	ci.input_components = 4;
	ci.in_color_space = JCS_EXT_RGBX;
	jpeg_set_defaults(&ci);
	jpeg_set_quality(&ci, quality, TRUE);
	jpeg_start_compress(&ci, TRUE);
	while (ci.next_scanline < ci.image_height) {
		JSAMPROW row = (JSAMPROW)(rgba + (size_t)ci.next_scanline * w * 4);

		jpeg_write_scanlines(&ci, &row, 1);
	}
	jpeg_finish_compress(&ci);
	jpeg_destroy_compress(&ci);
	fclose(f);
	g_rename(tmp, path);
	g_free(tmp);
	return 0;
}

static gpointer worker(gpointer data)
{
	struct job *j = data;
	int step;

	j->path = jc_media_path("pictures", "IMG", "jpg");
	if (write_jpeg(j->path, j->rgba, j->w, j->h, j->quality) < 0)
		g_printerr("jellycam: cannot write %s\n", j->path);

	/* square centre crop for the round gallery button: nearest sample */
	{
		int side = j->w < j->h ? j->w : j->h;
		int x0 = (j->w - side) / 2, y0 = (j->h - side) / 2;

		step = side / THUMB;
		if (step < 1)
			step = 1;
		j->tw = j->th = side / step;
		j->thumb = g_malloc((size_t)j->tw * j->th * 4);
		for (int y = 0; y < j->th; y++)
			for (int x = 0; x < j->tw; x++)
				memcpy(j->thumb + 4 * (y * j->tw + x),
				       j->rgba + 4 * ((size_t)(y0 + y * step) * j->w +
						      (size_t)(x0 + x * step)), 4);
	}
	free(j->rgba);
	g_idle_add(finish, j);
	return NULL;
}

void jc_save_async(uint8_t *rgba, int w, int h, int quality,
		   void (*done)(const char *path, void *thumb, int tw, int th, void *user), void *user)
{
	struct job *j = g_new0(struct job, 1);

	j->rgba = rgba;
	j->w = w;
	j->h = h;
	j->quality = quality;
	j->done = done;
	j->user = user;
	g_thread_unref(g_thread_new("jellycam-save", worker, j));
}
