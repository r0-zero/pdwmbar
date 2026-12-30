/*
 * pdwmbar - a GTK4 bar for pdwm. See pdwmbar.h for the parts.
 */
#include "pdwmbar.h"

#include <gdk/x11/gdkx.h>
#include <glib-unix.h>
#include <unistd.h>

#ifndef VERSION
#define VERSION "0"
#endif

static GtkApplication *app;
static Conf conf;
static GPtrArray *bars; /* Bar * */
static GtkCssProvider *user_css;
static GFileMonitor *css_mon;
static guint pdwm_idle;
static char *snapshot_path;
static int snapshot_delay = 3;

static void new_session(gpointer p)
{
	(void)p;
	setsid();
}

void pdwmbar_spawn(const char *command)
{
	char *argv[] = { "/bin/sh", "-c", (char *)command, NULL };
	GError *err = NULL;

	if (!command || !*command) return;
	if (!g_spawn_async(NULL, argv, NULL, G_SPAWN_DEFAULT, new_session,
			   NULL, NULL, &err)) {
		g_warning("pdwmbar: %s: %s", command, err->message);
		g_error_free(err);
	}
}

/* ---- styles ---- */

static void load_user_css(void)
{
	GdkDisplay *d = gdk_display_get_default();

	if (user_css) {
		gtk_style_context_remove_provider_for_display(d, GTK_STYLE_PROVIDER(user_css));
		g_clear_object(&user_css);
	}
	if (!conf.css_path || !g_file_test(conf.css_path, G_FILE_TEST_IS_REGULAR)) return;
	user_css = gtk_css_provider_new();
	gtk_css_provider_load_from_path(user_css, conf.css_path);
	gtk_style_context_add_provider_for_display(d, GTK_STYLE_PROVIDER(user_css),
						   GTK_STYLE_PROVIDER_PRIORITY_USER);
}

static void css_changed(GFileMonitor *m, GFile *f, GFile *o, GFileMonitorEvent ev, gpointer p)
{
	(void)m;
	(void)f;
	(void)o;
	(void)p;
	if (ev == G_FILE_MONITOR_EVENT_CHANGES_DONE_HINT || ev == G_FILE_MONITOR_EVENT_CREATED ||
	    ev == G_FILE_MONITOR_EVENT_DELETED || ev == G_FILE_MONITOR_EVENT_MOVED_IN ||
	    ev == G_FILE_MONITOR_EVENT_RENAMED)
		load_user_css();
}

static void load_css(void)
{
	GtkCssProvider *p = gtk_css_provider_new();
	GdkDisplay *d = gdk_display_get_default();
	GFile *f;

	gtk_css_provider_load_from_resource(p, "/org/phyos/pdwmbar/style.css");
	gtk_icon_theme_add_resource_path(gtk_icon_theme_get_for_display(d), "/org/phyos/pdwmbar/icons");
	gtk_style_context_add_provider_for_display(d, GTK_STYLE_PROVIDER(p),
						   GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
	g_object_unref(p);
	load_user_css();
	if (conf.css_path) {
		f = g_file_new_for_path(conf.css_path);
		css_mon = g_file_monitor_file(f, G_FILE_MONITOR_WATCH_MOVES, NULL, NULL);
		g_object_unref(f);
		if (css_mon) g_signal_connect(css_mon, "changed", G_CALLBACK(css_changed), NULL);
	}
}

/* ---- bars and monitors ---- */

/* which pdwm monitor each bar shows: the one with the same origin */
static void match_monitors(void)
{
	PdwmState *st = ipc_state();
	guint i, k;

	for (i = 0; i < bars->len; i++) {
		Bar *b = g_ptr_array_index(bars, i);
		int x, y, w, h, num = -1;

		bar_geometry(b, &x, &y, &w, &h);
		for (k = 0; st->mons && k < st->mons->len; k++) {
			MonState *m = &g_array_index(st->mons, MonState, k);

			if (m->x == x && m->y == y) num = m->num;
		}
		if (num < 0 && st->mons && i < st->mons->len)
			num = g_array_index(st->mons, MonState, i).num;
		bar_set_monitor(b, num);
	}
}

static void make_bars(void)
{
	GListModel *mons = gdk_display_get_monitors(gdk_display_get_default());
	guint i, n = g_list_model_get_n_items(mons);

	xembed_stop();
	if (bars) g_ptr_array_set_size(bars, 0);
	else bars = g_ptr_array_new_with_free_func((GDestroyNotify)bar_free);
	for (i = 0; i < n; i++) {
		GdkMonitor *m = g_list_model_get_item(mons, i);
		GdkRectangle r;

		gdk_monitor_get_geometry(m, &r);
		g_ptr_array_add(bars, bar_new(app, &conf, r.x, r.y, r.width, r.height));
		g_object_unref(m);
	}
	match_monitors();
	if (conf.show_tray && bars->len)
		xembed_start(bar_xtray_holder(g_ptr_array_index(bars, 0)),
			     bar_window(g_ptr_array_index(bars, 0)), MAX(conf.height - 18, 12));
}

static guint remake_id;

static gboolean remake(gpointer p)
{
	(void)p;
	remake_id = 0;
	make_bars();
	return G_SOURCE_REMOVE;
}

static void monitors_changed(GListModel *l, guint pos, guint removed, guint added, gpointer p)
{
	(void)l;
	(void)pos;
	(void)removed;
	(void)added;
	(void)p;
	/* xrandr sends several changes in a row */
	if (remake_id) g_source_remove(remake_id);
	remake_id = g_timeout_add(500, remake, NULL);
}

static gboolean pdwm_update(gpointer p)
{
	guint i;
	(void)p;

	pdwm_idle = 0;
	match_monitors();
	for (i = 0; i < bars->len; i++) bar_update_pdwm(g_ptr_array_index(bars, i));
	return G_SOURCE_REMOVE;
}

void pdwmbar_pdwm_changed(void)
{
	/* pdwm sends a burst of events for one change: draw once */
	if (!pdwm_idle && bars) pdwm_idle = g_idle_add(pdwm_update, NULL);
}

void pdwmbar_blocks_changed(gboolean layout)
{
	guint i;
	(void)layout;

	for (i = 0; bars && i < bars->len; i++) bar_update_blocks(g_ptr_array_index(bars, i));
}

void pdwmbar_block_changed(guint n)
{
	guint i;

	for (i = 0; bars && i < bars->len; i++) bar_update_block(g_ptr_array_index(bars, i), n);
}

void pdwmbar_tray_changed(void)
{
	guint i;

	for (i = 0; bars && i < bars->len; i++) bar_update_tray(g_ptr_array_index(bars, i));
}

void pdwmbar_profiles_changed(void)
{
	guint i;

	for (i = 0; bars && i < bars->len; i++) bar_update_profiles(g_ptr_array_index(bars, i));
}

/* ---- startup ---- */

static gboolean take_snapshot(gpointer p)
{
	guint i;
	(void)p;

	for (i = 0; i < bars->len; i++) {
		char *path = bars->len == 1 ? g_strdup(snapshot_path)
					    : g_strdup_printf("%s.%u.png", snapshot_path, i);

		if (!bar_snapshot_png(g_ptr_array_index(bars, i), path))
			g_printerr("pdwmbar: could not write %s\n", path);
		g_free(path);
	}
	return G_SOURCE_REMOVE;
}

static gboolean on_quit(gpointer p)
{
	(void)p;
	g_application_quit(G_APPLICATION(app));
	return G_SOURCE_CONTINUE;
}

static void activate(GApplication *a, gpointer p)
{
	GdkDisplay *d = gdk_display_get_default();
	(void)p;

	if (bars) return; /* already running */
	if (!GDK_IS_X11_DISPLAY(d)) {
		g_printerr("pdwmbar: needs X11 (pdwm is an X11 window manager)\n");
		g_application_quit(a);
		return;
	}
	g_application_hold(a);
	g_object_set(gtk_settings_get_default(), "gtk-application-prefer-dark-theme", TRUE, NULL);
	conf_load(&conf);
	load_css();
	ipc_start();
	tray_start();
	make_bars();
	blocks_start(&conf);
	g_signal_connect(gdk_display_get_monitors(d), "items-changed",
			 G_CALLBACK(monitors_changed), NULL);
	if (snapshot_path) g_timeout_add_seconds(snapshot_delay, take_snapshot, NULL);
}

static int local_options(GApplication *a, GVariantDict *opts, gpointer p)
{
	gboolean version = FALSE;
	(void)a;
	(void)p;

	if (g_variant_dict_lookup(opts, "version", "b", &version) && version) {
		g_print("pdwmbar %s\n", VERSION);
		return 0;
	}
	g_variant_dict_lookup(opts, "snapshot", "s", &snapshot_path);
	g_variant_dict_lookup(opts, "snapshot-delay", "i", &snapshot_delay);
	return -1;
}

int main(int argc, char **argv)
{
	GOptionEntry entries[] = {
		{ "version", 'v', 0, G_OPTION_ARG_NONE, NULL, "Print the version", NULL },
		{ "snapshot", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_STRING, NULL,
		  "Write each bar to a PNG file (for tests)", "FILE" },
		{ "snapshot-delay", 0, G_OPTION_FLAG_HIDDEN, G_OPTION_ARG_INT, NULL,
		  "Seconds before --snapshot", "N" },
		{ NULL, 0, 0, 0, NULL, NULL, NULL },
	};
	int r;

	/* pdwmbar is an X11 dock; never pick a Wayland display */
	g_setenv("GDK_BACKEND", "x11", TRUE);
	/* Draw with cairo, without OpenGL. With GL on X11, GTK takes the window's
	 * visual from the GL config, which often has no alpha channel, and the
	 * see-through parts come out black. The bar is small; cairo is plenty.
	 * Set GSK_RENDERER or GDK_DISABLE yourself to override. */
	if (!g_getenv("GSK_RENDERER")) g_setenv("GSK_RENDERER", "cairo", TRUE);
	if (!g_getenv("GDK_DISABLE") && !g_getenv("GDK_DEBUG")) {
		if (gtk_get_major_version() == 4 && gtk_get_minor_version() >= 16)
			g_setenv("GDK_DISABLE", "gl,vulkan", TRUE);
		else
			g_setenv("GDK_DEBUG", "gl-disable", TRUE);
	}
	app = gtk_application_new("org.phyos.pdwmbar", G_APPLICATION_NON_UNIQUE);
	g_application_add_main_option_entries(G_APPLICATION(app), entries);
	g_signal_connect(app, "handle-local-options", G_CALLBACK(local_options), NULL);
	g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
	g_unix_signal_add(SIGTERM, on_quit, NULL);
	g_unix_signal_add(SIGINT, on_quit, NULL);
	r = g_application_run(G_APPLICATION(app), argc, argv);
	g_object_unref(app);
	return r;
}
