/*
 * profiles - the workspace profile switcher (pdwm-layout).
 *
 * The button shows the profile last restored or saved from here. Its
 * popover lists the profiles (the login one is marked), restores one with a
 * click, saves over one with its save button, and saves the current windows
 * as a new profile. The list is read with "pdwm-layout list" each time the
 * popover opens; profiles live in ~/.config/phyos/pdwm/layouts.
 */
#include "pdwmbar.h"

#define GLYPH "\uf009" /* nf-fa-th_large */

typedef struct {
	const Conf *conf;
	GtkWidget *button; /* GtkMenuButton */
	GtkWidget *label;
	GtkWidget *popover;
	GtkWidget *list;
	GtkWidget *entry;
	GtkWidget *status;
	char *current;
} Profiles;

static void set_status(Profiles *p, const char *text, gboolean error)
{
	gtk_label_set_text(GTK_LABEL(p->status), text ? text : "");
	gtk_widget_set_visible(p->status, text && *text);
	if (error) gtk_widget_add_css_class(p->status, "error");
	else gtk_widget_remove_css_class(p->status, "error");
}

static void set_current(Profiles *p, const char *name)
{
	g_free(p->current);
	p->current = g_strdup(name);
	gtk_label_set_text(GTK_LABEL(p->label), name && *name ? name : "");
	gtk_widget_set_visible(p->label, name && *name);
	if (name) conf_state_set(p->conf, "profile", name);
}

typedef struct {
	Profiles *p;
	char *name;
	gboolean save;
} Run;

static void run_done(GObject *src, GAsyncResult *res, gpointer data)
{
	Run *r = data;
	char *out = NULL, *err = NULL;
	GError *e = NULL;

	if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, &err, &e)) {
		set_status(r->p, e->message, TRUE);
		g_error_free(e);
	} else if (!g_subprocess_get_successful(G_SUBPROCESS(src))) {
		char *msg = g_strstrip(g_strdup(err && *err ? err : out ? out : ""));

		set_status(r->p, *msg ? msg : "pdwm-layout failed", TRUE);
		g_free(msg);
	} else {
		set_current(r->p, r->name);
		if (r->save) {
			char *msg = g_strdup_printf("Saved \"%s\"", r->name);

			set_status(r->p, msg, FALSE);
			g_free(msg);
			gtk_editable_set_text(GTK_EDITABLE(r->p->entry), "");
		} else {
			gtk_popover_popdown(GTK_POPOVER(r->p->popover));
		}
		pdwmbar_profiles_changed();
	}
	g_free(out);
	g_free(err);
	g_free(r->name);
	g_free(r);
	g_object_unref(src);
}

static void run_layout(Profiles *p, const char *verb, const char *name)
{
	GError *e = NULL;
	GSubprocess *sp;
	Run *r;

	if (!name || !*name) return;
	sp = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE | G_SUBPROCESS_FLAGS_STDERR_PIPE, &e,
			      "pdwm-layout", verb, name, NULL);
	if (!sp) {
		set_status(p, e->message, TRUE);
		g_error_free(e);
		return;
	}
	r = g_new0(Run, 1);
	r->p = p;
	r->name = g_strdup(name);
	r->save = !strcmp(verb, "save");
	set_status(p, r->save ? "Saving..." : "Restoring...", FALSE);
	g_subprocess_communicate_utf8_async(sp, NULL, NULL, run_done, r);
}

static void on_restore(GtkButton *b, gpointer data)
{
	run_layout(data, "restore", g_object_get_data(G_OBJECT(b), "profile"));
}

static void on_save_over(GtkButton *b, gpointer data)
{
	run_layout(data, "save", g_object_get_data(G_OBJECT(b), "profile"));
}

static void on_save_new(GtkWidget *w, gpointer data)
{
	Profiles *p = data;
	char *name = g_strstrip(g_strdup(gtk_editable_get_text(GTK_EDITABLE(p->entry))));
	(void)w;

	run_layout(p, "save", name);
	g_free(name);
}

static void add_row(Profiles *p, const char *name, gboolean login)
{
	GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
	GtkWidget *go = gtk_button_new(), *save, *inner, *l;

	inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
	l = gtk_label_new(name);
	gtk_label_set_xalign(GTK_LABEL(l), 0);
	gtk_widget_set_hexpand(l, TRUE);
	gtk_box_append(GTK_BOX(inner), l);
	if (login) {
		GtkWidget *tag = gtk_label_new("login");

		gtk_widget_add_css_class(tag, "profile-login");
		gtk_widget_set_tooltip_text(tag, "Restored when pdwm starts (pdwm-layout autostart)");
		gtk_box_append(GTK_BOX(inner), tag);
	}
	gtk_button_set_child(GTK_BUTTON(go), inner);
	gtk_widget_add_css_class(go, "flat");
	gtk_widget_add_css_class(go, "profile-row");
	if (p->current && !strcmp(p->current, name)) gtk_widget_add_css_class(go, "current");
	gtk_widget_set_hexpand(go, TRUE);
	gtk_widget_set_tooltip_text(go, "Restore this profile");
	g_object_set_data_full(G_OBJECT(go), "profile", g_strdup(name), g_free);
	g_signal_connect(go, "clicked", G_CALLBACK(on_restore), p);

	save = gtk_button_new_from_icon_name("document-save-symbolic");
	gtk_widget_add_css_class(save, "flat");
	gtk_widget_add_css_class(save, "profile-save");
	gtk_widget_set_tooltip_text(save, "Save the open windows into this profile");
	g_object_set_data_full(G_OBJECT(save), "profile", g_strdup(name), g_free);
	g_signal_connect(save, "clicked", G_CALLBACK(on_save_over), p);

	gtk_box_append(GTK_BOX(row), go);
	gtk_box_append(GTK_BOX(row), save);
	gtk_box_append(GTK_BOX(p->list), row);
}

static void clear_list(Profiles *p)
{
	GtkWidget *c;

	while ((c = gtk_widget_get_first_child(p->list))) gtk_box_remove(GTK_BOX(p->list), c);
}

static void list_done(GObject *src, GAsyncResult *res, gpointer data)
{
	Profiles *p = data;
	char *out = NULL, **lines;
	int i, n = 0;

	clear_list(p);
	if (!g_subprocess_communicate_utf8_finish(G_SUBPROCESS(src), res, &out, NULL, NULL) ||
	    !g_subprocess_get_successful(G_SUBPROCESS(src))) {
		set_status(p, "pdwm-layout is not installed or failed", TRUE);
		g_free(out);
		g_object_unref(src);
		return;
	}
	lines = g_strsplit(out ? out : "", "\n", -1);
	for (i = 0; lines[i]; i++) {
		const char *l = lines[i];

		/* "* name" is the login profile, "  name" the others */
		if (strlen(l) < 3 || (l[0] != '*' && l[0] != ' ') || l[1] != ' ') continue;
		add_row(p, l + 2, l[0] == '*');
		n++;
	}
	if (!n) {
		GtkWidget *e = gtk_label_new("No profiles yet. Name one below to save your windows.");

		gtk_label_set_wrap(GTK_LABEL(e), TRUE);
		gtk_label_set_max_width_chars(GTK_LABEL(e), 30);
		gtk_widget_add_css_class(e, "dim-label");
		gtk_box_append(GTK_BOX(p->list), e);
	}
	g_strfreev(lines);
	g_free(out);
	g_object_unref(src);
}

static void refresh_list(Profiles *p)
{
	GSubprocess *sp = g_subprocess_new(G_SUBPROCESS_FLAGS_STDOUT_PIPE |
						   G_SUBPROCESS_FLAGS_STDERR_SILENCE,
					   NULL, "pdwm-layout", "list", NULL);

	if (!sp) {
		clear_list(p);
		set_status(p, "pdwm-layout is not installed", TRUE);
		return;
	}
	g_subprocess_communicate_utf8_async(sp, NULL, NULL, list_done, p);
}

static void on_show(GtkWidget *w, gpointer data)
{
	Profiles *p = data;
	(void)w;

	set_status(p, NULL, FALSE);
	refresh_list(p);
	gtk_widget_grab_focus(p->entry);
}

static void profiles_free(gpointer data)
{
	Profiles *p = data;

	g_free(p->current);
	g_free(p);
}

GtkWidget *profiles_button_new(const Conf *c)
{
	Profiles *p = g_new0(Profiles, 1);
	GtkWidget *content, *head, *glyph, *add, *savebtn, *scroll;
	char *last;

	p->conf = c;
	p->button = gtk_menu_button_new();
	gtk_widget_add_css_class(p->button, "profiles");
	gtk_widget_set_tooltip_text(p->button, "Workspace profiles");
	content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	glyph = gtk_label_new(GLYPH);
	gtk_widget_add_css_class(glyph, "glyph");
	p->label = gtk_label_new(NULL);
	gtk_box_append(GTK_BOX(content), glyph);
	gtk_box_append(GTK_BOX(content), p->label);
	gtk_menu_button_set_child(GTK_MENU_BUTTON(p->button), content);
	gtk_menu_button_set_always_show_arrow(GTK_MENU_BUTTON(p->button), FALSE);

	p->popover = gtk_popover_new();
	gtk_widget_add_css_class(p->popover, "pdwmbar-popover");
	gtk_popover_set_has_arrow(GTK_POPOVER(p->popover), FALSE);
	content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
	gtk_widget_add_css_class(content, "profiles-box");
	head = gtk_label_new("Workspace profiles");
	gtk_label_set_xalign(GTK_LABEL(head), 0);
	gtk_widget_add_css_class(head, "popover-title");
	gtk_box_append(GTK_BOX(content), head);

	p->list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
	scroll = gtk_scrolled_window_new();
	gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll), GTK_POLICY_NEVER,
				       GTK_POLICY_AUTOMATIC);
	gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(scroll), TRUE);
	gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(scroll), 360);
	gtk_scrolled_window_set_child(GTK_SCROLLED_WINDOW(scroll), p->list);
	gtk_box_append(GTK_BOX(content), scroll);

	add = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
	gtk_widget_add_css_class(add, "profile-new");
	p->entry = gtk_entry_new();
	gtk_entry_set_placeholder_text(GTK_ENTRY(p->entry), "New profile name");
	gtk_widget_set_hexpand(p->entry, TRUE);
	g_signal_connect(p->entry, "activate", G_CALLBACK(on_save_new), p);
	savebtn = gtk_button_new_with_label("Save");
	gtk_widget_add_css_class(savebtn, "suggested-action");
	g_signal_connect(savebtn, "clicked", G_CALLBACK(on_save_new), p);
	gtk_box_append(GTK_BOX(add), p->entry);
	gtk_box_append(GTK_BOX(add), savebtn);
	gtk_box_append(GTK_BOX(content), add);

	p->status = gtk_label_new(NULL);
	gtk_label_set_xalign(GTK_LABEL(p->status), 0);
	gtk_label_set_wrap(GTK_LABEL(p->status), TRUE);
	gtk_label_set_max_width_chars(GTK_LABEL(p->status), 34);
	gtk_widget_add_css_class(p->status, "profile-status");
	gtk_widget_set_visible(p->status, FALSE);
	gtk_box_append(GTK_BOX(content), p->status);

	gtk_popover_set_child(GTK_POPOVER(p->popover), content);
	gtk_menu_button_set_popover(GTK_MENU_BUTTON(p->button), p->popover);
	g_signal_connect(p->popover, "show", G_CALLBACK(on_show), p);

	last = conf_state_get(c, "profile");
	p->current = last;
	gtk_label_set_text(GTK_LABEL(p->label), last ? last : "");
	gtk_widget_set_visible(p->label, last && *last);
	g_object_set_data_full(G_OBJECT(p->button), "profiles", p, profiles_free);
	return p->button;
}

/* another bar restored or saved a profile: show the same name */
void profiles_button_refresh(GtkWidget *button)
{
	Profiles *p = g_object_get_data(G_OBJECT(button), "profiles");
	char *last;

	if (!p) return;
	last = conf_state_get(p->conf, "profile");
	g_free(p->current);
	p->current = last;
	gtk_label_set_text(GTK_LABEL(p->label), last ? last : "");
	gtk_widget_set_visible(p->label, last && *last);
}
