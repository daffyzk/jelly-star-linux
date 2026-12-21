// SPDX-License-Identifier: MIT
/* settings in ~/.config/jellycam/settings.ini: read at start, written on every change */
#include "jellycam.h"

#include <glib.h>
#include <glib/gstdio.h>

static char *path(void)
{
	return g_build_filename(g_get_user_config_dir(), "jellycam", "settings.ini", NULL);
}

static int get_int(GKeyFile *k, const char *group, const char *key, int def, int lo, int hi)
{
	GError *e = NULL;
	int v = g_key_file_get_integer(k, group, key, &e);

	if (e) {
		g_error_free(e);
		return def;
	}
	return v < lo ? lo : v > hi ? hi : v;
}

static double get_double(GKeyFile *k, const char *group, const char *key, double def, double lo,
			 double hi)
{
	GError *e = NULL;
	double v = g_key_file_get_double(k, group, key, &e);

	if (e) {
		g_error_free(e);
		return def;
	}
	return v < lo ? lo : v > hi ? hi : v;
}

static bool get_bool(GKeyFile *k, const char *group, const char *key, bool def)
{
	GError *e = NULL;
	bool v = g_key_file_get_boolean(k, group, key, &e);

	if (e) {
		g_error_free(e);
		return def;
	}
	return v;
}

void jc_settings_load(struct jc_settings *s)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *p = path();

	g_key_file_load_from_file(k, p, G_KEY_FILE_NONE, NULL);
	s->photo_aspect = get_int(k, "photo", "aspect", 0, 0, 2);
	s->photo_size = get_int(k, "photo", "size", 0, 0, 1);
	s->photo_quality = get_int(k, "photo", "quality", 92, 50, 100);
	s->wb = get_int(k, "exposure", "white-balance", JC_WB_AUTO, 0, JC_WB_FLUORESCENT);
	s->iso = get_int(k, "exposure", "iso", 0, 0, 6400);
	s->shutter = get_int(k, "exposure", "shutter", 0, 0, 8000);
	s->ev = get_double(k, "exposure", "ev", 0, -2, 2);
	s->video_res = get_int(k, "video", "resolution", 1080, 720, 1080) >= 1080 ? 1080 : 720;
	s->video_fps = get_int(k, "video", "fps", 30, 24, 60);
	s->video_aspect = get_int(k, "video", "aspect", 0, 0, 1);
	s->video_quality = get_int(k, "video", "quality", 0, 0, 1);
	s->audio = get_bool(k, "video", "audio", true);
	s->audio_separate = get_bool(k, "video", "audio-separate", false);
	s->camera = get_int(k, "state", "camera", 0, 0, 1);
	s->mode = get_int(k, "state", "mode", 0, 0, 1);
}

void jc_settings_save(const struct jc_settings *s)
{
	g_autoptr(GKeyFile) k = g_key_file_new();
	g_autofree char *p = path();
	g_autofree char *dir = g_path_get_dirname(p);

	g_key_file_set_comment(k, NULL, NULL,
			       " jellycam settings; the app rewrites this file when they change", NULL);
	g_key_file_set_integer(k, "photo", "aspect", s->photo_aspect);
	g_key_file_set_comment(k, "photo", "aspect", " 0 4:3, 1 16:9, 2 1:1", NULL);
	g_key_file_set_integer(k, "photo", "size", s->photo_size);
	g_key_file_set_comment(k, "photo", "size", " 0 full resolution, 1 half", NULL);
	g_key_file_set_integer(k, "photo", "quality", s->photo_quality);
	g_key_file_set_integer(k, "exposure", "white-balance", s->wb);
	g_key_file_set_comment(k, "exposure", "white-balance",
			       " 0 auto, 1 daylight, 2 cloudy, 3 tungsten, 4 fluorescent", NULL);
	g_key_file_set_integer(k, "exposure", "iso", s->iso);
	g_key_file_set_comment(k, "exposure", "iso", " 0 auto", NULL);
	g_key_file_set_integer(k, "exposure", "shutter", s->shutter);
	g_key_file_set_comment(k, "exposure", "shutter", " 0 auto, else 1/n of a second", NULL);
	g_key_file_set_double(k, "exposure", "ev", s->ev);
	g_key_file_set_integer(k, "video", "resolution", s->video_res);
	g_key_file_set_integer(k, "video", "fps", s->video_fps);
	g_key_file_set_integer(k, "video", "aspect", s->video_aspect);
	g_key_file_set_comment(k, "video", "aspect", " 0 16:9, 1 4:3", NULL);
	g_key_file_set_integer(k, "video", "quality", s->video_quality);
	g_key_file_set_comment(k, "video", "quality", " 0 standard, 1 high", NULL);
	g_key_file_set_boolean(k, "video", "audio", s->audio);
	g_key_file_set_boolean(k, "video", "audio-separate", s->audio_separate);
	g_key_file_set_integer(k, "state", "camera", s->camera);
	g_key_file_set_integer(k, "state", "mode", s->mode);
	g_mkdir_with_parents(dir, 0755);
	if (!g_key_file_save_to_file(k, p, NULL))
		g_printerr("jellycam: cannot write %s\n", p);
}

/* the picture is upright portrait, so 4:3 is 3 wide by 4 tall */
double jc_photo_aspect(const struct jc_settings *s)
{
	static const double a[] = { 3.0 / 4.0, 9.0 / 16.0, 1.0 };

	return a[s->photo_aspect];
}

double jc_video_aspect(const struct jc_settings *s)
{
	return s->video_aspect ? 3.0 / 4.0 : 9.0 / 16.0;
}

void jc_video_size(const struct jc_settings *s, int *w, int *h)
{
	int res = s->video_res;

	/* software h.264 keeps up with 1080p at 30 fps, not at 60 */
	if (s->video_fps > 30)
		res = 720;
	*w = res;
	*h = s->video_aspect ? res * 4 / 3 : res * 16 / 9;
}
