/*
 * pdwmbar - a GTK4 bar for pdwm, in three parts like pdwm's own bar:
 *
 *   left:   logo, tags, layout, workspace profiles, settings
 *   center: icon and title of the monitor's focused window
 *   right:  tray (StatusNotifierItem) and the dwmblocks status blocks
 *
 * One dock window per monitor. pdwm sees _NET_WM_WINDOW_TYPE_DOCK, reserves
 * the strut and hides its built-in bar; everything comes from pdwm's IPC
 * socket ("monitor", "focus", "title", ... events).
 */
#pragma once

#include <gtk/gtk.h>
#include <json-glib/json-glib.h>

#define PDWMBAR_MAXTAGS 31

/* ---- settings: ~/.config/phyos/pdwmbar/pdwmbar.conf ---- */
typedef struct {
	int height; /* height of the islands */
	int margin_x; /* gap at the monitor's left and right edge */
	int margin_top; /* gap above the islands */
	int margin_bottom; /* gap below them, before the windows */
	int title_chars; /* longest title before it is cut */
	gboolean show_title;
	gboolean show_tray;
	gboolean show_profiles;
	gboolean show_empty_tags; /* also tags with no window, like a pager */
	char *icon_dir; /* pdwm's png icons: 0.png logo, 1.png settings */
	char *settings_command;
	char *settings_icon; /* gear, sliders, hex, or png (pdwm's 1.png) */
	char *logo_command; /* empty: the logo does nothing */
	char *blocks_path; /* dwmblocks.cfg */
	gboolean audio_watch; /* refresh audio blocks when the volume changes */
	char *css_path; /* user style sheet, loaded after the built-in one */
	char *config_dir; /* ~/.config/phyos/pdwmbar */
} Conf;

void conf_load(Conf *c);
void conf_free(Conf *c);
char *conf_state_get(const Conf *c, const char *key); /* state.ini, g_free'd */
void conf_state_set(const Conf *c, const char *key, const char *value);

/* ---- pdwm state, kept up to date from the IPC socket ---- */
typedef struct {
	int num, x, y, w, h;
	guint tags, occupied, urgent;
	gboolean selected, showbar;
	gulong focused;
	char layout[32];
} MonState;

typedef struct {
	gulong window;
	char *title;
	char *klass;
	int monitor;
} ClientState;

typedef struct {
	gboolean connected;
	int ntags;
	char *tagnames[PDWMBAR_MAXTAGS];
	GPtrArray *layouts; /* char * */
	GArray *mons; /* MonState */
	GHashTable *clients; /* gulong window -> ClientState * */
} PdwmState;

typedef void (*IpcReply)(JsonObject *reply, gpointer data); /* reply NULL on error */

void ipc_start(void);
void ipc_request(IpcReply cb, gpointer data, const char *fmt, ...) G_GNUC_PRINTF(3, 4);
/* fire and forget */
#define ipc_send(...) ipc_request(NULL, NULL, __VA_ARGS__)
PdwmState *ipc_state(void);
const MonState *ipc_monitor(int num);
const ClientState *ipc_client(gulong window);

/* ---- status blocks ---- */
typedef struct Block Block;
void blocks_start(const Conf *c);
/* blocks call this when their text or style changed; main updates every bar */
guint blocks_count(void);
const char *blocks_text(guint i);
const char *blocks_name(guint i);
gboolean blocks_critical(guint i);
void blocks_click(guint i, int button);

/* ---- volume changes (pactl subscribe) ---- */
typedef void (*AudioChanged)(void);
void audio_watch_start(AudioChanged cb); /* cb when default sink, volume or mute change */

/* ---- tray ---- */
typedef struct TrayItem TrayItem;
void tray_start(void);
guint tray_count(void);
TrayItem *tray_item(guint i);
const char *tray_item_id(TrayItem *it); /* stable while the item lives */
GdkPaintable *tray_item_icon(TrayItem *it, int size); /* new ref or NULL */
const char *tray_item_tooltip(TrayItem *it);
void tray_item_click(TrayItem *it, GtkWidget *anchor, int button, double x, double y);
void tray_item_scroll(TrayItem *it, int delta, gboolean horizontal);

/* ---- old X tray (XEmbed), hosted by the first bar ---- */
void xembed_start(GtkWidget *holder, GtkWindow *win, int icon_size);
void xembed_stop(void);
guint xembed_count(void);
void xembed_debug(void);

/* ---- profiles (pdwm-layout) ---- */
GtkWidget *profiles_button_new(const Conf *c);
void profiles_button_refresh(GtkWidget *button);

/* ---- X11 helpers ---- */
void x11_make_dock(GtkWindow *win, int x, int y, int w, int h, int strut_top,
		   int strut_x0, int strut_x1);
void x11_move(GtkWindow *win, int x, int y, int w, int h);
GdkPaintable *x11_window_icon(gulong window, int size); /* new ref or NULL */
gboolean x11_has_compositor(void); /* someone owns _NET_WM_CM_Sn */
void x11_debug_window(GtkWindow *win, gboolean solid);
/* cut the window to these rectangles (rounded by radius); n == 0 removes the cut */
void x11_shape(GtkWindow *win, const GdkRectangle *r, int n, int radius);

/* ---- bars ---- */
typedef struct Bar Bar;
Bar *bar_new(GtkApplication *app, const Conf *c, int x, int y, int w, int h);
void bar_free(Bar *b);
void bar_geometry(const Bar *b, int *x, int *y, int *w, int *h);
void bar_set_monitor(Bar *b, int num); /* -1: no pdwm monitor matched */
void bar_update_pdwm(Bar *b); /* tags, layout, title */
void bar_update_blocks(Bar *b); /* rebuild the block widgets */
void bar_update_block(Bar *b, guint i); /* one block's text */
void bar_update_tray(Bar *b);
void bar_update_profiles(Bar *b);
GtkWidget *bar_xtray_holder(Bar *b);
GtkWindow *bar_window(Bar *b);
gboolean bar_snapshot_png(Bar *b, const char *path);

/* ---- main ---- */
void pdwmbar_pdwm_changed(void); /* any pdwm state */
void pdwmbar_blocks_changed(gboolean layout); /* layout: the block list itself */
void pdwmbar_block_changed(guint i);
void pdwmbar_tray_changed(void);
void pdwmbar_profiles_changed(void);
void pdwmbar_spawn(const char *command); /* sh -c, detached */
