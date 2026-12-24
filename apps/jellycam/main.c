// SPDX-License-Identifier: MIT
/* jellycam window: live preview, photo and video, settings, camera switch, last capture */
#include "jellycam.h"

#include <fcntl.h>
#include <gio/gunixfdlist.h>
#include <glib-unix.h>
#include <signal.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

struct app {
	GtkApplication *gapp;
	GtkWidget *win, *stack, *area, *thumb, *thumb_pic, *info, *msg, *timer;
	GtkWidget *shutter, *switch_btn, *settings_btn, *photo_btn, *video_btn;
	struct jc_settings set;
	struct jc_cam cam;
	struct jc_gl gl;
	struct jc_ctrl ctrl;
	struct jc_proc proc;
	struct jc_af af;
	int vw, vh;		/* last drawn window size, pixels */
	guint fd_src;
	bool gl_ok, running, photo_wanted, debug;
	bool power_down, volume_down;	/* hardware keys held */
	bool power_chord;		/* another key went down while power was held */
	int saving;
	char *last_path;
	uint8_t stats[JC_STATS_W * JC_STATS_H * 4];
	gint64 fps_t0;
	unsigned fps_n;
	float fps;

	/* video */
	struct jc_rec *rec;
	uint8_t *nv12;
	gint64 rec_t0;
	guint timer_src, msg_src;
	bool finishing;		/* a recording is being written out */
	GLsync buf_fence[JC_NBUF];	/* gpu still reading this camera buffer (video) */
	double t_video, t_render;	/* debug: summed milliseconds over the last 30 frames */
	unsigned t_n;
	bool close_after;	/* close the window once it is */

	/* background: the camera is let go while nobody can see it */
	bool hidden;		/* the compositor suspended the window (other workspace) */
	bool dark;		/* the panel is off (bl_power) */
	bool paused;		/* the camera was stopped for one of the above */
	guint dark_src;
	int sleep_lock;		/* logind sleep inhibitor held while recording, or -1 */
};

static bool video_mode(const struct app *a)
{
	return a->set.mode == 1;
}

/*
 * every camera frame as it arrives, whether or not the screen draws: exposure, white balance
 * and focus, then video. doing this on the display's refresh would drop frames whenever
 * camera and display rates beat against each other, and stop with the screen off.
 */
static void camera_frame(int index, int64_t ts_us, void *user)
{
	struct app *a = user;
	gint64 t;
	int64_t ts;

	if (!a->running)
		return;
	gtk_gl_area_make_current(GTK_GL_AREA(a->area));

	/* exposure and white balance hold still while the lens sweeps */
	if (!jc_af_scanning(&a->af)) {
		jc_gl_stats(&a->gl, &a->cam, index, a->stats);
		jc_ctrl_update(&a->ctrl, &a->cam, a->stats);
		/* the sensor applies new settings a couple of frames later */
		if (a->cam.frames % 3 == 0)
			jc_ctrl_apply(&a->ctrl, &a->cam);
	}
	if (a->cam.focus_max) {
		/* while exposure moves, sharpness changes with it: no (re)focusing then */
		a->af.hold = a->ctrl.settled < 4;
		/* first focus once exposure has settled */
		if (a->af.state == JC_AF_OFF && a->cam.frames >= 15 && !a->af.hold)
			jc_af_start(&a->af, &a->cam, NULL);
		jc_af_update(&a->af, &a->cam, jc_gl_sharpness(&a->gl, &a->cam, index, a->af.roi));
	}
	if (++a->fps_n == 30) {
		gint64 now = g_get_monotonic_time();

		if (a->debug && a->cam.frames % 120 < 30)
			fprintf(stderr, "exposure: %s\n", a->ctrl.info);

		a->fps = 30e6f / (float)(now - a->fps_t0);
		a->fps_t0 = now;
		a->fps_n = 0;
	}

	if (!a->rec || !a->nv12)
		return;
	t = g_get_monotonic_time();
	memcpy(a->proc.wb, a->ctrl.wb, sizeof(a->proc.wb));
	a->proc.dgain = (float)a->ctrl.dgain;
	if (jc_gl_video_frame(&a->gl, &a->cam, index, &a->proc, ts_us, a->nv12, &ts))
		jc_rec_frame(a->rec, a->nv12, ts);
	if (a->buf_fence[index])
		glDeleteSync(a->buf_fence[index]);
	a->buf_fence[index] = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
	glFlush();
	a->t_video += (g_get_monotonic_time() - t) / 1000.0;
}

/* the driver may write into a buffer again: the gpu must be done reading it */
static void buffer_back(int index, void *user)
{
	struct app *a = user;

	if (!a->buf_fence[index])
		return;
	gtk_gl_area_make_current(GTK_GL_AREA(a->area));
	glClientWaitSync(a->buf_fence[index], GL_SYNC_FLUSH_COMMANDS_BIT, 100000000);
	glDeleteSync(a->buf_fence[index]);
	a->buf_fence[index] = NULL;
}

static gboolean on_frame(gint fd, GIOCondition cond, gpointer data)
{
	struct app *a = data;

	(void)fd;
	(void)cond;
	if (jc_cam_dequeue(&a->cam)) {
		gtk_gl_area_queue_render(GTK_GL_AREA(a->area));
		if (a->debug && a->cam.frames % 8 == 0) {
			g_autofree char *t = g_strdup_printf(
				"%s %ux%u %.1f/%.1f fps  %s  af %d@%d", a->cam.s->name, a->cam.s->width,
				a->cam.s->height, a->fps, a->cam.fps, a->ctrl.info, a->af.state, a->af.pos);

			gtk_label_set_text(GTK_LABEL(a->info), t);
		}
	}
	return G_SOURCE_CONTINUE;
}

static gboolean hide_msg(gpointer data)
{
	struct app *a = data;

	gtk_widget_set_visible(a->msg, FALSE);
	a->msg_src = 0;
	return G_SOURCE_REMOVE;
}

/* a message over the preview; seconds 0 keeps it until the next one */
static void show_msg(struct app *a, const char *text, unsigned seconds)
{
	if (a->msg_src)
		g_source_remove(a->msg_src);
	a->msg_src = 0;
	gtk_label_set_text(GTK_LABEL(a->msg), text ? text : "");
	gtk_widget_set_visible(a->msg, text != NULL);
	if (text && seconds)
		a->msg_src = g_timeout_add_seconds(seconds, hide_msg, a);
}

static void stop_camera(struct app *a)
{
	if (!a->running)
		return;
	g_source_remove(a->fd_src);
	a->fd_src = 0;
	gtk_gl_area_make_current(GTK_GL_AREA(a->area));
	for (int i = 0; i < JC_NBUF; i++) {
		if (a->buf_fence[i])
			glDeleteSync(a->buf_fence[i]);
		a->buf_fence[i] = NULL;
	}
	a->cam.on_requeue = NULL;
	a->cam.on_frame = NULL;
	jc_gl_video_release(&a->gl);
	jc_gl_release(&a->gl);
	jc_cam_close(&a->cam);
	g_clear_pointer(&a->nv12, g_free);
	a->running = false;
}

static void start_camera(struct app *a)
{
	const struct jc_sensor *s = &jc_sensors[a->set.camera];
	struct jc_mode m = s->photo;
	double fps = 0;

	if (!a->gl_ok)
		return;
	if (video_mode(a)) {
		m = a->set.video_aspect ? s->video43 : s->video169;
		fps = a->set.video_fps;
	}
	if (jc_cam_open(&a->cam, s, m, fps) < 0) {
		show_msg(a, "Camera unavailable: another app may be using it.", 0);
		return;
	}
	gtk_gl_area_make_current(GTK_GL_AREA(a->area));
	if (jc_gl_import(&a->gl, &a->cam) < 0) {
		jc_cam_close(&a->cam);
		show_msg(a, "Could not hand camera frames to the GPU.", 0);
		return;
	}
	if (video_mode(a)) {
		int w, h;

		jc_video_size(&a->set, &w, &h);
		jc_cam_set_crop(&a->cam, jc_video_aspect(&a->set));
		if (jc_gl_video_setup(&a->gl, w, h) < 0)
			show_msg(a, "Video setup failed on the GPU.", 4);
		else
			a->nv12 = g_malloc((size_t)w * h * 3 / 2);
	} else {
		jc_cam_set_crop(&a->cam, jc_photo_aspect(&a->set));
	}
	jc_ctrl_reset(&a->ctrl, &a->cam);
	jc_ctrl_settings(&a->ctrl, &a->set);
	jc_ctrl_apply(&a->ctrl, &a->cam);
	jc_af_reset(&a->af, &a->cam);
	memcpy(a->proc.ccm, s->ccm, sizeof(a->proc.ccm));
	a->cam.on_frame = camera_frame;
	a->cam.on_requeue = buffer_back;
	a->cam.user = a;
	a->fd_src = g_unix_fd_add(a->cam.fd, G_IO_IN, on_frame, a);
	a->running = true;
	show_msg(a, NULL, 0);
}

static void restart_camera(struct app *a)
{
	stop_camera(a);
	start_camera(a);
}

/*
 * nobody sees the preview with the window on another workspace or the panel off: stop the
 * stream so the sensor, the csi block and the privacy led go off and the phone can sleep.
 * a recording keeps going (and holds off sleep, see rec_start); the camera is let go once it
 * is written out.
 */
static void update_paused(struct app *a)
{
	bool away = a->hidden || a->dark;

	if (away && a->running && !a->rec && !a->finishing) {
		stop_camera(a);
		a->paused = true;
	} else if (!away && a->paused) {
		a->paused = false;
		start_camera(a);
	}
}

static void state_changed(GObject *obj, GParamSpec *ps, gpointer data)
{
	struct app *a = data;
	bool hidden = gdk_toplevel_get_state(GDK_TOPLEVEL(obj)) & GDK_TOPLEVEL_STATE_SUSPENDED;

	(void)ps;
	if (hidden != a->hidden) {
		a->hidden = hidden;
		update_paused(a);
	}
}

/* the panel's bl_power: 0 lit, anything else off. polled, sysfs sends no change events */
static bool panel_dark(void)
{
	char v[8] = { 0 };
	int fd = open("/sys/class/backlight/backlight/bl_power", O_RDONLY | O_CLOEXEC);
	ssize_t n;

	if (fd < 0)
		return false;
	n = read(fd, v, sizeof(v) - 1);
	close(fd);
	return n > 0 && v[0] != '0';
}

static gboolean dark_poll(gpointer data)
{
	struct app *a = data;
	bool dark = panel_dark();

	if (dark != a->dark) {
		a->dark = dark;
		update_paused(a);
	}
	return G_SOURCE_CONTINUE;
}

/* a logind "sleep" inhibitor in block mode: the phone stays awake while a video records */
static void sleep_lock_take(struct app *a)
{
	g_autoptr(GDBusConnection) bus = NULL;
	g_autoptr(GUnixFDList) fds = NULL;
	g_autoptr(GVariant) r = NULL;
	g_autoptr(GError) err = NULL;
	gint32 h;

	if (a->sleep_lock >= 0)
		return;
	bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
	if (bus)
		r = g_dbus_connection_call_with_unix_fd_list_sync(
			bus, "org.freedesktop.login1", "/org/freedesktop/login1",
			"org.freedesktop.login1.Manager", "Inhibit",
			g_variant_new("(ssss)", "sleep", "jellycam", "recording video", "block"),
			G_VARIANT_TYPE("(h)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, &fds, NULL, &err);
	if (!r) {
		fprintf(stderr, "jellycam: sleep inhibitor: %s\n", err ? err->message : "?");
		return;
	}
	g_variant_get(r, "(h)", &h);
	a->sleep_lock = g_unix_fd_list_get(fds, h, NULL);
}

static void sleep_lock_drop(struct app *a)
{
	if (a->sleep_lock >= 0)
		close(a->sleep_lock);
	a->sleep_lock = -1;
}

static void saved(const char *path, void *thumb, int tw, int th, void *user)
{
	struct app *a = user;
	g_autoptr(GBytes) bytes = g_bytes_new_take(thumb, (size_t)tw * th * 4);
	g_autoptr(GdkTexture) tex = gdk_memory_texture_new(tw, th, GDK_MEMORY_R8G8B8A8, bytes,
							    (size_t)tw * 4);

	gtk_image_set_from_paintable(GTK_IMAGE(a->thumb_pic), GDK_PAINTABLE(tex));
	g_free(a->last_path);
	a->last_path = g_strdup(path);
	a->saving--;
}

/* focus marker over the region: white while searching, green when sharp, yellow when nothing to focus on */
static void focus_marker(struct app *a)
{
	const float *r = a->af.roi;
	float x0, y0, x1, y1;
	float *col = a->proc.fcol;

	col[3] = 0;
	if (!a->cam.focus_max || a->af.state == JC_AF_OFF)
		return;
	if (jc_af_scanning(&a->af)) {
		col[0] = col[1] = col[2] = 1.0f;
		col[3] = 0.9f;
	} else if (a->af.since < 30) {
		bool ok = a->af.state == JC_AF_LOCKED;

		col[0] = ok ? 0.3f : 1.0f;
		col[1] = 0.9f;
		col[2] = ok ? 0.3f : 0.2f;
		col[3] = 0.9f;
	} else {
		return;
	}
	jc_gl_sensor_to_view(&a->cam, a->vw, a->vh, r[0], r[1], &x0, &y0);
	jc_gl_sensor_to_view(&a->cam, a->vw, a->vh, r[0] + r[2], r[1] + r[3], &x1, &y1);
	a->proc.fbox[0] = x0 < x1 ? x0 : x1;
	a->proc.fbox[1] = y0 < y1 ? y0 : y1;
	a->proc.fbox[2] = x0 < x1 ? x1 - x0 : x0 - x1;
	a->proc.fbox[3] = y0 < y1 ? y1 - y0 : y0 - y1;
}

static gboolean render(GtkGLArea *area, GdkGLContext *ctx, gpointer data)
{
	struct app *a = data;
	gint64 t_start = g_get_monotonic_time();
	int scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
	int vw = gtk_widget_get_width(GTK_WIDGET(area)) * scale;
	int vh = gtk_widget_get_height(GTK_WIDGET(area)) * scale;
	int previous = -1;
	bool fresh = false;

	(void)ctx;
	if (!a->running || (a->cam.pending < 0 && a->cam.shown < 0)) {
		glClearColor(0, 0, 0, 1);
		glClear(GL_COLOR_BUFFER_BIT);
		return TRUE;
	}
	if (a->cam.pending >= 0) {
		previous = a->cam.shown;
		a->cam.shown = a->cam.pending;
		a->cam.pending = -1;
		fresh = true;
	}
	memcpy(a->proc.wb, a->ctrl.wb, sizeof(a->proc.wb));
	a->proc.dgain = (float)a->ctrl.dgain;
	a->vw = vw;
	a->vh = vh;
	focus_marker(a);

	/* the shutter takes the frame that is on screen: no mode switch, no waiting */
	if (a->photo_wanted) {
		int w, h;
		uint8_t *rgba = jc_gl_photo(&a->gl, &a->cam, a->cam.shown, &a->proc,
					    a->set.photo_size ? 0.5f : 1.0f, &w, &h);

		a->photo_wanted = false;
		if (rgba) {
			a->saving++;
			jc_save_async(rgba, w, h, a->set.photo_quality, saved, a);
		}
		a->proc.flash = 1.0f;
	}

	gtk_gl_area_attach_buffers(area);
	/* while recording the video picture is already made: show that */
	if (a->rec && a->nv12)
		jc_gl_preview_video(&a->gl, &a->cam, &a->proc, vw, vh);
	else
		jc_gl_preview(&a->gl, &a->cam, a->cam.shown, &a->proc, vw, vh);
	if (a->proc.flash > 0) {
		a->proc.flash = a->proc.flash > 0.25f ? a->proc.flash - 0.25f : 0;
		gtk_gl_area_queue_render(area);
	}

	/* the gpu is done with the previous frame once this one is drawn */
	glFinish();
	if (previous >= 0 && previous != a->cam.shown)
		jc_cam_requeue(&a->cam, previous);
	if (fresh && a->debug) {
		a->t_render += (g_get_monotonic_time() - t_start) / 1000.0;
		if (++a->t_n == 30) {
			fprintf(stderr, "frame: render %.1f ms (video %.1f ms), %.1f fps\n",
				a->t_render / 30, a->t_video / 30, a->fps);
			a->t_render = a->t_video = 0;
			a->t_n = 0;
		}
	}
	return TRUE;
}

static void realize(GtkWidget *w, gpointer data)
{
	struct app *a = data;
	GtkGLArea *area = GTK_GL_AREA(w);

	gtk_gl_area_make_current(area);
	if (gtk_gl_area_get_error(area)) {
		show_msg(a, "No OpenGL ES 3 context.", 0);
		return;
	}
	a->gl_ok = jc_gl_init(&a->gl) == 0;
	if (!a->gl_ok) {
		show_msg(a, "Shader setup failed.", 0);
		return;
	}
	start_camera(a);
}

static void unrealize(GtkWidget *w, gpointer data)
{
	(void)w;
	stop_camera(data);
}

/* ------------------------------------------------------------------ video */

static void set_busy(struct app *a, bool busy)
{
	gtk_widget_set_sensitive(a->switch_btn, !busy);
	gtk_widget_set_sensitive(a->settings_btn, !busy);
	gtk_widget_set_sensitive(a->photo_btn, !busy);
	gtk_widget_set_sensitive(a->video_btn, !busy);
}

static gboolean tick(gpointer data)
{
	struct app *a = data;
	int s = (int)((g_get_monotonic_time() - a->rec_t0) / 1000000);
	g_autofree char *t = g_strdup_printf("%02d:%02d", s / 60, s % 60);

	gtk_label_set_text(GTK_LABEL(a->timer), t);
	return G_SOURCE_CONTINUE;
}

static void rec_done(const char *path, void *user)
{
	struct app *a = user;
	g_autofree char *base = path ? g_path_get_basename(path) : NULL;
	g_autofree char *m = path ? g_strdup_printf("Saved %s", base) : g_strdup("Nothing recorded");

	if (path) {
		g_free(a->last_path);
		a->last_path = g_strdup(path);
	}
	a->finishing = false;
	sleep_lock_drop(a);
	set_busy(a, false);
	gtk_widget_remove_css_class(a->shutter, "finishing");
	show_msg(a, m, 3);
	if (a->close_after) {
		gtk_window_destroy(GTK_WINDOW(a->win));
		return;
	}
	update_paused(a);
}

static void rec_stop(struct app *a)
{
	if (!a->rec)
		return;
	jc_rec_stop(a->rec, rec_done, a);
	a->rec = NULL;
	a->finishing = true;
	if (a->timer_src)
		g_source_remove(a->timer_src);
	a->timer_src = 0;
	gtk_widget_set_visible(a->timer, FALSE);
	gtk_widget_remove_css_class(a->shutter, "recording");
	gtk_widget_add_css_class(a->shutter, "finishing");
}

static void rec_start(struct app *a)
{
	g_autofree char *err = NULL;
	int w, h;

	if (!a->running || !a->nv12 || a->finishing)
		return;
	jc_video_size(&a->set, &w, &h);
	gtk_gl_area_make_current(GTK_GL_AREA(a->area));
	jc_gl_video_reset(&a->gl);
	a->rec = jc_rec_start(w, h, a->cam.fps, a->set.video_quality, a->set.audio,
			      a->set.audio_separate, &err);
	if (err)
		show_msg(a, err, 4);
	if (!a->rec)
		return;
	a->rec_t0 = g_get_monotonic_time();
	gtk_label_set_text(GTK_LABEL(a->timer), "00:00");
	gtk_widget_set_visible(a->timer, TRUE);
	a->timer_src = g_timeout_add(500, tick, a);
	sleep_lock_take(a);
	gtk_widget_add_css_class(a->shutter, "recording");
	set_busy(a, true);
}

/* ------------------------------------------------------------------ controls */

static void shutter(GtkButton *b, gpointer data)
{
	struct app *a = data;

	(void)b;
	if (!a->running)
		return;
	if (video_mode(a)) {
		if (a->rec)
			rec_stop(a);
		else
			rec_start(a);
		return;
	}
	if (a->saving < 3) {
		a->photo_wanted = true;
		gtk_gl_area_queue_render(GTK_GL_AREA(a->area));
	}
}

/* tap on the preview: focus on that spot */
static void tapped(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
	struct app *a = data;
	const struct jc_sensor *s;
	int scale = gtk_widget_get_scale_factor(a->area);
	float sx, sy, roi[4];

	(void)g;
	(void)n;
	if (!a->running || !a->cam.focus_max || !a->vw)
		return;
	s = a->cam.s;
	jc_gl_view_to_sensor(&a->cam, a->vw, a->vh, (float)x * scale, (float)y * scale, &sx, &sy);
	if (sx < 0 || sy < 0 || sx >= s->width || sy >= s->height)
		return;
	roi[2] = roi[3] = s->height * 0.2f;
	roi[0] = sx - roi[2] / 2;
	roi[1] = sy - roi[3] / 2;
	if (roi[0] < 0)
		roi[0] = 0;
	if (roi[1] < 0)
		roi[1] = 0;
	if (roi[0] + roi[2] > s->width)
		roi[0] = s->width - roi[2];
	if (roi[1] + roi[3] > s->height)
		roi[1] = s->height - roi[3];
	jc_af_start(&a->af, &a->cam, roi);
}

static void switch_camera(GtkButton *b, gpointer data)
{
	struct app *a = data;

	(void)b;
	if (a->rec || a->finishing)
		return;
	a->set.camera ^= 1;
	jc_settings_save(&a->set);
	restart_camera(a);
}

static void update_mode_buttons(struct app *a)
{
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->photo_btn), !video_mode(a));
	gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(a->video_btn), video_mode(a));
	if (video_mode(a))
		gtk_widget_add_css_class(a->shutter, "video");
	else
		gtk_widget_remove_css_class(a->shutter, "video");
}

static void mode_toggled(GtkToggleButton *b, gpointer data)
{
	struct app *a = data;
	int mode = GTK_WIDGET(b) == a->video_btn ? 1 : 0;

	if (!gtk_toggle_button_get_active(b) || a->set.mode == mode || a->rec || a->finishing)
		return;
	a->set.mode = mode;
	jc_settings_save(&a->set);
	update_mode_buttons(a);
	restart_camera(a);
}

static void open_gallery(GtkButton *b, gpointer data)
{
	struct app *a = data;
	g_autofree char *uri = NULL;

	(void)b;
	if (!a->last_path)
		return;
	uri = g_filename_to_uri(a->last_path, NULL, NULL);
	g_app_info_launch_default_for_uri(uri, NULL, NULL);
}

/*
 * jellycam holds back the compositor's shortcuts while it is focused, to get the volume keys.
 * the power key still has to lock the phone, open the system menu on a long press and take a
 * screenshot with volume down, so hand it to omamobile's key handler as hyprland would.
 */
static void omamobile_keys(const char *event)
{
	g_autofree char *cmd = g_strdup_printf("omamobile-keys %s", event);
	g_autofree char *path = g_find_program_in_path("omamobile-keys");

	if (getenv("JELLYCAM_KEYLOG"))
		fprintf(stderr, "%.3f forward %s\n", g_get_monotonic_time() / 1e6, event);
	if (path)
		g_spawn_command_line_async(cmd, NULL);
}

static gboolean key(GtkEventControllerKey *k, guint keyval, guint code, GdkModifierType m,
		    gpointer data)
{
	struct app *a = data;

	(void)k;
	(void)code;
	(void)m;
	if (getenv("JELLYCAM_KEYLOG"))
		fprintf(stderr, "%.3f down %s\n", g_get_monotonic_time() / 1e6, gdk_keyval_name(keyval));
	if (keyval == GDK_KEY_PowerOff) {
		if (!a->power_down)
			omamobile_keys("power-down");
		a->power_down = true;
		a->power_chord = false;
		return TRUE;
	}
	if (keyval == GDK_KEY_AudioRaiseVolume || keyval == GDK_KEY_AudioLowerVolume) {
		/* power + volume down: omamobile's screenshot */
		if (a->power_down && keyval == GDK_KEY_AudioLowerVolume) {
			if (!a->volume_down)
				omamobile_keys("volume-down");
			a->power_chord = true;
		}
		/* one photo (or recording start or stop) per press, however long it is held */
		else if (!a->volume_down)
			shutter(NULL, data);
		a->volume_down = true;
		return TRUE;
	}
	if (keyval == GDK_KEY_space) {
		shutter(NULL, data);
		return TRUE;
	}
	return FALSE;
}

static void key_up(GtkEventControllerKey *k, guint keyval, guint code, GdkModifierType m,
		   gpointer data)
{
	struct app *a = data;

	(void)k;
	(void)code;
	(void)m;
	if (getenv("JELLYCAM_KEYLOG"))
		fprintf(stderr, "%.3f up %s\n", g_get_monotonic_time() / 1e6, gdk_keyval_name(keyval));
	if (keyval == GDK_KEY_PowerOff) {
		a->power_down = false;
		/* like hyprland: power's release does not count once another key joined it */
		if (!a->power_chord)
			omamobile_keys("power-up");
		a->power_chord = false;
	} else if (keyval == GDK_KEY_AudioRaiseVolume || keyval == GDK_KEY_AudioLowerVolume) {
		a->volume_down = false;
	}
}

/* debug and scripting: SIGUSR1 presses the shutter */
static gboolean on_usr1(gpointer data)
{
	shutter(NULL, data);
	return G_SOURCE_CONTINUE;
}

/* closing while recording: finish the file first */
static gboolean close_request(GtkWindow *w, gpointer data)
{
	struct app *a = data;

	(void)w;
	if (a->rec || a->finishing) {
		a->close_after = true;
		rec_stop(a);
		return TRUE;
	}
	return FALSE;
}

/* ------------------------------------------------------------------ settings page */

enum apply { APPLY_NONE, APPLY_EXPOSURE, APPLY_PHOTO_CROP, APPLY_VIDEO };

struct choice {
	struct app *a;
	int *ifield;
	double *dfield;
	bool *bfield;
	const int *ivals;
	const double *dvals;
	enum apply apply;
};

static void apply_setting(struct app *a, enum apply what)
{
	jc_settings_save(&a->set);
	switch (what) {
	case APPLY_EXPOSURE:
		jc_ctrl_settings(&a->ctrl, &a->set);
		break;
	case APPLY_PHOTO_CROP:
		if (a->running && !video_mode(a))
			jc_cam_set_crop(&a->cam, jc_photo_aspect(&a->set));
		break;
	case APPLY_VIDEO:
		if (a->running && video_mode(a))
			restart_camera(a);
		break;
	default:
		break;
	}
}

static void choice_changed(GObject *obj, GParamSpec *ps, gpointer data)
{
	struct choice *c = data;
	unsigned i = gtk_drop_down_get_selected(GTK_DROP_DOWN(obj));

	(void)ps;
	if (c->ifield)
		*c->ifield = c->ivals[i];
	else
		*c->dfield = c->dvals[i];
	apply_setting(c->a, c->apply);
}

static void toggle_changed(GObject *obj, GParamSpec *ps, gpointer data)
{
	struct choice *c = data;

	(void)ps;
	*c->bfield = gtk_switch_get_active(GTK_SWITCH(obj));
	apply_setting(c->a, c->apply);
}

static void free_choice(gpointer data, GClosure *closure)
{
	(void)closure;
	g_free(data);
}

static void add_row(GtkWidget *box, const char *title, GtkWidget *control)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
	GtkWidget *l = gtk_label_new(title);

	gtk_widget_add_css_class(row, "row");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_set_hexpand(l, TRUE);
	gtk_widget_set_valign(control, GTK_ALIGN_CENTER);
	gtk_box_append(GTK_BOX(row), l);
	gtk_box_append(GTK_BOX(row), control);
	gtk_box_append(GTK_BOX(box), row);
}

static void add_choice(struct app *a, GtkWidget *box, const char *title, const char *const *labels,
		       const int *ivals, const double *dvals, int *ifield, double *dfield,
		       enum apply apply)
{
	struct choice *c = g_new0(struct choice, 1);
	GtkWidget *dd = gtk_drop_down_new_from_strings(labels);
	unsigned sel = 0;

	c->a = a;
	c->ifield = ifield;
	c->dfield = dfield;
	c->ivals = ivals;
	c->dvals = dvals;
	c->apply = apply;
	for (unsigned i = 0; labels[i]; i++)
		if ((ifield && ivals[i] == *ifield) || (dfield && dvals[i] == *dfield))
			sel = i;
	gtk_drop_down_set_selected(GTK_DROP_DOWN(dd), sel);
	g_signal_connect_data(dd, "notify::selected", G_CALLBACK(choice_changed), c, free_choice, 0);
	add_row(box, title, dd);
}

static void add_toggle(struct app *a, GtkWidget *box, const char *title, bool *field,
		       enum apply apply)
{
	struct choice *c = g_new0(struct choice, 1);
	GtkWidget *sw = gtk_switch_new();

	c->a = a;
	c->bfield = field;
	c->apply = apply;
	gtk_switch_set_active(GTK_SWITCH(sw), *field);
	g_signal_connect_data(sw, "notify::active", G_CALLBACK(toggle_changed), c, free_choice, 0);
	add_row(box, title, sw);
}

static void add_heading(GtkWidget *box, const char *text)
{
	GtkWidget *l = gtk_label_new(text);

	gtk_widget_add_css_class(l, "heading");
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_box_append(GTK_BOX(box), l);
}

static void show_settings(GtkButton *b, gpointer data)
{
	struct app *a = data;

	(void)b;
	gtk_stack_set_visible_child_name(GTK_STACK(a->stack), "settings");
}

static void hide_settings(GtkButton *b, gpointer data)
{
	struct app *a = data;

	(void)b;
	gtk_stack_set_visible_child_name(GTK_STACK(a->stack), "camera");
}

static GtkWidget *settings_page(struct app *a)
{
	static const char *const aspect_p[] = { "4:3", "16:9", "1:1", NULL };
	static const int aspect_p_v[] = { 0, 1, 2 };
	static const char *const size[] = { "Full", "Half", NULL };
	static const int size_v[] = { 0, 1 };
	static const char *const jq[] = { "Standard", "High", "Maximum", NULL };
	static const int jq_v[] = { 85, 92, 98 };
	static const char *const wb[] = { "Auto", "Daylight", "Cloudy", "Tungsten", "Fluorescent",
					  NULL };
	static const int wb_v[] = { JC_WB_AUTO, JC_WB_DAYLIGHT, JC_WB_CLOUDY, JC_WB_TUNGSTEN,
				    JC_WB_FLUORESCENT };
	static const char *const iso[] = { "Auto", "100", "200", "400", "800", "1600", "3200", NULL };
	static const int iso_v[] = { 0, 100, 200, 400, 800, 1600, 3200 };
	static const char *const sh[] = { "Auto", "1/2000", "1/1000", "1/500", "1/250", "1/125",
					  "1/60", "1/30", NULL };
	static const int sh_v[] = { 0, 2000, 1000, 500, 250, 125, 60, 30 };
	static const char *const ev[] = { "-2", "-1.5", "-1", "-0.5", "0", "+0.5", "+1", "+1.5", "+2",
					  NULL };
	static const double ev_v[] = { -2, -1.5, -1, -0.5, 0, 0.5, 1, 1.5, 2 };
	static const char *const res[] = { "1080p", "720p", NULL };
	static const int res_v[] = { 1080, 720 };
	static const char *const fps[] = { "24", "30", "60 (720p)", NULL };
	static const int fps_v[] = { 24, 30, 60 };
	static const char *const aspect_v[] = { "16:9", "4:3", NULL };
	static const int aspect_v_v[] = { 0, 1 };
	static const char *const vq[] = { "Standard", "High", NULL };
	static const int vq_v[] = { 0, 1 };
	GtkWidget *page = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	GtkWidget *top = gtk_center_box_new();
	GtkWidget *done = gtk_button_new_with_label("Done");
	GtkWidget *title = gtk_label_new("Settings");
	GtkWidget *scroll = gtk_scrolled_window_new();
	GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);

	gtk_widget_add_css_class(page, "settings");
	gtk_widget_add_css_class(top, "top");
	gtk_widget_add_css_class(title, "title");
	g_signal_connect(done, "clicked", G_CALLBACK(hide_settings), a);
	gtk_center_box_set_center_widget(GTK_CENTER_BOX(top), title);
	gtk_center_box_set_end_widget(GTK_CENTER_BOX(top), done);
	gtk_box_append(GTK_BOX(page), top);

	add_heading(box, "Photo");
	add_choice(a, box, "Aspect ratio", aspect_p, aspect_p_v, NULL, &a->set.photo_aspect, NULL,
		   APPLY_PHOTO_CROP);
	add_choice(a, box, "Resolution", size, size_v, NULL, &a->set.photo_size, NULL, APPLY_NONE);
	add_choice(a, box, "JPEG quality", jq, jq_v, NULL, &a->set.photo_quality, NULL, APPLY_NONE);

	add_heading(box, "Exposure (photo and video)");
	add_choice(a, box, "White balance", wb, wb_v, NULL, &a->set.wb, NULL, APPLY_EXPOSURE);
	add_choice(a, box, "ISO", iso, iso_v, NULL, &a->set.iso, NULL, APPLY_EXPOSURE);
	add_choice(a, box, "Shutter", sh, sh_v, NULL, &a->set.shutter, NULL, APPLY_EXPOSURE);
	add_choice(a, box, "Exposure (EV)", ev, NULL, ev_v, NULL, &a->set.ev, APPLY_EXPOSURE);

	add_heading(box, "Video");
	add_choice(a, box, "Resolution", res, res_v, NULL, &a->set.video_res, NULL, APPLY_VIDEO);
	add_choice(a, box, "Frame rate", fps, fps_v, NULL, &a->set.video_fps, NULL, APPLY_VIDEO);
	add_choice(a, box, "Aspect ratio", aspect_v, aspect_v_v, NULL, &a->set.video_aspect, NULL,
		   APPLY_VIDEO);
	add_choice(a, box, "Quality", vq, vq_v, NULL, &a->set.video_quality, NULL, APPLY_NONE);
	add_toggle(a, box, "Record sound", &a->set.audio, APPLY_NONE);
	add_toggle(a, box, "Sound in a separate file", &a->set.audio_separate, APPLY_NONE);

	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), box);
	gtk_widget_set_vexpand(scroll, TRUE);
	gtk_box_append(GTK_BOX(page), scroll);
	return page;
}

/* ------------------------------------------------------------------ window */

static const char css[] =
	"window.jellycam { background: black; }\n"
	".shutter { min-width: 72px; min-height: 72px; border-radius: 50%;"
	" background: white; border: 5px solid #888; padding: 0; }\n"
	".shutter:active { background: #ccc; }\n"
	".shutter.video { background: #e0302a; border-color: #ddd; }\n"
	".shutter.video.recording { border-radius: 30%; border: 18px solid #222; }\n"
	".shutter.video.finishing { background: #777; }\n"
	".round { min-width: 52px; min-height: 52px; border-radius: 50%;"
	" background: rgba(255,255,255,0.15); color: white; padding: 0; }\n"
	".bar { padding: 10px 24px 28px 24px; }\n"
	".modes { margin-top: 6px; }\n"
	".modes button { background: none; color: #aaa; border: none; box-shadow: none;"
	" font-weight: bold; padding: 4px 14px; }\n"
	".modes button:checked { color: #ffd23a; }\n"
	".gear { margin: 10px; }\n"
	".timer { color: white; background: rgba(224,48,42,0.85); border-radius: 6px;"
	" padding: 2px 10px; margin-top: 14px; font-weight: bold; font-family: monospace; }\n"
	".info { color: #0f0; font-family: monospace; font-size: 9px;"
	" background: rgba(0,0,0,0.5); padding: 2px 4px; }\n"
	".msg { color: white; font-size: 15px; background: rgba(0,0,0,0.6); border-radius: 8px;"
	" padding: 8px 12px; }\n"
	".settings { background: #111; color: white; }\n"
	".settings .top { padding: 10px 12px; border-bottom: 1px solid #333; }\n"
	".settings .title { font-weight: bold; font-size: 17px; }\n"
	".settings .heading { color: #ffd23a; font-weight: bold; padding: 18px 16px 6px 16px; }\n"
	".settings .row { padding: 6px 16px; min-height: 44px; }\n";

static void activate(GtkApplication *gapp, gpointer data)
{
	struct app *a = data;
	GtkWidget *overlay, *bottom, *bar, *modes, *top;
	GtkCssProvider *p = gtk_css_provider_new();
	GtkEventController *kc;
	GtkGesture *tap;

	if (a->win) {
		gtk_window_present(GTK_WINDOW(a->win));
		return;
	}
	gtk_css_provider_load_from_string(p, css);
	gtk_style_context_add_provider_for_display(gdk_display_get_default(), GTK_STYLE_PROVIDER(p),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

	a->win = gtk_application_window_new(gapp);
	gtk_window_set_title(GTK_WINDOW(a->win), "Camera");
	gtk_widget_add_css_class(a->win, "jellycam");
	gtk_window_set_default_size(GTK_WINDOW(a->win), 480, 854);
	g_signal_connect(a->win, "close-request", G_CALLBACK(close_request), a);

	overlay = gtk_overlay_new();
	a->area = gtk_gl_area_new();
	gtk_gl_area_set_allowed_apis(GTK_GL_AREA(a->area), GDK_GL_API_GLES);
	gtk_gl_area_set_required_version(GTK_GL_AREA(a->area), 3, 0);
	gtk_gl_area_set_auto_render(GTK_GL_AREA(a->area), FALSE);
	g_signal_connect(a->area, "realize", G_CALLBACK(realize), a);
	g_signal_connect(a->area, "unrealize", G_CALLBACK(unrealize), a);
	g_signal_connect(a->area, "render", G_CALLBACK(render), a);
	gtk_overlay_set_child(GTK_OVERLAY(overlay), a->area);
	tap = gtk_gesture_click_new();
	g_signal_connect(tap, "pressed", G_CALLBACK(tapped), a);
	gtk_widget_add_controller(a->area, GTK_EVENT_CONTROLLER(tap));

	/* top: recording timer, settings */
	top = gtk_center_box_new();
	gtk_widget_set_valign(top, GTK_ALIGN_START);
	a->settings_btn = gtk_button_new_from_icon_name("emblem-system-symbolic");
	gtk_widget_add_css_class(a->settings_btn, "round");
	gtk_widget_add_css_class(a->settings_btn, "gear");
	g_signal_connect(a->settings_btn, "clicked", G_CALLBACK(show_settings), a);
	a->timer = gtk_label_new("00:00");
	gtk_widget_add_css_class(a->timer, "timer");
	gtk_widget_set_visible(a->timer, FALSE);
	gtk_widget_set_valign(a->timer, GTK_ALIGN_START);
	gtk_center_box_set_center_widget(GTK_CENTER_BOX(top), a->timer);
	gtk_center_box_set_end_widget(GTK_CENTER_BOX(top), a->settings_btn);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), top);

	/* bottom: photo / video, then gallery, shutter, camera switch */
	bottom = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
	gtk_widget_set_valign(bottom, GTK_ALIGN_END);
	modes = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(modes, "modes");
	gtk_widget_set_halign(modes, GTK_ALIGN_CENTER);
	a->photo_btn = gtk_toggle_button_new_with_label("PHOTO");
	a->video_btn = gtk_toggle_button_new_with_label("VIDEO");
	gtk_toggle_button_set_group(GTK_TOGGLE_BUTTON(a->video_btn), GTK_TOGGLE_BUTTON(a->photo_btn));
	gtk_box_append(GTK_BOX(modes), a->photo_btn);
	gtk_box_append(GTK_BOX(modes), a->video_btn);
	gtk_box_append(GTK_BOX(bottom), modes);

	bar = gtk_center_box_new();
	gtk_widget_add_css_class(bar, "bar");

	a->thumb = gtk_button_new();
	gtk_widget_add_css_class(a->thumb, "round");
	gtk_widget_set_valign(a->thumb, GTK_ALIGN_CENTER);
	/* an image at a fixed pixel size keeps the button round whatever the photo's shape */
	a->thumb_pic = gtk_image_new();
	gtk_image_set_pixel_size(GTK_IMAGE(a->thumb_pic), 52);
	gtk_widget_set_overflow(a->thumb, GTK_OVERFLOW_HIDDEN);
	gtk_button_set_child(GTK_BUTTON(a->thumb), a->thumb_pic);
	g_signal_connect(a->thumb, "clicked", G_CALLBACK(open_gallery), a);

	a->shutter = gtk_button_new();
	gtk_widget_add_css_class(a->shutter, "shutter");
	gtk_widget_set_halign(a->shutter, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(a->shutter, GTK_ALIGN_CENTER);
	g_signal_connect(a->shutter, "clicked", G_CALLBACK(shutter), a);

	a->switch_btn = gtk_button_new_from_icon_name("object-rotate-right-symbolic");
	gtk_widget_add_css_class(a->switch_btn, "round");
	gtk_widget_set_valign(a->switch_btn, GTK_ALIGN_CENTER);
	g_signal_connect(a->switch_btn, "clicked", G_CALLBACK(switch_camera), a);

	gtk_center_box_set_start_widget(GTK_CENTER_BOX(bar), a->thumb);
	gtk_center_box_set_center_widget(GTK_CENTER_BOX(bar), a->shutter);
	gtk_center_box_set_end_widget(GTK_CENTER_BOX(bar), a->switch_btn);
	gtk_box_append(GTK_BOX(bottom), bar);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), bottom);

	update_mode_buttons(a);
	g_signal_connect(a->photo_btn, "toggled", G_CALLBACK(mode_toggled), a);
	g_signal_connect(a->video_btn, "toggled", G_CALLBACK(mode_toggled), a);

	a->info = gtk_label_new("");
	gtk_widget_add_css_class(a->info, "info");
	gtk_widget_set_halign(a->info, GTK_ALIGN_START);
	gtk_widget_set_valign(a->info, GTK_ALIGN_START);
	gtk_widget_set_visible(a->info, a->debug);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a->info);

	a->msg = gtk_label_new("");
	gtk_widget_add_css_class(a->msg, "msg");
	gtk_label_set_wrap(GTK_LABEL(a->msg), TRUE);
	gtk_widget_set_halign(a->msg, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(a->msg, GTK_ALIGN_CENTER);
	gtk_widget_set_visible(a->msg, FALSE);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a->msg);

	a->stack = gtk_stack_new();
	gtk_stack_set_transition_type(GTK_STACK(a->stack), GTK_STACK_TRANSITION_TYPE_SLIDE_LEFT_RIGHT);
	gtk_stack_add_named(GTK_STACK(a->stack), overlay, "camera");
	gtk_stack_add_named(GTK_STACK(a->stack), settings_page(a), "settings");

	kc = gtk_event_controller_key_new();
	g_signal_connect(kc, "key-pressed", G_CALLBACK(key), a);
	g_signal_connect(kc, "key-released", G_CALLBACK(key_up), a);
	gtk_widget_add_controller(a->win, kc);

	gtk_window_set_child(GTK_WINDOW(a->win), a->stack);
	gtk_window_present(GTK_WINDOW(a->win));
	/*
	 * the compositor binds the volume keys globally; while jellycam is focused it asks for
	 * them (keyboard-shortcuts-inhibit) so they work as a shutter. the power key is passed on
	 * to omamobile-keys (see key())
	 */
	gdk_toplevel_inhibit_system_shortcuts(
		GDK_TOPLEVEL(gtk_native_get_surface(GTK_NATIVE(a->win))), NULL);
	g_signal_connect(gtk_native_get_surface(GTK_NATIVE(a->win)), "notify::state",
			 G_CALLBACK(state_changed), a);
	a->dark_src = g_timeout_add_seconds(1, dark_poll, a);
}

int main(int argc, char **argv)
{
	struct app a = { 0 };
	int r;

	a.sleep_lock = -1;
	/* the mali g57 has no vulkan driver: skip gtk's vulkan probe and its warnings */
	g_setenv("GDK_DISABLE", "vulkan", FALSE);
	a.debug = getenv("JELLYCAM_DEBUG") != NULL;
	jc_settings_load(&a.set);
	if (getenv("JELLYCAM_FRONT"))
		a.set.camera = 1;
	a.fps_t0 = g_get_monotonic_time();
	a.gapp = gtk_application_new("org.jellystar.Jellycam", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(a.gapp, "activate", G_CALLBACK(activate), &a);
	g_unix_signal_add(SIGUSR1, on_usr1, &a);
	r = g_application_run(G_APPLICATION(a.gapp), argc, argv);
	g_object_unref(a.gapp);
	return r;
}
