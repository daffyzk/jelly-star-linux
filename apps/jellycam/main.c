// SPDX-License-Identifier: MIT
/* jellycam window: live preview, shutter, camera switch, last photo */
#include "jellycam.h"

#include <glib-unix.h>
#include <gtk/gtk.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct app {
	GtkApplication *gapp;
	GtkWidget *win, *area, *thumb, *thumb_pic, *info, *msg;
	struct jc_cam cam;
	struct jc_gl gl;
	struct jc_ctrl ctrl;
	struct jc_proc proc;
	struct jc_af af;
	int vw, vh;		/* last drawn window size, pixels */
	int which;		/* index into jc_sensors */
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
};

static gboolean on_frame(gint fd, GIOCondition cond, gpointer data)
{
	struct app *a = data;

	(void)fd;
	(void)cond;
	if (jc_cam_dequeue(&a->cam)) {
		gtk_gl_area_queue_render(GTK_GL_AREA(a->area));
		if (a->debug && a->cam.frames % 8 == 0) {
			g_autofree char *t = g_strdup_printf("%s %.1f fps  %s  af %d@%d", a->cam.s->name,
							     a->fps, a->ctrl.info, a->af.state, a->af.pos);

			gtk_label_set_text(GTK_LABEL(a->info), t);
		}
	}
	return G_SOURCE_CONTINUE;
}

static void show_msg(struct app *a, const char *text)
{
	gtk_label_set_text(GTK_LABEL(a->msg), text ? text : "");
	gtk_widget_set_visible(a->msg, text != NULL);
}

static void stop_camera(struct app *a)
{
	if (!a->running)
		return;
	g_source_remove(a->fd_src);
	a->fd_src = 0;
	gtk_gl_area_make_current(GTK_GL_AREA(a->area));
	jc_gl_release(&a->gl);
	jc_cam_close(&a->cam);
	a->running = false;
}

static void start_camera(struct app *a)
{
	const struct jc_sensor *s = &jc_sensors[a->which];

	if (!a->gl_ok)
		return;
	if (jc_cam_open(&a->cam, s) < 0) {
		show_msg(a, "Camera unavailable: another app may be using it.");
		return;
	}
	gtk_gl_area_make_current(GTK_GL_AREA(a->area));
	if (jc_gl_import(&a->gl, &a->cam) < 0) {
		jc_cam_close(&a->cam);
		show_msg(a, "Could not hand camera frames to the GPU.");
		return;
	}
	jc_ctrl_reset(&a->ctrl, &a->cam);
	jc_ctrl_apply(&a->ctrl, &a->cam);
	jc_af_reset(&a->af, &a->cam);
	memcpy(a->proc.ccm, s->ccm, sizeof(a->proc.ccm));
	a->fd_src = g_unix_fd_add(a->cam.fd, G_IO_IN, on_frame, a);
	a->running = true;
	show_msg(a, NULL);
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
	int scale = gtk_widget_get_scale_factor(GTK_WIDGET(area));
	int vw = gtk_widget_get_width(GTK_WIDGET(area)) * scale;
	int vh = gtk_widget_get_height(GTK_WIDGET(area)) * scale;
	int previous = -1;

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

		/* exposure and white balance hold still while the lens sweeps */
		if (!jc_af_scanning(&a->af)) {
			jc_gl_stats(&a->gl, &a->cam, a->cam.shown, a->stats);
			jc_ctrl_update(&a->ctrl, &a->cam, a->stats);
			/* the sensor applies new settings a couple of frames later */
			if (a->cam.frames % 3 == 0)
				jc_ctrl_apply(&a->ctrl, &a->cam);
		}
		if (a->cam.focus_max) {
			/* first focus once exposure has settled */
			if (a->af.state == JC_AF_OFF && a->cam.frames >= 15)
				jc_af_start(&a->af, &a->cam, NULL);
			jc_af_update(&a->af, &a->cam,
				     jc_gl_sharpness(&a->gl, &a->cam, a->cam.shown, a->af.roi));
		}

		if (++a->fps_n == 30) {
			gint64 t = g_get_monotonic_time();

			a->fps = 30e6f / (float)(t - a->fps_t0);
			a->fps_t0 = t;
			a->fps_n = 0;
		}
	}
	memcpy(a->proc.wb, a->ctrl.wb, sizeof(a->proc.wb));
	a->proc.dgain = (float)a->ctrl.dgain;
	a->vw = vw;
	a->vh = vh;
	focus_marker(a);

	/* the shutter takes the frame that is on screen: no mode switch, no waiting */
	if (a->photo_wanted) {
		int w, h;
		uint8_t *rgba = jc_gl_photo(&a->gl, &a->cam, a->cam.shown, &a->proc, &w, &h);

		a->photo_wanted = false;
		if (rgba) {
			a->saving++;
			jc_save_async(rgba, w, h, saved, a);
		}
		a->proc.flash = 1.0f;
	}

	gtk_gl_area_attach_buffers(area);
	jc_gl_preview(&a->gl, &a->cam, a->cam.shown, &a->proc, vw, vh);
	if (a->proc.flash > 0) {
		a->proc.flash = a->proc.flash > 0.25f ? a->proc.flash - 0.25f : 0;
		gtk_gl_area_queue_render(area);
	}

	/* the gpu is done with the previous frame once this one is drawn */
	glFinish();
	if (previous >= 0 && previous != a->cam.shown)
		jc_cam_requeue(&a->cam, previous);
	return TRUE;
}

static void realize(GtkWidget *w, gpointer data)
{
	struct app *a = data;
	GtkGLArea *area = GTK_GL_AREA(w);

	gtk_gl_area_make_current(area);
	if (gtk_gl_area_get_error(area)) {
		show_msg(a, "No OpenGL ES 3 context.");
		return;
	}
	a->gl_ok = jc_gl_init(&a->gl) == 0;
	if (!a->gl_ok) {
		show_msg(a, "Shader setup failed.");
		return;
	}
	start_camera(a);
}

static void unrealize(GtkWidget *w, gpointer data)
{
	(void)w;
	stop_camera(data);
}

static void shutter(GtkButton *b, gpointer data)
{
	struct app *a = data;

	(void)b;
	if (a->running && a->saving < 3) {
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
	stop_camera(a);
	a->which ^= 1;
	start_camera(a);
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
		/* one photo per press, however long the key is held */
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

static const char css[] =
	"window.jellycam { background: black; }\n"
	".shutter { min-width: 72px; min-height: 72px; border-radius: 50%;"
	" background: white; border: 5px solid #888; padding: 0; }\n"
	".shutter:active { background: #ccc; }\n"
	".round { min-width: 52px; min-height: 52px; border-radius: 50%;"
	" background: rgba(255,255,255,0.15); color: white; padding: 0; }\n"
	".bar { padding: 18px 24px 28px 24px; }\n"
	".info { color: #0f0; font-family: monospace; font-size: 9px;"
	" background: rgba(0,0,0,0.5); padding: 2px 4px; }\n"
	".msg { color: white; font-size: 15px; }\n";

static void activate(GtkApplication *gapp, gpointer data)
{
	struct app *a = data;
	GtkWidget *overlay, *bar, *shut, *sw;
	GtkCssProvider *p = gtk_css_provider_new();
	GtkEventController *kc;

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

	overlay = gtk_overlay_new();
	a->area = gtk_gl_area_new();
	gtk_gl_area_set_allowed_apis(GTK_GL_AREA(a->area), GDK_GL_API_GLES);
	gtk_gl_area_set_required_version(GTK_GL_AREA(a->area), 3, 0);
	gtk_gl_area_set_auto_render(GTK_GL_AREA(a->area), FALSE);
	g_signal_connect(a->area, "realize", G_CALLBACK(realize), a);
	g_signal_connect(a->area, "unrealize", G_CALLBACK(unrealize), a);
	g_signal_connect(a->area, "render", G_CALLBACK(render), a);
	gtk_overlay_set_child(GTK_OVERLAY(overlay), a->area);
	{
		GtkGesture *tap = gtk_gesture_click_new();

		g_signal_connect(tap, "pressed", G_CALLBACK(tapped), a);
		gtk_widget_add_controller(a->area, GTK_EVENT_CONTROLLER(tap));
	}

	bar = gtk_center_box_new();
	gtk_widget_add_css_class(bar, "bar");
	gtk_widget_set_valign(bar, GTK_ALIGN_END);

	a->thumb = gtk_button_new();
	gtk_widget_add_css_class(a->thumb, "round");
	gtk_widget_set_valign(a->thumb, GTK_ALIGN_CENTER);
	/* an image at a fixed pixel size keeps the button round whatever the photo's shape */
	a->thumb_pic = gtk_image_new();
	gtk_image_set_pixel_size(GTK_IMAGE(a->thumb_pic), 52);
	gtk_widget_set_overflow(a->thumb, GTK_OVERFLOW_HIDDEN);
	gtk_button_set_child(GTK_BUTTON(a->thumb), a->thumb_pic);
	g_signal_connect(a->thumb, "clicked", G_CALLBACK(open_gallery), a);

	shut = gtk_button_new();
	gtk_widget_add_css_class(shut, "shutter");
	gtk_widget_set_halign(shut, GTK_ALIGN_CENTER);
	gtk_widget_set_valign(shut, GTK_ALIGN_CENTER);
	g_signal_connect(shut, "clicked", G_CALLBACK(shutter), a);

	sw = gtk_button_new_from_icon_name("object-rotate-right-symbolic");
	gtk_widget_add_css_class(sw, "round");
	gtk_widget_set_valign(sw, GTK_ALIGN_CENTER);
	g_signal_connect(sw, "clicked", G_CALLBACK(switch_camera), a);

	gtk_center_box_set_start_widget(GTK_CENTER_BOX(bar), a->thumb);
	gtk_center_box_set_center_widget(GTK_CENTER_BOX(bar), shut);
	gtk_center_box_set_end_widget(GTK_CENTER_BOX(bar), sw);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), bar);

	a->info = gtk_label_new("");
	gtk_widget_add_css_class(a->info, "info");
	gtk_widget_set_halign(a->info, GTK_ALIGN_START);
	gtk_widget_set_valign(a->info, GTK_ALIGN_START);
	gtk_widget_set_visible(a->info, a->debug);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a->info);

	a->msg = gtk_label_new("");
	gtk_widget_add_css_class(a->msg, "msg");
	gtk_label_set_wrap(GTK_LABEL(a->msg), TRUE);
	gtk_widget_set_visible(a->msg, FALSE);
	gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a->msg);

	kc = gtk_event_controller_key_new();
	g_signal_connect(kc, "key-pressed", G_CALLBACK(key), a);
	g_signal_connect(kc, "key-released", G_CALLBACK(key_up), a);
	gtk_widget_add_controller(a->win, kc);

	gtk_window_set_child(GTK_WINDOW(a->win), overlay);
	gtk_window_present(GTK_WINDOW(a->win));
	/*
	 * the compositor binds the volume keys globally; while jellycam is focused it asks for
	 * them (keyboard-shortcuts-inhibit) so they work as a shutter. the power key is passed on
	 * to omamobile-keys (see key())
	 */
	gdk_toplevel_inhibit_system_shortcuts(
		GDK_TOPLEVEL(gtk_native_get_surface(GTK_NATIVE(a->win))), NULL);
}

int main(int argc, char **argv)
{
	struct app a = { 0 };
	int r;

	/* the mali g57 has no vulkan driver: skip gtk's vulkan probe and its warnings */
	g_setenv("GDK_DISABLE", "vulkan", FALSE);
	a.debug = getenv("JELLYCAM_DEBUG") != NULL;
	a.which = getenv("JELLYCAM_FRONT") ? 1 : 0;
	a.fps_t0 = g_get_monotonic_time();
	a.gapp = gtk_application_new("org.jellystar.Jellycam", G_APPLICATION_DEFAULT_FLAGS);
	g_signal_connect(a.gapp, "activate", G_CALLBACK(activate), &a);
	r = g_application_run(G_APPLICATION(a.gapp), argc, argv);
	g_object_unref(a.gapp);
	return r;
}
