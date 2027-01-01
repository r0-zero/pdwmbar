/*
 * xembed - the old X tray (freedesktop system tray, XEmbed): nm-applet,
 * pasystray, blueman and anything else that uses GtkStatusIcon.
 *
 * GTK4 cannot embed X windows, so this is done with Xlib: pdwmbar owns
 * _NET_SYSTEM_TRAY_S0, and the icons are reparented into a plain X window
 * that sits over an empty widget in the right island. The widget keeps the
 * room for the icons; the X window follows it after every layout.
 *
 * Only the first bar hosts these icons (there is one tray selection per
 * screen). pdwm hands the selection over while pdwmbar runs and takes it
 * back when pdwmbar goes away.
 */
#include "pdwmbar.h"

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <gdk/x11/gdkx.h>

#define OPCODE_REQUEST_DOCK 0
#define XEMBED_EMBEDDED_NOTIFY 0
#define XEMBED_MAPPED (1 << 0)
#define GAP 6
#define PAD 5 /* room at both ends of the icon row */

/* an icon that undoes our size or mapping this often within FIGHT_SECS is
 * left alone: answering every change would flood the X server */
#define FIGHT_MAX 8
#define FIGHT_SECS 2

typedef struct {
	Window win;
	gboolean mapped;
	int x, w; /* last placed, in device pixels; w 0: not placed */
	gboolean shown; /* we mapped it */
	int fights;
	gint64 fight_start;
	gboolean given_up;
} Icon;

static Display *dpy;
static Window owner, box, toplevel;
static GtkWidget *holder; /* the empty widget in the right island */
static GArray *icons; /* Icon */
static Atom a_sel, a_opcode, a_orient, a_manager, a_xembed, a_info;
static int size = 18;
static gboolean active;
static guint shown = G_MAXUINT; /* icon count the bars last heard of */
static int box_geom[4] = { -1, -1, -1, -1 };
static gboolean box_mapped;
static gulong xevent_id, layout_id;
static GdkFrameClock *fclock;

/* an icon's window can be gone before its events are read here, and GTK exits
 * on an X error nobody expects: every call on an icon runs between these */
static void trap_push(void)
{
	gdk_x11_display_error_trap_push(gdk_display_get_default());
}

static void trap_pop(void)
{
	gdk_x11_display_error_trap_pop_ignored(gdk_display_get_default());
}

static guint visible_count(void)
{
	guint i, n = 0;

	for (i = 0; icons && i < icons->len; i++) n += g_array_index(icons, Icon, i).mapped;
	return n;
}

static Icon *find(Window w, guint *idx)
{
	guint i;

	for (i = 0; icons && i < icons->len; i++)
		if (g_array_index(icons, Icon, i).win == w) {
			if (idx) *idx = i;
			return &g_array_index(icons, Icon, i);
		}
	return NULL;
}

/* lay the icons out in the box, and the box over the holder widget */
static void place(void)
{
	graphene_rect_t r;
	int scale, x = PAD, i, n;

	if (!holder || !box) return;
	n = active ? (int)visible_count() : 0;
	gtk_widget_set_size_request(holder, n ? n * size + (n - 1) * GAP + 2 * PAD : 0, size);
	gtk_widget_set_visible(holder, n > 0);
	if ((guint)n != shown) {
		shown = (guint)n;
		pdwmbar_tray_changed(); /* the tray island shows or hides */
	}
	if (!n || !gtk_widget_get_mapped(holder) ||
	    !gtk_widget_compute_bounds(holder, GTK_WIDGET(gtk_widget_get_root(holder)), &r)) {
		if (box_mapped) {
			box_mapped = FALSE;
			XUnmapWindow(dpy, box);
			XFlush(dpy);
		}
		return;
	}
	scale = gtk_widget_get_scale_factor(holder);
	trap_push();
	{
		int g[4] = { (int)r.origin.x * scale, (int)(r.origin.y + (r.size.height - size) / 2) * scale,
			     MAX((int)r.size.width * scale, 1), size * scale };

		/* only ask the X server for what changed */
		if (memcmp(g, box_geom, sizeof g)) {
			memcpy(box_geom, g, sizeof g);
			XMoveResizeWindow(dpy, box, g[0], g[1], g[2], g[3]);
		}
	}
	for (i = 0; i < (int)icons->len; i++) {
		Icon *ic = &g_array_index(icons, Icon, i);

		if (!ic->mapped) continue;
		if (ic->given_up) {
			/* it keeps its own size; only keep it in its slot */
			if (ic->x != x * scale) {
				ic->x = x * scale;
				XMoveWindow(dpy, ic->win, ic->x, 0);
			}
		} else if (ic->x != x * scale || ic->w != size * scale) {
			ic->x = x * scale;
			ic->w = size * scale;
			XMoveResizeWindow(dpy, ic->win, ic->x, 0, ic->w, ic->w);
		}
		if (!ic->shown) {
			ic->shown = TRUE;
			XMapRaised(dpy, ic->win);
		}
		x += size + GAP;
	}
	if (!box_mapped) {
		box_mapped = TRUE;
		XMapRaised(dpy, box);
	}
	trap_pop();
	XFlush(dpy);
}

static guint place_id;

static gboolean place_idle(gpointer p)
{
	(void)p;
	place_id = 0;
	place();
	return G_SOURCE_REMOVE;
}

static void queue_place(void)
{
	if (!place_id) place_id = g_idle_add(place_idle, NULL);
}

/* TRUE when we may correct this icon once more */
static gboolean may_fight(Icon *ic)
{
	gint64 now = g_get_monotonic_time();

	if (ic->given_up) return FALSE;
	if (now - ic->fight_start > FIGHT_SECS * G_USEC_PER_SEC) {
		ic->fight_start = now;
		ic->fights = 0;
	}
	if (++ic->fights > FIGHT_MAX) {
		ic->given_up = TRUE;
		g_message("pdwmbar: tray icon 0x%lx keeps changing itself; leaving it alone", ic->win);
		return FALSE;
	}
	return TRUE;
}

/* after GTK has allocated the widgets of this frame */
static void after_layout(GdkFrameClock *fc, gpointer p)
{
	(void)fc;
	(void)p;
	queue_place();
}

static long info_flags(Window w)
{
	Atom type;
	int fmt;
	unsigned long n, after;
	unsigned long *p = NULL;
	long flags = XEMBED_MAPPED; /* no _XEMBED_INFO: show it */

	if (XGetWindowProperty(dpy, w, a_info, 0, 2, False, a_info, &type, &fmt, &n, &after,
			       (unsigned char **)&p) == Success &&
	    p && n >= 2)
		flags = (long)p[1];
	if (p) XFree(p);
	return flags;
}

static void send_xembed(Window w, long msg, long detail, long d1, long d2)
{
	XEvent ev = { 0 };

	ev.xclient.type = ClientMessage;
	ev.xclient.window = w;
	ev.xclient.message_type = a_xembed;
	ev.xclient.format = 32;
	ev.xclient.data.l[0] = CurrentTime;
	ev.xclient.data.l[1] = msg;
	ev.xclient.data.l[2] = detail;
	ev.xclient.data.l[3] = d1;
	ev.xclient.data.l[4] = d2;
	XSendEvent(dpy, w, False, NoEventMask, &ev);
}

static void dock(Window w)
{
	XWindowAttributes wa;
	Icon ic = { .win = w, .mapped = TRUE };

	if (find(w, NULL)) return;
	if (!XGetWindowAttributes(dpy, w, &wa)) return;
	XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask);
	XAddToSaveSet(dpy, w); /* give it back to the root if pdwmbar dies */
	XReparentWindow(dpy, w, box, 0, 0);
	ic.mapped = (info_flags(w) & XEMBED_MAPPED) != 0;
	g_array_append_val(icons, ic);
	send_xembed(w, XEMBED_EMBEDDED_NOTIFY, 0, (long)box, 0);
	place();
}

static void undock(Window w)
{
	guint i;

	if (!find(w, &i)) return;
	g_array_remove_index(icons, i);
	place();
}

static gboolean handle_xevent(XEvent *e)
{
	Icon *ic;

	switch (e->type) {
	case ClientMessage:
		if (e->xclient.window == owner && e->xclient.message_type == a_opcode &&
		    e->xclient.data.l[1] == OPCODE_REQUEST_DOCK) {
			dock((Window)e->xclient.data.l[2]);
			return TRUE;
		}
		break;
	case DestroyNotify:
		if (find(e->xdestroywindow.window, NULL)) {
			undock(e->xdestroywindow.window);
			return TRUE;
		}
		break;
	case ReparentNotify:
		/* taken away by someone else (pdwm after a restart) */
		if (find(e->xreparent.window, NULL) && e->xreparent.parent != box) {
			undock(e->xreparent.window);
			return TRUE;
		}
		break;
	case UnmapNotify:
		if ((ic = find(e->xunmap.window, NULL)) && ic->mapped) {
			/* icons unmap themselves now and then; XEMBED_MAPPED decides */
			ic->shown = FALSE;
			if ((info_flags(ic->win) & XEMBED_MAPPED) && may_fight(ic)) queue_place();
			return TRUE;
		}
		break;
	case PropertyNotify:
		if ((ic = find(e->xproperty.window, NULL)) && e->xproperty.atom == a_info) {
			gboolean m = (info_flags(ic->win) & XEMBED_MAPPED) != 0;

			if (m != ic->mapped) {
				ic->mapped = m;
				ic->shown = FALSE;
				ic->w = 0;
				if (!m) XUnmapWindow(dpy, ic->win);
				queue_place();
			}
			return TRUE;
		}
		break;
	case ConfigureNotify:
		/* an icon moved or resized itself: put it back, unless it keeps
		 * doing so */
		if ((ic = find(e->xconfigure.window, NULL))) {
			if ((e->xconfigure.x != ic->x || e->xconfigure.width != ic->w ||
			     e->xconfigure.height != ic->w) && ic->w && may_fight(ic)) {
				ic->w = 0; /* placed again on the next run */
				queue_place();
			}
			return TRUE;
		}
		break;
	case SelectionClear:
		if (e->xselectionclear.window == owner && e->xselectionclear.selection == a_sel) {
			/* another tray took over; it gets the icons */
			active = FALSE;
			g_array_set_size(icons, 0);
			place();
			return TRUE;
		}
		break;
	}
	return FALSE;
}

static gboolean on_xevent(GdkX11Display *d, gpointer xev, gpointer p)
{
	gboolean done;
	(void)d;
	(void)p;

	trap_push();
	done = handle_xevent(xev);
	trap_pop();
	return done;
}

static void acquire(void)
{
	XEvent ev = { 0 };
	Window root = DefaultRootWindow(dpy);
	long horz = 0; /* _NET_SYSTEM_TRAY_ORIENTATION_HORZ */
	unsigned long vis;

	owner = XCreateSimpleWindow(dpy, root, -1, -1, 1, 1, 0, 0, 0);
	XSelectInput(dpy, owner, StructureNotifyMask);
	XChangeProperty(dpy, owner, a_orient, XA_CARDINAL, 32, PropModeReplace,
			(unsigned char *)&horz, 1);
	vis = XVisualIDFromVisual(DefaultVisual(dpy, DefaultScreen(dpy)));
	XChangeProperty(dpy, owner, XInternAtom(dpy, "_NET_SYSTEM_TRAY_VISUAL", False), XA_VISUALID,
			32, PropModeReplace, (unsigned char *)&vis, 1);
	XSetSelectionOwner(dpy, a_sel, owner, CurrentTime);
	if (XGetSelectionOwner(dpy, a_sel) != owner) {
		g_message("pdwmbar: could not take the X tray selection");
		return;
	}
	ev.xclient.type = ClientMessage;
	ev.xclient.window = root;
	ev.xclient.message_type = a_manager;
	ev.xclient.format = 32;
	ev.xclient.data.l[0] = CurrentTime;
	ev.xclient.data.l[1] = (long)a_sel;
	ev.xclient.data.l[2] = (long)owner;
	XSendEvent(dpy, root, False, StructureNotifyMask, &ev);
	XFlush(dpy);
	active = TRUE;
}

static unsigned long box_pixel(void)
{
	/* the island colour, in the default visual */
	return 0x0b0e13;
}

/* holder: the widget whose place the icons take; win: its toplevel, mapped */
void xembed_start(GtkWidget *holder_widget, GtkWindow *win, int icon_size)
{
	GdkDisplay *d = gdk_display_get_default();
	GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(win));
	XSetWindowAttributes wa;

	if (box || !GDK_IS_X11_DISPLAY(d) || !s) return;
	dpy = gdk_x11_display_get_xdisplay(d);
	toplevel = gdk_x11_surface_get_xid(s);
	holder = holder_widget;
	size = icon_size;
	icons = g_array_new(FALSE, TRUE, sizeof(Icon));
	a_sel = XInternAtom(dpy, "_NET_SYSTEM_TRAY_S0", False);
	a_opcode = XInternAtom(dpy, "_NET_SYSTEM_TRAY_OPCODE", False);
	a_orient = XInternAtom(dpy, "_NET_SYSTEM_TRAY_ORIENTATION", False);
	a_manager = XInternAtom(dpy, "MANAGER", False);
	a_xembed = XInternAtom(dpy, "_XEMBED", False);
	a_info = XInternAtom(dpy, "_XEMBED_INFO", False);

	/* the icons' box uses the screen's default visual, not the bar's 32 bit
	 * one: GTK 3 tray icons (nm-applet and the like) paint a ParentRelative
	 * background, which only works on a parent of their own depth, and they
	 * take that visual from _NET_SYSTEM_TRAY_VISUAL */
	wa.background_pixel = box_pixel();
	wa.border_pixel = 0;
	wa.colormap = DefaultColormap(dpy, DefaultScreen(dpy));
	wa.event_mask = SubstructureNotifyMask;
	box = XCreateWindow(dpy, toplevel, 0, 0, 1, 1, 0, DefaultDepth(dpy, DefaultScreen(dpy)),
			    InputOutput, DefaultVisual(dpy, DefaultScreen(dpy)),
			    CWBackPixel | CWBorderPixel | CWColormap | CWEventMask, &wa);
	xevent_id = g_signal_connect(d, "xevent", G_CALLBACK(on_xevent), NULL);
	fclock = g_object_ref(gdk_surface_get_frame_clock(s));
	layout_id = g_signal_connect(fclock, "layout", G_CALLBACK(after_layout), NULL);
	shown = G_MAXUINT;
	acquire();
	place();
}

/* before the bar that holds the icons goes away (monitors changed): hand the
 * icons to the root window, so destroying the bar does not destroy them,
 * and give up the selection; xembed_start on the new bar takes them back */
void xembed_stop(void)
{
	guint i;

	if (!box) return;
	trap_push();
	for (i = 0; i < icons->len; i++) {
		Window w = g_array_index(icons, Icon, i).win;

		XUnmapWindow(dpy, w);
		XReparentWindow(dpy, w, DefaultRootWindow(dpy), 0, 0);
		XRemoveFromSaveSet(dpy, w);
	}
	trap_pop();
	g_array_unref(icons);
	icons = NULL;
	g_signal_handler_disconnect(gdk_display_get_default(), xevent_id);
	g_signal_handler_disconnect(fclock, layout_id);
	g_clear_object(&fclock);
	if (owner) XDestroyWindow(dpy, owner);
	XDestroyWindow(dpy, box);
	XFlush(dpy);
	owner = box = None;
	box_mapped = FALSE;
	box_geom[0] = box_geom[1] = box_geom[2] = box_geom[3] = -1;
	holder = NULL;
	active = FALSE;
}

guint xembed_count(void)
{
	return active ? visible_count() : 0;
}

/* PDWMBAR_DEBUG=1: who holds the X tray and how many icons we have */
void xembed_debug(void)
{
	Window o;
	XClassHint ch = { 0 };
	char *name = NULL;

	if (!g_getenv("PDWMBAR_DEBUG") || !dpy) return;
	o = XGetSelectionOwner(dpy, a_sel);
	if (o && o != owner) {
		Window root, parent, *kids = NULL;
		unsigned int n;
		/* the owner is often a child of the program's own window */
		if (!XGetClassHint(dpy, o, &ch) && XQueryTree(dpy, o, &root, &parent, &kids, &n) &&
		    parent != root)
			XGetClassHint(dpy, parent, &ch);
		if (kids) XFree(kids);
		name = ch.res_name;
	}
	g_printerr("pdwmbar: X tray owner 0x%lx (%s), %u old type icons (%u shown), %u new type icons\n",
		   o, !o ? "nobody" : o == owner ? "pdwmbar" : name ? name : "someone else",
		   icons ? icons->len : 0, visible_count(), tray_count());
	if (ch.res_name) XFree(ch.res_name);
	if (ch.res_class) XFree(ch.res_class);
}
