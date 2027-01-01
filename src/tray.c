/*
 * tray - StatusNotifierItem tray (the D-Bus tray of nm-applet, Discord,
 * Steam, Telegram, KeePassXC...). GTK4 has no XEmbed, so the old X tray is
 * not supported; most programs speak this one.
 *
 * pdwmbar is the org.kde.StatusNotifierWatcher when nobody else is, and a
 * host of that watcher either way. Menus come over com.canonical.dbusmenu and
 * open as GTK popover menus.
 */
#include "pdwmbar.h"

#define WATCHER_NAME "org.kde.StatusNotifierWatcher"
#define WATCHER_PATH "/StatusNotifierWatcher"
#define WATCHER_IFACE "org.kde.StatusNotifierWatcher"
#define ITEM_IFACE "org.kde.StatusNotifierItem"
#define MENU_IFACE "com.canonical.dbusmenu"

struct TrayItem {
	char *id; /* "bus/path" */
	char *bus;
	char *path;
	char *icon_name;
	char *theme_path;
	char *tooltip;
	char *title;
	char *status;
	char *menu_path;
	gboolean item_is_menu;
	GVariant *pixmap; /* a(iiay), may be NULL */
	guint sig_id;
	guint watch_id;
	GCancellable *cancel;
};

static GDBusConnection *bus;
static GPtrArray *items; /* TrayItem *, the ones on show */
static GPtrArray *watched; /* char * ids registered with our watcher */
static gboolean own_watcher;
static guint host_sig[2];

static const char watcher_xml[] =
	"<node><interface name='" WATCHER_IFACE "'>"
	"<method name='RegisterStatusNotifierItem'><arg type='s' direction='in'/></method>"
	"<method name='RegisterStatusNotifierHost'><arg type='s' direction='in'/></method>"
	"<property name='RegisteredStatusNotifierItems' type='as' access='read'/>"
	"<property name='IsStatusNotifierHostRegistered' type='b' access='read'/>"
	"<property name='ProtocolVersion' type='i' access='read'/>"
	"<signal name='StatusNotifierItemRegistered'><arg type='s'/></signal>"
	"<signal name='StatusNotifierItemUnregistered'><arg type='s'/></signal>"
	"<signal name='StatusNotifierHostRegistered'/>"
	"</interface></node>";

static void item_free(gpointer p)
{
	TrayItem *it = p;

	g_cancellable_cancel(it->cancel);
	g_object_unref(it->cancel);
	if (it->sig_id) g_dbus_connection_signal_unsubscribe(bus, it->sig_id);
	g_free(it->id);
	g_free(it->bus);
	g_free(it->path);
	g_free(it->icon_name);
	g_free(it->theme_path);
	g_free(it->tooltip);
	g_free(it->title);
	g_free(it->status);
	g_free(it->menu_path);
	if (it->pixmap) g_variant_unref(it->pixmap);
	g_free(it);
}

guint tray_count(void)
{
	guint i, n = 0;

	if (!items) return 0;
	for (i = 0; i < items->len; i++) {
		TrayItem *it = g_ptr_array_index(items, i);

		if (!it->status || g_strcmp0(it->status, "Passive")) n++;
	}
	return n;
}

/* i counts only the items on show (not Passive) */
TrayItem *tray_item(guint i)
{
	guint k;

	for (k = 0; items && k < items->len; k++) {
		TrayItem *it = g_ptr_array_index(items, k);

		if (it->status && !g_strcmp0(it->status, "Passive")) continue;
		if (i-- == 0) return it;
	}
	return NULL;
}

const char *tray_item_id(TrayItem *it)
{
	return it->id;
}

const char *tray_item_tooltip(TrayItem *it)
{
	return it->tooltip && *it->tooltip ? it->tooltip : it->title;
}

static TrayItem *find(const char *id)
{
	guint i;

	for (i = 0; items && i < items->len; i++) {
		TrayItem *it = g_ptr_array_index(items, i);

		if (!strcmp(it->id, id)) return it;
	}
	return NULL;
}

/* ---- icons ---- */

static GdkPaintable *pixmap_icon(GVariant *pm, int size)
{
	GVariantIter it;
	gint32 w, h, bw = 0, bh = 0;
	GVariant *data, *best = NULL;
	long score, bestscore = G_MAXLONG;
	GdkTexture *tex;
	GBytes *bytes;

	g_variant_iter_init(&it, pm);
	while (g_variant_iter_next(&it, "(ii@ay)", &w, &h, &data)) {
		gsize len = g_variant_get_size(data);

		if (w <= 0 || h <= 0 || w > 1024 || h > 1024 || len < (gsize)w * h * 4) {
			g_variant_unref(data);
			continue;
		}
		score = w >= size ? w - size : (size - w) * 4;
		if (score < bestscore) {
			if (best) g_variant_unref(best);
			best = data;
			bestscore = score;
			bw = w;
			bh = h;
		} else {
			g_variant_unref(data);
		}
	}
	if (!best) return NULL;
	/* ARGB32 in network byte order: A, R, G, B in memory */
	bytes = g_variant_get_data_as_bytes(best);
	tex = gdk_memory_texture_new(bw, bh, GDK_MEMORY_A8R8G8B8, bytes, (gsize)bw * 4);
	g_bytes_unref(bytes);
	g_variant_unref(best);
	return GDK_PAINTABLE(tex);
}

GdkPaintable *tray_item_icon(TrayItem *it, int size)
{
	GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
	GtkIconPaintable *ip;

	if (it->icon_name && *it->icon_name) {
		/* a regular file only: a FIFO or device would block the bar's main loop */
		if (g_path_is_absolute(it->icon_name) &&
		    g_file_test(it->icon_name, G_FILE_TEST_IS_REGULAR)) {
			GFile *f = g_file_new_for_path(it->icon_name);
			GdkTexture *t = gdk_texture_new_from_file(f, NULL);

			g_object_unref(f);
			if (t) return GDK_PAINTABLE(t);
		}
		if (it->theme_path && *it->theme_path) {
			/* the item's own icon folder, e.g. Electron apps put theirs in /tmp */
			char *file = NULL;
			const char *ext[] = { ".png", ".svg", "" };
			int k;

			for (k = 0; k < 3 && !file; k++) {
				char *f = g_strconcat(it->theme_path, "/", it->icon_name, ext[k], NULL);

				if (g_file_test(f, G_FILE_TEST_IS_REGULAR)) file = f;
				else g_free(f);
			}
			if (file) {
				GFile *f = g_file_new_for_path(file);
				GdkTexture *t = gdk_texture_new_from_file(f, NULL);

				g_object_unref(f);
				g_free(file);
				if (t) return GDK_PAINTABLE(t);
			}
		}
		if (gtk_icon_theme_has_icon(theme, it->icon_name)) {
			ip = gtk_icon_theme_lookup_icon(theme, it->icon_name, NULL, size, 1,
							GTK_TEXT_DIR_NONE, 0);
			if (ip) return GDK_PAINTABLE(ip);
		}
	}
	if (it->pixmap) return pixmap_icon(it->pixmap, size);
	ip = gtk_icon_theme_lookup_icon(theme, "application-x-executable", NULL, size, 1,
					GTK_TEXT_DIR_NONE, 0);
	return ip ? GDK_PAINTABLE(ip) : NULL;
}

/* ---- item properties ---- */

static char *dup_str(GVariant *dict, const char *key)
{
	const char *s = NULL;

	if (g_variant_lookup(dict, key, "&s", &s) || g_variant_lookup(dict, key, "&o", &s))
		return g_strdup(s);
	return NULL;
}

/* adds an item's icon folder once; adding it on every refresh grew the list and reloaded
 * the theme each time */
static void add_theme_path(const char *path)
{
	GtkIconTheme *theme = gtk_icon_theme_get_for_display(gdk_display_get_default());
	char **have = gtk_icon_theme_get_search_path(theme);
	gboolean found = FALSE;

	for (int i = 0; have && have[i]; i++)
		if (!strcmp(have[i], path)) {
			found = TRUE;
			break;
		}
	g_strfreev(have);
	if (!found)
		gtk_icon_theme_add_search_path(theme, path);
}

static void got_props(GObject *src, GAsyncResult *res, gpointer p)
{
	GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	GVariant *dict, *v;
	TrayItem *it = p;
	char *attention = NULL;

	if (!r) return; /* cancelled with the item, or it went away */
	dict = g_variant_get_child_value(r, 0);
	g_free(it->icon_name);
	g_free(it->theme_path);
	g_free(it->title);
	g_free(it->status);
	g_free(it->menu_path);
	it->icon_name = dup_str(dict, "IconName");
	attention = dup_str(dict, "AttentionIconName");
	it->theme_path = dup_str(dict, "IconThemePath");
	it->title = dup_str(dict, "Title");
	it->status = dup_str(dict, "Status");
	it->menu_path = dup_str(dict, "Menu");
	if (!g_variant_lookup(dict, "ItemIsMenu", "b", &it->item_is_menu)) it->item_is_menu = FALSE;
	if (it->status && !strcmp(it->status, "NeedsAttention") && attention && *attention) {
		g_free(it->icon_name);
		it->icon_name = attention;
		attention = NULL;
	}
	g_free(attention);
	if (it->pixmap) g_variant_unref(it->pixmap);
	it->pixmap = NULL;
	if ((v = g_variant_lookup_value(dict, "IconPixmap", G_VARIANT_TYPE("a(iiay)"))))
		it->pixmap = v;
	g_free(it->tooltip);
	it->tooltip = NULL;
	if ((v = g_variant_lookup_value(dict, "ToolTip", G_VARIANT_TYPE("(sa(iiay)ss)")))) {
		const char *t, *body;

		g_variant_get_child(v, 2, "&s", &t);
		g_variant_get_child(v, 3, "&s", &body);
		if (*t && *body) it->tooltip = g_strdup_printf("%s\n%s", t, body);
		else it->tooltip = g_strdup(*t ? t : body);
		g_variant_unref(v);
	}
	if (it->theme_path && *it->theme_path)
		add_theme_path(it->theme_path);
	g_variant_unref(dict);
	g_variant_unref(r);
	pdwmbar_tray_changed();
}

static void fetch_props(TrayItem *it)
{
	g_dbus_connection_call(bus, it->bus, it->path, "org.freedesktop.DBus.Properties", "GetAll",
			       g_variant_new("(s)", ITEM_IFACE), G_VARIANT_TYPE("(a{sv})"),
			       G_DBUS_CALL_FLAGS_NONE, 5000, it->cancel, got_props, it);
}

static void item_signal(GDBusConnection *c, const char *sender, const char *path,
			const char *iface, const char *sig, GVariant *params, gpointer p)
{
	(void)c;
	(void)sender;
	(void)path;
	(void)iface;
	(void)sig;
	(void)params;
	/* NewIcon, NewStatus, NewToolTip, NewTitle...: read everything again */
	fetch_props(p);
}

/* "service" may be a bus name, a bus name with a path, or only a path (then
 * the sender is the bus name) */
static void split_id(const char *service, const char *sender, char **busname, char **path)
{
	const char *slash = strchr(service, '/');

	if (service[0] == '/') {
		*busname = g_strdup(sender);
		*path = g_strdup(service);
	} else if (slash) {
		*busname = g_strndup(service, slash - service);
		*path = g_strdup(slash);
	} else {
		*busname = g_strdup(service);
		*path = g_strdup("/StatusNotifierItem");
	}
}

static void item_add(const char *id)
{
	TrayItem *it;
	char *b, *p;

	if (find(id)) return;
	split_id(id, NULL, &b, &p);
	if (!b || !*b) {
		g_free(b);
		g_free(p);
		return;
	}
	it = g_new0(TrayItem, 1);
	it->id = g_strdup(id);
	it->bus = b;
	it->path = p;
	it->cancel = g_cancellable_new();
	it->sig_id = g_dbus_connection_signal_subscribe(bus, it->bus, ITEM_IFACE, NULL, it->path,
							NULL, G_DBUS_SIGNAL_FLAGS_NONE,
							item_signal, it, NULL);
	g_ptr_array_add(items, it);
	fetch_props(it);
}

static void item_remove(const char *id)
{
	TrayItem *it = find(id);

	if (!it) return;
	g_ptr_array_remove(items, it);
	pdwmbar_tray_changed();
}

/* ---- our watcher ---- */

static void watcher_emit(const char *sig, const char *arg)
{
	g_dbus_connection_emit_signal(bus, NULL, WATCHER_PATH, WATCHER_IFACE, sig,
				      arg ? g_variant_new("(s)", arg) : NULL, NULL);
}

static void watched_vanished(GDBusConnection *c, const char *name, gpointer p)
{
	guint i;
	(void)c;
	(void)p;

	for (i = watched->len; i-- > 0;) {
		char *id = g_ptr_array_index(watched, i);

		if (g_str_has_prefix(id, name) && (id[strlen(name)] == '/' || !id[strlen(name)])) {
			char *copy = g_strdup(id);

			g_ptr_array_remove_index(watched, i);
			watcher_emit("StatusNotifierItemUnregistered", copy);
			item_remove(copy);
			g_free(copy);
		}
	}
}

/* note an item with our watcher, announce it and show it */
static void watch_item(const char *b, const char *ipath)
{
	char *id, *owner = NULL;
	guint i;

	/* one id per item: an app may register with its well-known name and
	 * later with its unique one (or be found by scan_items under either) */
	if (b[0] != ':') {
		GVariant *r = g_dbus_connection_call_sync(
			bus, "org.freedesktop.DBus", "/org/freedesktop/DBus", "org.freedesktop.DBus",
			"GetNameOwner", g_variant_new("(s)", b), G_VARIANT_TYPE("(s)"),
			G_DBUS_CALL_FLAGS_NONE, 1000, NULL, NULL);

		if (!r) return; /* nobody owns it (any more) */
		g_variant_get(r, "(s)", &owner);
		g_variant_unref(r);
		b = owner;
	}
	id = g_strconcat(b, ipath, NULL);

	for (i = 0; i < watched->len; i++)
		if (!strcmp(g_ptr_array_index(watched, i), id)) break;
	if (i == watched->len) {
		g_ptr_array_add(watched, g_strdup(id));
		g_bus_watch_name_on_connection(bus, b, G_BUS_NAME_WATCHER_FLAGS_NONE, NULL,
					       watched_vanished, NULL, NULL);
		watcher_emit("StatusNotifierItemRegistered", id);
	}
	item_add(id);
	g_free(id);
	g_free(owner);
}

/* Items that registered with an earlier watcher (pdwmbar restarted, or the
 * app started before the bar) are told about a new watcher only if they
 * follow its name, and Chromium based apps such as Electron do not. They
 * own org.kde.StatusNotifierItem-PID-N names, so look for those and take
 * each that answers on /StatusNotifierItem. */
static void scanned_item(GObject *src, GAsyncResult *res, gpointer p)
{
	char *name = p;
	GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);

	if (r) {
		watch_item(name, "/StatusNotifierItem");
		g_variant_unref(r);
	}
	g_free(name);
}

static void got_names(GObject *src, GAsyncResult *res, gpointer p)
{
	GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL);
	GVariantIter *it;
	const char *name;
	(void)p;

	if (!r) return;
	g_variant_get(r, "(as)", &it);
	while (g_variant_iter_next(it, "&s", &name)) {
		if (!g_str_has_prefix(name, "org.kde.StatusNotifierItem-")) continue;
		g_dbus_connection_call(bus, name, "/StatusNotifierItem", "org.freedesktop.DBus.Properties",
				       "Get", g_variant_new("(ss)", ITEM_IFACE, "Id"), NULL,
				       G_DBUS_CALL_FLAGS_NONE, 2000, NULL, scanned_item, g_strdup(name));
	}
	g_variant_iter_free(it);
	g_variant_unref(r);
}

static void scan_items(void)
{
	g_dbus_connection_call(bus, "org.freedesktop.DBus", "/org/freedesktop/DBus",
			       "org.freedesktop.DBus", "ListNames", NULL, G_VARIANT_TYPE("(as)"),
			       G_DBUS_CALL_FLAGS_NONE, -1, NULL, got_names, NULL);
}

static void watcher_call(GDBusConnection *c, const char *sender, const char *path,
			 const char *iface, const char *method, GVariant *params,
			 GDBusMethodInvocation *inv, gpointer p)
{
	const char *service;
	char *b, *ipath;
	(void)c;
	(void)path;
	(void)iface;
	(void)p;

	if (!strcmp(method, "RegisterStatusNotifierHost")) {
		g_dbus_method_invocation_return_value(inv, NULL);
		watcher_emit("StatusNotifierHostRegistered", NULL);
		return;
	}
	g_variant_get(params, "(&s)", &service);
	split_id(service, sender, &b, &ipath);
	watch_item(b, ipath);
	g_dbus_method_invocation_return_value(inv, NULL);
	g_free(b);
	g_free(ipath);
}

static GVariant *watcher_prop(GDBusConnection *c, const char *sender, const char *path,
			      const char *iface, const char *prop, GError **err, gpointer p)
{
	(void)c;
	(void)sender;
	(void)path;
	(void)iface;
	(void)err;
	(void)p;
	if (!strcmp(prop, "RegisteredStatusNotifierItems")) {
		GVariantBuilder b;
		guint i;

		g_variant_builder_init(&b, G_VARIANT_TYPE("as"));
		for (i = 0; i < watched->len; i++)
			g_variant_builder_add(&b, "s", (char *)g_ptr_array_index(watched, i));
		return g_variant_builder_end(&b);
	}
	if (!strcmp(prop, "IsStatusNotifierHostRegistered")) return g_variant_new_boolean(TRUE);
	if (!strcmp(prop, "ProtocolVersion")) return g_variant_new_int32(0);
	return NULL;
}

static const GDBusInterfaceVTable watcher_vtable = { watcher_call, watcher_prop, NULL, { 0 } };

/* ---- someone else's watcher ---- */

static void remote_signal(GDBusConnection *c, const char *sender, const char *path,
			  const char *iface, const char *sig, GVariant *params, gpointer p)
{
	const char *id;
	(void)c;
	(void)sender;
	(void)path;
	(void)iface;
	(void)p;

	if (!g_variant_is_of_type(params, G_VARIANT_TYPE("(s)"))) return;
	g_variant_get(params, "(&s)", &id);
	if (!strcmp(sig, "StatusNotifierItemRegistered")) item_add(id);
	else item_remove(id);
}

static void got_remote_items(GObject *src, GAsyncResult *res, gpointer p)
{
	GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL), *v;
	GVariantIter it;
	const char *id;
	(void)p;

	if (!r) return;
	g_variant_get(r, "(v)", &v);
	if (g_variant_is_of_type(v, G_VARIANT_TYPE("as"))) {
		g_variant_iter_init(&it, v);
		while (g_variant_iter_next(&it, "&s", &id)) item_add(id);
	}
	g_variant_unref(v);
	g_variant_unref(r);
}

static void use_remote_watcher(void)
{
	char *host = g_strdup_printf("org.kde.StatusNotifierHost-%d", getpid());

	g_bus_own_name_on_connection(bus, host, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL,
				     NULL);
	g_dbus_connection_call(bus, WATCHER_NAME, WATCHER_PATH, WATCHER_IFACE,
			       "RegisterStatusNotifierHost", g_variant_new("(s)", host), NULL,
			       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
	g_dbus_connection_call(bus, WATCHER_NAME, WATCHER_PATH, "org.freedesktop.DBus.Properties",
			       "Get",
			       g_variant_new("(ss)", WATCHER_IFACE, "RegisteredStatusNotifierItems"),
			       G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, -1, NULL,
			       got_remote_items, NULL);
	g_free(host);
}

static void name_acquired(GDBusConnection *c, const char *name, gpointer p)
{
	(void)c;
	(void)name;
	(void)p;
	own_watcher = TRUE;
	watcher_emit("StatusNotifierHostRegistered", NULL);
	scan_items();
}

static void name_lost(GDBusConnection *c, const char *name, gpointer p)
{
	(void)c;
	(void)name;
	(void)p;
	if (own_watcher || !bus) return;
	/* another watcher runs (a second bar, a desktop's tray): be its host */
	if (!host_sig[0]) {
		host_sig[0] = g_dbus_connection_signal_subscribe(
			bus, WATCHER_NAME, WATCHER_IFACE, "StatusNotifierItemRegistered",
			WATCHER_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, remote_signal, NULL, NULL);
		host_sig[1] = g_dbus_connection_signal_subscribe(
			bus, WATCHER_NAME, WATCHER_IFACE, "StatusNotifierItemUnregistered",
			WATCHER_PATH, NULL, G_DBUS_SIGNAL_FLAGS_NONE, remote_signal, NULL, NULL);
	}
	use_remote_watcher();
}

void tray_start(void)
{
	GError *err = NULL;
	GDBusNodeInfo *info;

	items = g_ptr_array_new_with_free_func(item_free);
	watched = g_ptr_array_new_with_free_func(g_free);
	if (!(bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, &err))) {
		g_message("pdwmbar: no session bus, the tray stays empty: %s", err->message);
		g_error_free(err);
		return;
	}
	info = g_dbus_node_info_new_for_xml(watcher_xml, NULL);
	g_dbus_connection_register_object(bus, WATCHER_PATH, info->interfaces[0], &watcher_vtable,
					  NULL, NULL, NULL);
	g_dbus_node_info_unref(info);
	g_bus_own_name_on_connection(bus, WATCHER_NAME, G_BUS_NAME_OWNER_FLAGS_NONE, name_acquired,
				     name_lost, NULL, NULL);
}

/* ---- clicks and menus (com.canonical.dbusmenu) ---- */

typedef struct {
	char *bus;
	char *path;
	GtkWidget *anchor;
} MenuReq;

static void menu_req_free(MenuReq *m)
{
	g_free(m->bus);
	g_free(m->path);
	g_object_unref(m->anchor);
	g_free(m);
}

/* "_Open" -> "Open"; "__" stays "_" */
static char *strip_mnemonic(const char *s)
{
	GString *o = g_string_new(NULL);

	for (; *s; s++) {
		if (*s == '_') {
			if (s[1] == '_') g_string_append_c(o, '_'), s++;
			continue;
		}
		g_string_append_c(o, *s);
	}
	return g_string_free(o, FALSE);
}

typedef struct {
	char *bus;
	char *path;
	int id;
} MenuAct;

static void menu_act_free(gpointer p)
{
	MenuAct *a = p;

	g_free(a->bus);
	g_free(a->path);
	g_free(a);
}

static void menu_activate(GSimpleAction *act, GVariant *param, gpointer p)
{
	MenuAct *a = p;
	(void)act;
	(void)param;

	g_dbus_connection_call(bus, a->bus, a->path, MENU_IFACE, "Event",
			       g_variant_new("(isvu)", a->id, "clicked", g_variant_new_int32(0),
					     (guint32)(g_get_monotonic_time() / 1000)),
			       NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

/* one dbusmenu node: (id, properties, children) */
#define MENU_NODE_TYPE G_VARIANT_TYPE("(ia{sv}av)")
/* deeper menus than this are cut; a hostile app can't recurse the bar off its stack */
#define MENU_MAX_DEPTH 16

static void build_menu_at(GMenu *menu, GVariant *layout, GSimpleActionGroup *group,
			  const MenuReq *req, int depth)
{
	GVariantIter it;
	GVariant *child, *props, *kids;
	gint32 id;
	GMenu *section;

	/* the layout comes from another program: check every node before reading it */
	if (depth > MENU_MAX_DEPTH || !g_variant_is_of_type(layout, MENU_NODE_TYPE))
		return;
	section = g_menu_new();
	g_variant_get_child(layout, 2, "@av", &kids);
	g_variant_iter_init(&it, kids);
	while (g_variant_iter_next(&it, "v", &child)) {
		const char *label = "", *type = "", *ttype = "";
		gboolean enabled = TRUE, visible = TRUE;
		gint32 tstate = 0;
		GVariant *sub;
		char aname[32], *text;
		GMenuItem *mi;
		GSimpleAction *act;
		MenuAct *ma;

		if (!g_variant_is_of_type(child, MENU_NODE_TYPE)) {
			g_variant_unref(child);
			continue;
		}
		g_variant_get_child(child, 0, "i", &id);
		props = g_variant_get_child_value(child, 1);
		g_variant_lookup(props, "label", "&s", &label);
		g_variant_lookup(props, "type", "&s", &type);
		g_variant_lookup(props, "enabled", "b", &enabled);
		g_variant_lookup(props, "visible", "b", &visible);
		g_variant_lookup(props, "toggle-type", "&s", &ttype);
		g_variant_lookup(props, "toggle-state", "i", &tstate);
		if (!visible) goto next;
		if (!strcmp(type, "separator")) {
			if (g_menu_model_get_n_items(G_MENU_MODEL(section))) {
				g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
				g_object_unref(section);
				section = g_menu_new();
			}
			goto next;
		}
		text = strip_mnemonic(label);
		g_snprintf(aname, sizeof aname, "i%d", id);
		sub = g_variant_get_child_value(child, 2);
		if (g_variant_n_children(sub)) {
			GMenu *submenu = g_menu_new();

			build_menu_at(submenu, child, group, req, depth + 1);
			g_menu_append_submenu(section, text, G_MENU_MODEL(submenu));
			g_object_unref(submenu);
		} else {
			ma = g_new0(MenuAct, 1);
			ma->bus = g_strdup(req->bus);
			ma->path = g_strdup(req->path);
			ma->id = id;
			if (*ttype)
				act = g_simple_action_new_stateful(aname, NULL,
								   g_variant_new_boolean(tstate == 1));
			else
				act = g_simple_action_new(aname, NULL);
			g_simple_action_set_enabled(act, enabled);
			g_signal_connect_data(act, "activate", G_CALLBACK(menu_activate), ma,
					      (GClosureNotify)(void (*)(void))menu_act_free, 0);
			g_action_map_add_action(G_ACTION_MAP(group), G_ACTION(act));
			g_object_unref(act);
			mi = g_menu_item_new(text, NULL);
			{
				char *full = g_strconcat("tray.", aname, NULL);

				g_menu_item_set_detailed_action(mi, full);
				g_free(full);
			}
			g_menu_append_item(section, mi);
			g_object_unref(mi);
		}
		g_variant_unref(sub);
		g_free(text);
next:
		g_variant_unref(props);
		g_variant_unref(child);
	}
	if (g_menu_model_get_n_items(G_MENU_MODEL(section)))
		g_menu_append_section(menu, NULL, G_MENU_MODEL(section));
	g_object_unref(section);
	g_variant_unref(kids);
}

static void build_menu(GMenu *menu, GVariant *layout, GSimpleActionGroup *group,
		       const MenuReq *req)
{
	build_menu_at(menu, layout, group, req, 0);
}

static void popover_closed(GtkPopover *po, gpointer p)
{
	(void)p;
	/* the popover's parent is the tray button; leave it once it is done */
	g_idle_add_once((GSourceOnceFunc)gtk_widget_unparent, po);
}

static gboolean menu_fit(gpointer p)
{
	GtkWidget *po = p;
	int nat = 0;

	if (gtk_widget_get_mapped(po) && gtk_widget_get_width(po) > 0) {
		gtk_widget_measure(po, GTK_ORIENTATION_VERTICAL, gtk_widget_get_width(po), NULL, &nat,
				   NULL, NULL);
		if (nat > gtk_widget_get_height(po)) {
			gtk_widget_set_size_request(po, -1, nat);
			gtk_popover_present(GTK_POPOVER(po));
		}
	}
	g_object_unref(po);
	return G_SOURCE_REMOVE;
}

/* GTK 4.14 on X11 sizes a popover menu's window a row too short the first
 * time it opens: grow it once it is on screen */
static void menu_mapped(GtkWidget *po, gpointer p)
{
	(void)p;
	g_idle_add(menu_fit, g_object_ref(po));
}

static void got_layout(GObject *src, GAsyncResult *res, gpointer p)
{
	GVariant *r = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, NULL), *layout;
	MenuReq *req = p;
	GMenu *menu;
	GSimpleActionGroup *group;
	GtkWidget *po;
	guint32 rev;

	if (!r) {
		menu_req_free(req);
		return;
	}
	g_variant_get(r, "(u@(ia{sv}av))", &rev, &layout);
	menu = g_menu_new();
	group = g_simple_action_group_new();
	build_menu(menu, layout, group, req);
	if (g_menu_model_get_n_items(G_MENU_MODEL(menu)) && gtk_widget_get_root(req->anchor)) {
		po = gtk_popover_menu_new_from_model_full(G_MENU_MODEL(menu), GTK_POPOVER_MENU_NESTED);
		gtk_widget_insert_action_group(po, "tray", G_ACTION_GROUP(group));
		gtk_widget_add_css_class(po, "pdwmbar-menu");
		gtk_widget_set_parent(po, req->anchor);
		gtk_popover_set_has_arrow(GTK_POPOVER(po), FALSE);
		g_signal_connect(po, "closed", G_CALLBACK(popover_closed), NULL);
		g_signal_connect(po, "map", G_CALLBACK(menu_mapped), NULL);
		gtk_popover_popup(GTK_POPOVER(po));
	}
	g_object_unref(group);
	g_object_unref(menu);
	g_variant_unref(layout);
	g_variant_unref(r);
	menu_req_free(req);
}

static void show_menu(TrayItem *it, GtkWidget *anchor)
{
	MenuReq *req = g_new0(MenuReq, 1);
	const char *props[] = { "label", "enabled", "visible", "type", "toggle-type",
				"toggle-state", "children-display", NULL };

	req->bus = g_strdup(it->bus);
	req->path = g_strdup(it->menu_path);
	req->anchor = g_object_ref(anchor);
	g_dbus_connection_call(bus, it->bus, it->menu_path, MENU_IFACE, "AboutToShow",
			       g_variant_new("(i)", 0), NULL, G_DBUS_CALL_FLAGS_NONE, 1000, NULL,
			       NULL, NULL);
	g_dbus_connection_call(bus, it->bus, it->menu_path, MENU_IFACE, "GetLayout",
			       g_variant_new("(ii^as)", 0, -1, props),
			       G_VARIANT_TYPE("(u(ia{sv}av))"), G_DBUS_CALL_FLAGS_NONE, 5000, NULL,
			       got_layout, req);
}

void tray_item_click(TrayItem *it, GtkWidget *anchor, int button, double x, double y)
{
	const char *method;
	gboolean has_menu = it->menu_path && *it->menu_path && strcmp(it->menu_path, "/");

	if (!bus) return;
	if ((button == 3 || (button == 1 && it->item_is_menu)) && has_menu) {
		show_menu(it, anchor);
		return;
	}
	method = button == 1 ? "Activate" : button == 2 ? "SecondaryActivate" : "ContextMenu";
	g_dbus_connection_call(bus, it->bus, it->path, ITEM_IFACE, method,
			       g_variant_new("(ii)", (gint32)x, (gint32)y), NULL,
			       G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}

void tray_item_scroll(TrayItem *it, int delta, gboolean horizontal)
{
	if (!bus) return;
	g_dbus_connection_call(bus, it->bus, it->path, ITEM_IFACE, "Scroll",
			       g_variant_new("(is)", delta, horizontal ? "horizontal" : "vertical"),
			       NULL, G_DBUS_CALL_FLAGS_NONE, -1, NULL, NULL, NULL);
}
