/*
 * bar - one dock window per monitor with the three islands.
 *
 * The window is as wide as the monitor and as tall as the islands plus their
 * margins; pdwm reserves that strip. Outside the islands it is transparent
 * when a compositor (picom) runs, and filled with the bar colour otherwise.
 */
#include "pdwmbar.h"

struct Bar {
	const Conf *conf;
	GtkWidget *win;
	int x, y, w, h; /* the monitor */
	int mon; /* pdwm monitor number, -1 when unknown */

	GtkWidget *left, *center, *right;
	GtkWidget *tagbox, *tags[PDWMBAR_MAXTAGS];
	GtkWidget *layout, *layout_pop, *layout_list;
	GtkWidget *profiles;
	GtkWidget *title_icon, *title_label;
	gulong title_window;
	GtkWidget *traybox, *snibox, *xholder, *blockbox;
	GPtrArray *blockw; /* GtkWidget *, one per block */

	/* without a compositor the window is cut to the islands (X shape), so the
	 * gaps show what is behind, like pdwm's own three bar windows */
	GdkFrameClock *fclock;
	gulong layout_id;
	guint shape_id;
	GdkRectangle shape[3];
	int nshape; /* -1: not cut */
};

typedef void (*ClickFn)(Bar *b, GtkWidget *w, int button, double x, double y);

/* ---- small helpers ---- */

static int bar_monnum(Bar *b)
{
	const MonState *m;
	PdwmState *st = ipc_state();

	if (b->mon >= 0) return b->mon;
	/* a single monitor bar before the first sync */
	if (st->mons && st->mons->len == 1) {
		m = &g_array_index(st->mons, MonState, 0);
		return m->num;
	}
	return 0;
}

static void on_pressed(GtkGestureClick *g, int n, double x, double y, gpointer data)
{
	GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(g));
	ClickFn fn = (ClickFn)(void (*)(void))g_object_get_data(G_OBJECT(g), "fn");
	Bar *b = data;
	(void)n;

	gtk_gesture_set_state(GTK_GESTURE(g), GTK_EVENT_SEQUENCE_CLAIMED);
	fn(b, w, (int)gtk_gesture_single_get_current_button(GTK_GESTURE_SINGLE(g)), x, y);
}

static gboolean on_scroll(GtkEventControllerScroll *c, double dx, double dy, gpointer data)
{
	GtkWidget *w = gtk_event_controller_get_widget(GTK_EVENT_CONTROLLER(c));
	ClickFn fn = (ClickFn)(void (*)(void))g_object_get_data(G_OBJECT(c), "fn");
	(void)dx;

	if (dy == 0) return FALSE;
	/* buttons 4 and 5 are the wheel, like X and dwmblocks count them */
	fn(data, w, dy < 0 ? 4 : 5, 0, 0);
	return TRUE;
}

static void clickable(Bar *b, GtkWidget *w, ClickFn fn, gboolean wheel)
{
	GtkGesture *g = gtk_gesture_click_new();
	GtkEventController *s;

	gtk_gesture_single_set_button(GTK_GESTURE_SINGLE(g), 0);
	g_object_set_data(G_OBJECT(g), "fn", (gpointer)(void (*)(void))fn);
	g_signal_connect(g, "pressed", G_CALLBACK(on_pressed), b);
	gtk_widget_add_controller(w, GTK_EVENT_CONTROLLER(g));
	if (wheel) {
		s = gtk_event_controller_scroll_new(GTK_EVENT_CONTROLLER_SCROLL_VERTICAL |
						    GTK_EVENT_CONTROLLER_SCROLL_DISCRETE);
		g_object_set_data(G_OBJECT(s), "fn", (gpointer)(void (*)(void))fn);
		g_signal_connect(s, "scroll", G_CALLBACK(on_scroll), b);
		gtk_widget_add_controller(w, s);
	}
	gtk_widget_set_cursor_from_name(w, "pointer");
}

static GtkWidget *icon_from_dir(const Conf *c, const char *file, int size)
{
	char *path = g_build_filename(c->icon_dir, file, NULL);
	GtkWidget *img = NULL;

	if (g_file_test(path, G_FILE_TEST_IS_REGULAR)) {
		img = gtk_image_new_from_file(path);
		gtk_image_set_pixel_size(GTK_IMAGE(img), size);
	}
	g_free(path);
	return img;
}

/* "pOS-cpu-load" -> "block-pOS-cpu-load"; CSS names allow letters, digits, - and _ */
static char *block_class(const char *name)
{
	char *c = g_strconcat("block-", name, NULL), *p;

	for (p = c; *p; p++)
		if (!g_ascii_isalnum(*p) && *p != '-' && *p != '_') *p = '-';
	return c;
}

/* ---- left island ---- */

static void tag_click(Bar *b, GtkWidget *w, int button, double x, double y)
{
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "tag"));
	int mon = bar_monnum(b);
	(void)x;
	(void)y;

	if (button == 1)
		ipc_send("{\"cmd\":\"view\",\"tag\":%d,\"monitor\":%d}", i + 1, mon);
	else if (button == 3)
		ipc_send("{\"cmd\":\"toggleview\",\"tag\":%d,\"monitor\":%d}", i + 1, mon);
	else if (button == 2)
		/* middle: bring the focused window here */
		ipc_send("{\"cmd\":\"movetag\",\"tag\":%d}", i + 1);
	else if (button == 4 || button == 5)
		ipc_send("{\"cmd\":\"shiftview\",\"step\":%d,\"monitor\":%d}", button == 4 ? -1 : 1,
			 mon);
}

static void layout_pick(GtkButton *btn, gpointer data)
{
	Bar *b = data;
	int i = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "layout"));

	ipc_send("{\"cmd\":\"setlayout\",\"layout\":%d,\"monitor\":%d}", i, bar_monnum(b));
	gtk_popover_popdown(GTK_POPOVER(b->layout_pop));
}

static void layout_popup(Bar *b)
{
	PdwmState *st = ipc_state();
	const MonState *m = ipc_monitor(bar_monnum(b));
	GtkWidget *c;
	guint i;

	while ((c = gtk_widget_get_first_child(b->layout_list)))
		gtk_box_remove(GTK_BOX(b->layout_list), c);
	for (i = 0; i < st->layouts->len; i++) {
		const char *sym = g_ptr_array_index(st->layouts, i);
		GtkWidget *btn = gtk_button_new_with_label(sym);

		gtk_widget_add_css_class(btn, "flat");
		gtk_widget_add_css_class(btn, "layout-row");
		if (m && !strcmp(m->layout, sym)) gtk_widget_add_css_class(btn, "current");
		g_object_set_data(G_OBJECT(btn), "layout", GINT_TO_POINTER((int)i));
		g_signal_connect(btn, "clicked", G_CALLBACK(layout_pick), b);
		gtk_box_append(GTK_BOX(b->layout_list), btn);
	}
	if (st->layouts->len) gtk_popover_popup(GTK_POPOVER(b->layout_pop));
}

static void layout_click(Bar *b, GtkWidget *w, int button, double x, double y)
{
	int mon = bar_monnum(b);
	(void)w;
	(void)x;
	(void)y;

	if (button == 1 || button == 5)
		ipc_send("{\"cmd\":\"cyclelayout\",\"step\":1,\"monitor\":%d}", mon);
	else if (button == 4)
		ipc_send("{\"cmd\":\"cyclelayout\",\"step\":-1,\"monitor\":%d}", mon);
	else if (button == 3)
		layout_popup(b);
}

static void logo_click(Bar *b, GtkWidget *w, int button, double x, double y)
{
	(void)w;
	(void)x;
	(void)y;
	if (button == 1 && b->conf->logo_command && *b->conf->logo_command)
		pdwmbar_spawn(b->conf->logo_command);
}

static void settings_click(Bar *b, GtkWidget *w, int button, double x, double y)
{
	(void)w;
	(void)x;
	(void)y;
	if (button == 1) pdwmbar_spawn(b->conf->settings_command);
}

static void build_left(Bar *b)
{
	GtkWidget *logo, *settings;
	int i, isz = MAX(b->conf->height - 14, 12);

	b->left = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(b->left, "island");
	gtk_widget_add_css_class(b->left, "left");

	if ((logo = icon_from_dir(b->conf, "0.png", isz))) {
		gtk_widget_add_css_class(logo, "logo");
		if (*b->conf->logo_command) clickable(b, logo, logo_click, FALSE);
		gtk_box_append(GTK_BOX(b->left), logo);
	}
	b->tagbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(b->tagbox, "tags");
	for (i = 0; i < PDWMBAR_MAXTAGS; i++) {
		char n[8];

		g_snprintf(n, sizeof n, "%d", i + 1);
		b->tags[i] = gtk_label_new(n);
		gtk_widget_add_css_class(b->tags[i], "tag");
		g_object_set_data(G_OBJECT(b->tags[i]), "tag", GINT_TO_POINTER(i));
		clickable(b, b->tags[i], tag_click, TRUE);
		gtk_widget_set_visible(b->tags[i], FALSE);
		gtk_box_append(GTK_BOX(b->tagbox), b->tags[i]);
	}
	gtk_box_append(GTK_BOX(b->left), b->tagbox);

	b->layout = gtk_label_new("[]=");
	gtk_widget_add_css_class(b->layout, "layout");
	gtk_widget_set_tooltip_text(b->layout, "Next layout (right click: choose)");
	clickable(b, b->layout, layout_click, TRUE);
	gtk_box_append(GTK_BOX(b->left), b->layout);
	b->layout_pop = gtk_popover_new();
	gtk_widget_add_css_class(b->layout_pop, "pdwmbar-popover");
	gtk_popover_set_has_arrow(GTK_POPOVER(b->layout_pop), FALSE);
	b->layout_list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	gtk_popover_set_child(GTK_POPOVER(b->layout_pop), b->layout_list);
	gtk_widget_set_parent(b->layout_pop, b->layout);

	if (b->conf->show_profiles) {
		b->profiles = profiles_button_new(b->conf);
		gtk_box_append(GTK_BOX(b->left), b->profiles);
	}
	if (strcmp(b->conf->settings_icon, "png")) {
		char *name = g_strdup_printf("pdwmbar-%s", b->conf->settings_icon);
		GtkWidget *img = gtk_image_new_from_icon_name(name);

		/* the box draws the hover pill, the image inside it turns */
		gtk_image_set_pixel_size(GTK_IMAGE(img), MAX(b->conf->height - 16, 12));
		gtk_widget_add_css_class(img, "settings-icon");
		settings = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
		gtk_box_append(GTK_BOX(settings), img);
		g_free(name);
	} else {
		settings = icon_from_dir(b->conf, "1.png", isz);
	}
	if (settings) {
		char *cls = g_strconcat("icon-", b->conf->settings_icon, NULL);

		gtk_widget_add_css_class(settings, "settings");
		gtk_widget_add_css_class(settings, cls);
		g_free(cls);
		gtk_widget_set_tooltip_text(settings, "phyOS settings");
		clickable(b, settings, settings_click, FALSE);
		gtk_box_append(GTK_BOX(b->left), settings);
	}
}

/* ---- center island ---- */

static void build_center(Bar *b)
{
	b->center = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	gtk_widget_add_css_class(b->center, "island");
	gtk_widget_add_css_class(b->center, "center");
	b->title_icon = gtk_image_new();
	gtk_image_set_pixel_size(GTK_IMAGE(b->title_icon), MAX(b->conf->height - 18, 12));
	gtk_widget_add_css_class(b->title_icon, "title-icon");
	b->title_label = gtk_label_new(NULL);
	gtk_widget_add_css_class(b->title_label, "title");
	gtk_label_set_ellipsize(GTK_LABEL(b->title_label), PANGO_ELLIPSIZE_END);
	gtk_label_set_max_width_chars(GTK_LABEL(b->title_label), b->conf->title_chars);
	gtk_label_set_single_line_mode(GTK_LABEL(b->title_label), TRUE);
	gtk_box_append(GTK_BOX(b->center), b->title_icon);
	gtk_box_append(GTK_BOX(b->center), b->title_label);
	gtk_widget_set_visible(b->center, FALSE);
}

/* ---- right island ---- */

static void block_click(Bar *b, GtkWidget *w, int button, double x, double y)
{
	guint i;
	(void)x;
	(void)y;

	if (g_ptr_array_find(b->blockw, w, &i)) blocks_click(i, button);
}

static void tray_click(Bar *b, GtkWidget *w, int button, double x, double y)
{
	const char *id = g_object_get_data(G_OBJECT(w), "tray-id");
	graphene_point_t p = GRAPHENE_POINT_INIT((float)x, (float)y), out;
	guint i;
	(void)b;

	for (i = 0; i < tray_count(); i++) {
		TrayItem *it = tray_item(i);

		if (strcmp(tray_item_id(it), id)) continue;
		if (button == 4 || button == 5) {
			tray_item_scroll(it, button == 4 ? -1 : 1, FALSE);
			return;
		}
		/* items open their own windows at the pointer: give root coordinates */
		if (!gtk_widget_compute_point(w, GTK_WIDGET(b->win), &p, &out)) out = p;
		tray_item_click(it, w, button, b->x + out.x, b->y + out.y);
		return;
	}
}

static void build_right(Bar *b)
{
	b->right = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(b->right, "island");
	gtk_widget_add_css_class(b->right, "right");
	/* the tray: old X icons (an empty widget that an X window covers) and
	 * StatusNotifierItem icons */
	b->traybox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(b->traybox, "tray");
	gtk_widget_set_visible(b->traybox, FALSE);
	b->xholder = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(b->xholder, "xtray");
	gtk_widget_set_valign(b->xholder, GTK_ALIGN_CENTER);
	gtk_widget_set_visible(b->xholder, FALSE);
	b->snibox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_box_append(GTK_BOX(b->traybox), b->xholder);
	gtk_box_append(GTK_BOX(b->traybox), b->snibox);
	b->blockbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
	gtk_widget_add_css_class(b->blockbox, "blocks");
	gtk_box_append(GTK_BOX(b->right), b->traybox);
	gtk_box_append(GTK_BOX(b->right), b->blockbox);
	b->blockw = g_ptr_array_new();
}

/* the right island hides when it has nothing to show */
static void right_visibility(Bar *b)
{
	gboolean any = gtk_widget_get_visible(b->traybox);
	guint i;

	for (i = 0; i < b->blockw->len && !any; i++)
		any = gtk_widget_get_visible(g_ptr_array_index(b->blockw, i));
	gtk_widget_set_visible(b->right, any);
}

void bar_update_block(Bar *b, guint i)
{
	GtkWidget *w;
	const char *t;

	if (i >= b->blockw->len) return;
	w = g_ptr_array_index(b->blockw, i);
	t = blocks_text(i);
	gtk_label_set_text(GTK_LABEL(w), t);
	gtk_widget_set_visible(w, *t != '\0');
	if (blocks_critical(i)) gtk_widget_add_css_class(w, "critical");
	else gtk_widget_remove_css_class(w, "critical");
	right_visibility(b);
}

void bar_update_blocks(Bar *b)
{
	GtkWidget *c;
	guint i;

	while ((c = gtk_widget_get_first_child(b->blockbox))) gtk_box_remove(GTK_BOX(b->blockbox), c);
	g_ptr_array_set_size(b->blockw, 0);
	for (i = 0; i < blocks_count(); i++) {
		GtkWidget *l = gtk_label_new(NULL);
		char *cls = block_class(blocks_name(i));

		gtk_widget_add_css_class(l, "block");
		gtk_widget_add_css_class(l, cls);
		gtk_label_set_single_line_mode(GTK_LABEL(l), TRUE);
		g_free(cls);
		clickable(b, l, block_click, TRUE);
		gtk_box_append(GTK_BOX(b->blockbox), l);
		g_ptr_array_add(b->blockw, l);
		bar_update_block(b, i);
	}
	right_visibility(b);
}

void bar_update_tray(Bar *b)
{
	GtkWidget *c;
	guint i, n = b->conf->show_tray ? tray_count() : 0;
	int size = MAX(b->conf->height - 18, 12);

	while ((c = gtk_widget_get_first_child(b->snibox))) gtk_box_remove(GTK_BOX(b->snibox), c);
	for (i = 0; i < n; i++) {
		TrayItem *it = tray_item(i);
		GdkPaintable *icon = tray_item_icon(it, size);
		GtkWidget *img = icon ? gtk_image_new_from_paintable(icon) : gtk_image_new();
		const char *tip = tray_item_tooltip(it);

		if (icon) g_object_unref(icon);
		gtk_image_set_pixel_size(GTK_IMAGE(img), size);
		gtk_widget_add_css_class(img, "tray-item");
		g_object_set_data_full(G_OBJECT(img), "tray-id", g_strdup(tray_item_id(it)), g_free);
		if (tip && *tip) gtk_widget_set_tooltip_text(img, tip);
		clickable(b, img, tray_click, TRUE);
		gtk_box_append(GTK_BOX(b->snibox), img);
	}
	gtk_widget_set_visible(b->snibox, n > 0);
	gtk_widget_set_visible(b->traybox, n > 0 || gtk_widget_get_visible(b->xholder));
	right_visibility(b);
}

GtkWidget *bar_xtray_holder(Bar *b)
{
	return b->xholder;
}

GtkWindow *bar_window(Bar *b)
{
	return GTK_WINDOW(b->win);
}

void bar_update_profiles(Bar *b)
{
	if (b->profiles) profiles_button_refresh(b->profiles);
}

/* ---- pdwm state ---- */

static void set_class(GtkWidget *w, const char *cls, gboolean on)
{
	if (on) gtk_widget_add_css_class(w, cls);
	else gtk_widget_remove_css_class(w, cls);
}

void bar_update_pdwm(Bar *b)
{
	PdwmState *st = ipc_state();
	const MonState *m = st->connected ? ipc_monitor(bar_monnum(b)) : NULL;
	const ClientState *c = NULL;
	int i;

	/* tags: the ones in use and the ones on view, like pdwm's bar */
	for (i = 0; i < PDWMBAR_MAXTAGS; i++) {
		gboolean sel, occ, urg, show;

		if (!m || i >= st->ntags) {
			gtk_widget_set_visible(b->tags[i], FALSE);
			continue;
		}
		sel = (m->tags >> i) & 1;
		occ = (m->occupied >> i) & 1;
		urg = (m->urgent >> i) & 1;
		show = sel || occ || b->conf->show_empty_tags;
		if (st->tagnames[i]) gtk_label_set_text(GTK_LABEL(b->tags[i]), st->tagnames[i]);
		set_class(b->tags[i], "selected", sel);
		set_class(b->tags[i], "occupied", occ);
		set_class(b->tags[i], "urgent", urg);
		gtk_widget_set_visible(b->tags[i], show);
	}
	gtk_widget_set_visible(b->tagbox, m != NULL);
	gtk_widget_set_visible(b->layout, m != NULL);
	if (m) gtk_label_set_text(GTK_LABEL(b->layout), m->layout);
	set_class(b->win, "selected-monitor", m && m->selected);

	/* title of this monitor's focused window */
	if (m && m->focused) c = ipc_client(m->focused);
	if (!b->conf->show_title || !c || !c->title) {
		gtk_widget_set_visible(b->center, FALSE);
		b->title_window = 0;
		return;
	}
	gtk_label_set_text(GTK_LABEL(b->title_label), *c->title ? c->title : c->klass);
	gtk_widget_set_tooltip_text(b->title_label, c->title);
	set_class(b->center, "inactive", !m->selected);
	if (b->title_window != c->window) {
		GdkPaintable *icon = x11_window_icon(c->window, 2 * (b->conf->height - 18));

		b->title_window = c->window;
		if (icon) {
			gtk_image_set_from_paintable(GTK_IMAGE(b->title_icon), icon);
			g_object_unref(icon);
		} else {
			gtk_image_clear(GTK_IMAGE(b->title_icon));
		}
		gtk_widget_set_visible(b->title_icon, icon != NULL);
	}
	gtk_widget_set_visible(b->center, TRUE);
}

/* ---- the window ---- */

/* see-through when a compositor runs; picom often starts after the bar, so
 * follow it instead of looking once */
static gboolean update_shape(gpointer p)
{
	Bar *b = p;
	GtkWidget *isl[3] = { b->left, b->center, b->right };
	GdkRectangle r[3];
	int i, n = 0, scale = gtk_widget_get_scale_factor(b->win);

	b->shape_id = 0;
	if (!gtk_widget_get_mapped(b->win)) return G_SOURCE_REMOVE;
	if (!gtk_widget_has_css_class(b->win, "solid")) {
		if (b->nshape >= 0) x11_shape(GTK_WINDOW(b->win), NULL, 0, 0);
		b->nshape = -1;
		return G_SOURCE_REMOVE;
	}
	for (i = 0; i < 3; i++) {
		graphene_rect_t g;

		if (!gtk_widget_get_visible(isl[i]) || !gtk_widget_get_child_visible(isl[i]) ||
		    !gtk_widget_compute_bounds(isl[i], b->win, &g) || g.size.width < 1 ||
		    g.origin.x < 0 || g.origin.y < 0 || g.size.height < b->conf->height / 2)
			continue;
		r[n].x = (int)(g.origin.x * scale);
		r[n].y = (int)(g.origin.y * scale);
		r[n].width = (int)(g.size.width * scale + 0.5);
		r[n].height = (int)(g.size.height * scale + 0.5);
		n++;
	}
	if (n == 0) return G_SOURCE_REMOVE; /* not laid out yet */
	if (n == b->nshape && !memcmp(r, b->shape, n * sizeof *r)) return G_SOURCE_REMOVE;
	memcpy(b->shape, r, n * sizeof *r);
	b->nshape = n;
	/* the radius of .island in style.css */
	if (g_getenv("PDWMBAR_DEBUG")) g_printerr("pdwmbar: cut to %d islands, first %d,%d %dx%d\n", n, r[0].x, r[0].y, r[0].width, r[0].height);
	x11_shape(GTK_WINDOW(b->win), r, n, 12 * scale);
	return G_SOURCE_REMOVE;
}

static void queue_shape(Bar *b)
{
	if (!b->shape_id) b->shape_id = g_idle_add(update_shape, b);
}

static void after_layout(GdkFrameClock *fc, gpointer p)
{
	(void)fc;
	queue_shape(p);
}

static gboolean check_compositor(gpointer p)
{
	Bar *b = p;
	GtkWidget *win = b->win;
	gboolean solid = !x11_has_compositor();

	if (solid != gtk_widget_has_css_class(win, "solid") ||
	    !g_object_get_data(G_OBJECT(win), "debug-said")) {
		set_class(win, "solid", solid);
		queue_shape(b);
		if (gtk_widget_get_mapped(win)) {
			x11_debug_window(GTK_WINDOW(win), solid);
			xembed_debug();
			g_object_set_data(G_OBJECT(win), "debug-said", GINT_TO_POINTER(1));
		}
	}
	return G_SOURCE_CONTINUE;
}

static void follow_compositor(Bar *b)
{
	check_compositor(b);
	/* GTK does not notice a compositor that starts later; looking every two
	 * seconds is one round trip to the X server */
	g_object_set_data_full(G_OBJECT(b->win), "compositor-watch",
			       GUINT_TO_POINTER(g_timeout_add_seconds(2, check_compositor, b)),
			       (GDestroyNotify)(void (*)(void))g_source_remove);
}

static int bar_height(const Conf *c)
{
	return c->height + c->margin_top + c->margin_bottom;
}

Bar *bar_new(GtkApplication *app, const Conf *c, int x, int y, int w, int h)
{
	Bar *b = g_new0(Bar, 1);
	GtkWidget *cb;
	int bh = bar_height(c);

	b->conf = c;
	b->x = x;
	b->y = y;
	b->w = w;
	b->h = h;
	b->mon = -1;
	b->win = gtk_application_window_new(app);
	gtk_window_set_title(GTK_WINDOW(b->win), "pdwmbar");
	gtk_window_set_decorated(GTK_WINDOW(b->win), FALSE);
	gtk_window_set_resizable(GTK_WINDOW(b->win), FALSE);
	gtk_window_set_default_size(GTK_WINDOW(b->win), w, bh);
	gtk_widget_set_size_request(b->win, w, bh);
	gtk_widget_add_css_class(b->win, "pdwmbar");
	follow_compositor(b);

	build_left(b);
	build_center(b);
	build_right(b);
	cb = gtk_center_box_new();
	gtk_widget_add_css_class(cb, "bar");
	gtk_widget_set_margin_start(cb, c->margin_x);
	gtk_widget_set_margin_end(cb, c->margin_x);
	gtk_widget_set_margin_top(cb, c->margin_top);
	gtk_widget_set_margin_bottom(cb, c->margin_bottom);
	gtk_widget_set_size_request(b->left, -1, c->height);
	gtk_widget_set_size_request(b->center, -1, c->height);
	gtk_widget_set_size_request(b->right, -1, c->height);
	gtk_widget_set_valign(b->left, GTK_ALIGN_FILL);
	gtk_center_box_set_start_widget(GTK_CENTER_BOX(cb), b->left);
	gtk_center_box_set_center_widget(GTK_CENTER_BOX(cb), b->center);
	gtk_center_box_set_end_widget(GTK_CENTER_BOX(cb), b->right);
	gtk_window_set_child(GTK_WINDOW(b->win), cb);

	gtk_widget_realize(b->win);
	b->nshape = -1;
	b->fclock = g_object_ref(gdk_surface_get_frame_clock(gtk_native_get_surface(GTK_NATIVE(b->win))));
	b->layout_id = g_signal_connect(b->fclock, "layout", G_CALLBACK(after_layout), b);
	x11_make_dock(GTK_WINDOW(b->win), x, y, w, bh, y + bh, x, x + w - 1);
	gtk_window_present(GTK_WINDOW(b->win));
	x11_move(GTK_WINDOW(b->win), x, y, w, bh);

	bar_update_blocks(b);
	bar_update_tray(b);
	bar_update_pdwm(b);
	return b;
}

void bar_free(Bar *b)
{
	g_object_set_data(G_OBJECT(b->win), "compositor-watch", NULL);
	if (b->shape_id) g_source_remove(b->shape_id);
	g_signal_handler_disconnect(b->fclock, b->layout_id);
	g_object_unref(b->fclock);
	gtk_widget_unparent(b->layout_pop);
	gtk_window_destroy(GTK_WINDOW(b->win));
	g_ptr_array_unref(b->blockw);
	g_free(b);
}

void bar_geometry(const Bar *b, int *x, int *y, int *w, int *h)
{
	*x = b->x;
	*y = b->y;
	*w = b->w;
	*h = b->h;
}

void bar_set_monitor(Bar *b, int num)
{
	b->mon = num;
	bar_update_pdwm(b);
}

gboolean bar_snapshot_png(Bar *b, const char *path)
{
	GdkPaintable *pt = gtk_widget_paintable_new(b->win);
	GtkSnapshot *s = gtk_snapshot_new();
	GskRenderNode *node;
	GdkTexture *tex = NULL;
	GskRenderer *r = gtk_native_get_renderer(GTK_NATIVE(b->win));
	int w = gtk_widget_get_width(b->win), h = gtk_widget_get_height(b->win);
	gboolean ok = FALSE;

	gdk_paintable_snapshot(pt, s, w, h);
	node = gtk_snapshot_free_to_node(s);
	if (node && r) {
		tex = gsk_renderer_render_texture(r, node, &GRAPHENE_RECT_INIT(0, 0, w, h));
		ok = tex && gdk_texture_save_to_png(tex, path);
	}
	if (tex) g_object_unref(tex);
	if (node) gsk_render_node_unref(node);
	g_object_unref(pt);
	return ok;
}
