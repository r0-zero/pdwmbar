/*
 * conf - pdwmbar settings in ~/.config/phyos/pdwmbar/pdwmbar.conf (GKeyFile,
 * group [bar]) and a small state.ini next to it (last profile used).
 */
#include "pdwmbar.h"

#include "blockcfg.h"

static int get_int(GKeyFile *kf, const char *key, int def, int lo, int hi)
{
	GError *err = NULL;
	int v = g_key_file_get_integer(kf, "bar", key, &err);

	if (err) {
		g_error_free(err);
		return def;
	}
	return CLAMP(v, lo, hi);
}

static gboolean get_bool(GKeyFile *kf, const char *key, gboolean def)
{
	GError *err = NULL;
	gboolean v = g_key_file_get_boolean(kf, "bar", key, &err);

	if (err) {
		g_error_free(err);
		return def;
	}
	return v;
}

static char *get_str(GKeyFile *kf, const char *key, const char *def)
{
	char *v = g_key_file_get_string(kf, "bar", key, NULL);

	if (!v) return g_strdup(def);
	g_strstrip(v);
	if (v[0] == '~' && (v[1] == '/' || !v[1])) {
		char *e = g_build_filename(g_get_home_dir(), v + 1, NULL);

		g_free(v);
		v = e;
	}
	return v;
}

static char *default_settings_command(void)
{
	char *p;

	if ((p = g_find_program_in_path("physettings-gtk"))) {
		g_free(p);
		return g_strdup("physettings-gtk");
	}
	return g_strdup("physettings");
}

void conf_load(Conf *c)
{
	GKeyFile *kf = g_key_file_new();
	char *path, *blocks, *settings;

	c->config_dir = g_build_filename(g_get_user_config_dir(), "phyos", "pdwmbar", NULL);
	path = g_build_filename(c->config_dir, "pdwmbar.conf", NULL);
	g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL);

	c->height = get_int(kf, "height", 36, 16, 200);
	c->margin_x = get_int(kf, "margin-x", 12, 0, 400);
	c->margin_top = get_int(kf, "margin-top", 8, 0, 200);
	c->margin_bottom = get_int(kf, "margin-bottom", 0, 0, 200);
	c->title_chars = get_int(kf, "title-chars", 60, 8, 400);
	c->show_title = get_bool(kf, "title", TRUE);
	c->show_tray = get_bool(kf, "tray", TRUE);
	c->show_profiles = get_bool(kf, "profiles", TRUE);
	c->show_empty_tags = get_bool(kf, "empty-tags", FALSE);
	c->audio_watch = get_bool(kf, "audio-watch", TRUE);
	c->icon_dir = get_str(kf, "icon-dir", "/usr/share/phyos/dwm/icons");
	settings = default_settings_command();
	c->settings_command = get_str(kf, "settings-command", settings);
	g_free(settings);
	c->logo_command = get_str(kf, "logo-command", "");
	c->settings_icon = get_str(kf, "settings-icon", "sliders");
	blocks = blockcfg_default_path();
	c->blocks_path = get_str(kf, "blocks", blocks ? blocks : "");
	free(blocks);
	{
		char *css = g_build_filename(c->config_dir, "style.css", NULL);

		c->css_path = get_str(kf, "style", css);
		g_free(css);
	}
	g_free(path);
	g_key_file_unref(kf);
}

void conf_free(Conf *c)
{
	g_free(c->icon_dir);
	g_free(c->settings_command);
	g_free(c->logo_command);
	g_free(c->settings_icon);
	g_free(c->blocks_path);
	g_free(c->css_path);
	g_free(c->config_dir);
	memset(c, 0, sizeof *c);
}

char *conf_state_get(const Conf *c, const char *key)
{
	GKeyFile *kf = g_key_file_new();
	char *path = g_build_filename(c->config_dir, "state.ini", NULL), *v = NULL;

	if (g_key_file_load_from_file(kf, path, G_KEY_FILE_NONE, NULL))
		v = g_key_file_get_string(kf, "state", key, NULL);
	g_free(path);
	g_key_file_unref(kf);
	return v;
}

void conf_state_set(const Conf *c, const char *key, const char *value)
{
	GKeyFile *kf = g_key_file_new();
	char *path = g_build_filename(c->config_dir, "state.ini", NULL);
	GError *err = NULL;

	g_key_file_load_from_file(kf, path, G_KEY_FILE_KEEP_COMMENTS, NULL);
	g_key_file_set_string(kf, "state", key, value);
	g_mkdir_with_parents(c->config_dir, 0755);
	if (!g_key_file_save_to_file(kf, path, &err)) {
		g_warning("pdwmbar: %s: %s", path, err->message);
		g_error_free(err);
	}
	g_free(path);
	g_key_file_unref(kf);
}
