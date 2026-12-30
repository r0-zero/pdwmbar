/*
 * A tiny StatusNotifierItem with a dbusmenu, for tests: it registers with the
 * watcher, shows a blue square, and prints every call it gets on stdout
 * ("Activate x y", "Event 2 clicked", ...).
 */
#include <gio/gio.h>
#include <stdio.h>
#include <unistd.h>

static const char xml[] =
	"<node>"
	"<interface name='org.kde.StatusNotifierItem'>"
	"<method name='Activate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
	"<method name='SecondaryActivate'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
	"<method name='ContextMenu'><arg type='i' direction='in'/><arg type='i' direction='in'/></method>"
	"<method name='Scroll'><arg type='i' direction='in'/><arg type='s' direction='in'/></method>"
	"<property name='Id' type='s' access='read'/>"
	"<property name='Title' type='s' access='read'/>"
	"<property name='Status' type='s' access='read'/>"
	"<property name='IconName' type='s' access='read'/>"
	"<property name='IconPixmap' type='a(iiay)' access='read'/>"
	"<property name='Menu' type='o' access='read'/>"
	"<property name='ItemIsMenu' type='b' access='read'/>"
	"<property name='ToolTip' type='(sa(iiay)ss)' access='read'/>"
	"<signal name='NewIcon'/>"
	"</interface>"
	"<interface name='com.canonical.dbusmenu'>"
	"<method name='GetLayout'><arg type='i' direction='in'/><arg type='i' direction='in'/>"
	"<arg type='as' direction='in'/><arg type='u' direction='out'/>"
	"<arg type='(ia{sv}av)' direction='out'/></method>"
	"<method name='Event'><arg type='i' direction='in'/><arg type='s' direction='in'/>"
	"<arg type='v' direction='in'/><arg type='u' direction='in'/></method>"
	"<method name='AboutToShow'><arg type='i' direction='in'/><arg type='b' direction='out'/></method>"
	"</interface></node>";

static GVariant *menu_item(int id, const char *label, const char *type, GVariant *kids)
{
	GVariantBuilder p;

	g_variant_builder_init(&p, G_VARIANT_TYPE("a{sv}"));
	if (label) g_variant_builder_add(&p, "{sv}", "label", g_variant_new_string(label));
	if (type) g_variant_builder_add(&p, "{sv}", "type", g_variant_new_string(type));
	if (!kids) kids = g_variant_new_array(G_VARIANT_TYPE_VARIANT, NULL, 0);
	return g_variant_new("(ia{sv}@av)", id, &p, kids);
}

static GVariant *layout(void)
{
	GVariant *sub[] = { g_variant_new_variant(menu_item(11, "Sub _item", NULL, NULL)) };
	GVariant *kids[] = {
		g_variant_new_variant(menu_item(1, "_Open window", NULL, NULL)),
		g_variant_new_variant(menu_item(2, NULL, "separator", NULL)),
		g_variant_new_variant(menu_item(3, "More", NULL,
						g_variant_new_array(G_VARIANT_TYPE_VARIANT, sub, 1))),
		g_variant_new_variant(menu_item(4, "_Quit", NULL, NULL)),
	};

	return menu_item(0, NULL, NULL, g_variant_new_array(G_VARIANT_TYPE_VARIANT, kids, 4));
}

static void call(GDBusConnection *c, const char *sender, const char *path, const char *iface,
		 const char *method, GVariant *params, GDBusMethodInvocation *inv, gpointer p)
{
	char *s = g_variant_print(params, FALSE);

	printf("%s %s\n", method, s);
	fflush(stdout);
	g_free(s);
	if (!g_strcmp0(method, "GetLayout"))
		g_dbus_method_invocation_return_value(inv, g_variant_new("(u@(ia{sv}av))", 1, layout()));
	else if (!g_strcmp0(method, "AboutToShow"))
		g_dbus_method_invocation_return_value(inv, g_variant_new("(b)", FALSE));
	else
		g_dbus_method_invocation_return_value(inv, NULL);
}

static GVariant *getprop(GDBusConnection *c, const char *sender, const char *path,
			 const char *iface, const char *prop, GError **err, gpointer p)
{
	if (!g_strcmp0(prop, "Id")) return g_variant_new_string("test");
	if (!g_strcmp0(prop, "Title")) return g_variant_new_string("Test item");
	if (!g_strcmp0(prop, "Status")) return g_variant_new_string("Active");
	if (!g_strcmp0(prop, "IconName")) return g_variant_new_string("");
	if (!g_strcmp0(prop, "Menu")) return g_variant_new_object_path("/MenuBar");
	if (!g_strcmp0(prop, "ItemIsMenu")) return g_variant_new_boolean(FALSE);
	if (!g_strcmp0(prop, "ToolTip"))
		return g_variant_new("(s@a(iiay)ss)", "", g_variant_new_array(G_VARIANT_TYPE("(iiay)"), NULL, 0),
				     "Test item", "it works");
	if (!g_strcmp0(prop, "IconPixmap")) {
		guchar px[22 * 22 * 4];
		GVariant *data, *one;
		int i;

		for (i = 0; i < 22 * 22; i++) {
			px[i * 4] = 0xff; /* A */
			px[i * 4 + 1] = 0x1e; /* R */
			px[i * 4 + 2] = 0x90; /* G */
			px[i * 4 + 3] = 0xff; /* B */
		}
		data = g_variant_new_fixed_array(G_VARIANT_TYPE_BYTE, px, sizeof px, 1);
		one = g_variant_new("(ii@ay)", 22, 22, data);
		return g_variant_new_array(G_VARIANT_TYPE("(iiay)"), &one, 1);
	}
	return NULL;
}

static const GDBusInterfaceVTable vt = { call, getprop, NULL, { 0 } };

int main(void)
{
	GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, NULL, NULL);
	GDBusNodeInfo *info = g_dbus_node_info_new_for_xml(xml, NULL);
	GMainLoop *loop = g_main_loop_new(NULL, FALSE);

	g_dbus_connection_register_object(bus, "/StatusNotifierItem", info->interfaces[0], &vt, NULL,
					  NULL, NULL);
	g_dbus_connection_register_object(bus, "/MenuBar", info->interfaces[1], &vt, NULL, NULL,
					  NULL);
	/* like Chromium and Qt: a well-known name, and no new registration when
	 * a watcher comes later */
	{
		char *name = g_strdup_printf("org.kde.StatusNotifierItem-%d-1", (int)getpid());

		g_bus_own_name_on_connection(bus, name, G_BUS_NAME_OWNER_FLAGS_NONE, NULL, NULL, NULL,
					     NULL);
		g_free(name);
	}
	g_dbus_connection_call_sync(bus, "org.kde.StatusNotifierWatcher", "/StatusNotifierWatcher",
				    "org.kde.StatusNotifierWatcher", "RegisterStatusNotifierItem",
				    g_variant_new("(s)", "/StatusNotifierItem"), NULL,
				    G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL);
	printf("registered %s\n", g_dbus_connection_get_unique_name(bus));
	fflush(stdout);
	g_main_loop_run(loop);
	return 0;
}
