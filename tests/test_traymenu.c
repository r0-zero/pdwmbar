/* tests for the tray's dbusmenu reader: menus come from other programs, so a malformed or
 * hostile layout must be skipped, never crash the bar */
#include "../src/tray.c"

#include <stdio.h>

void pdwmbar_tray_changed(void) {}

static int fails;

#define CHECK(c)                                                                  \
	do {                                                                      \
		if (!(c)) {                                                       \
			fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #c);   \
			fails++;                                                  \
		}                                                                 \
	} while (0)

static GVariant *props(const char *label)
{
	GVariantBuilder b;

	g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
	if (label)
		g_variant_builder_add(&b, "{sv}", "label", g_variant_new_string(label));
	return g_variant_builder_end(&b);
}

/* (id, props, children) with the given children */
static GVariant *node(int id, const char *label, GVariant **kids, int n)
{
	GVariantBuilder b;

	g_variant_builder_init(&b, G_VARIANT_TYPE("av"));
	for (int i = 0; i < n; i++)
		g_variant_builder_add(&b, "v", kids[i]);
	return g_variant_new("(i@a{sv}av)", id, props(label), &b);
}

static int menu_items(GVariant *layout)
{
	GMenu *menu = g_menu_new();
	GSimpleActionGroup *g = g_simple_action_group_new();
	MenuReq req = { "x", "/m", NULL };
	int n = 0;

	g_variant_ref_sink(layout);
	build_menu(menu, layout, g, &req);
	for (int i = 0; i < g_menu_model_get_n_items(G_MENU_MODEL(menu)); i++) {
		GMenuModel *sec = g_menu_model_get_item_link(G_MENU_MODEL(menu), i, G_MENU_LINK_SECTION);
		if (sec) {
			n += g_menu_model_get_n_items(sec);
			g_object_unref(sec);
		}
	}
	g_variant_unref(layout);
	g_object_unref(menu);
	g_object_unref(g);
	return n;
}

int main(void)
{
	GVariant *k[3];

	/* a good menu with two items */
	k[0] = node(1, "Open", NULL, 0);
	k[1] = node(2, "Quit", NULL, 0);
	CHECK(menu_items(node(0, NULL, k, 2)) == 2);

	/* a child that is not a menu node is skipped, the good one stays */
	k[0] = g_variant_new_string("not a menu item");
	k[1] = node(2, "Quit", NULL, 0);
	k[2] = g_variant_new("(i)", 5);
	CHECK(menu_items(node(0, NULL, k, 3)) == 1);

	/* a submenu whose children are wrong is shown empty, not a crash */
	k[0] = g_variant_new_int32(7);
	{
		GVariant *sub = node(3, "More", k, 1);
		CHECK(menu_items(node(0, NULL, &sub, 1)) == 1);
	}

	/* very deep nesting stops at the depth limit */
	{
		GVariant *n = node(100, "leaf", NULL, 0);
		for (int d = 0; d < 5000; d++)
			n = node(d + 1, "level", &n, 1);
		CHECK(menu_items(node(0, NULL, &n, 1)) == 1);
	}

	/* the whole layout of the wrong type */
	CHECK(menu_items(g_variant_new_string("nope")) == 0);

	printf("test_traymenu: %s\n", fails ? "FAIL" : "ok");
	return fails ? 1 : 0;
}
