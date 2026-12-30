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

typedef struct {
	Window win;
	gboolean mapped;
} Icon;

static Display *dpy;
static Window owner, box, toplevel;
static GtkWidget *holder; /* the empty widget in the right island */
static GArray *icons; /* Icon */
static Atom a_sel, a_opcode, a_orient, a_manager, a_xembed, a_info;
static int size = 18;
static gboolean active;
static guint shown = G_MAXUINT; /* icon count the bars last heard of */
static gulong xevent_id, layout_id;
static GdkFrameClock *fclock;

static int ignore_xerror(Display *d, XErrorEvent *e)
{
	(void)d;
	(void)e;
	return 0;
}

static guint visible_count(void);
static void place(void);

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
		XUnmapWindow(dpy, box);
		XFlush(dpy);
		return;
	}
	scale = gtk_widget_get_scale_factor(holder);
	XMoveResizeWindow(dpy, box, (int)r.origin.x * scale,
			  (int)(r.origin.y + (r.size.height - size) / 2) * scale,
			  MAX((int)r.size.width * scale, 1), size * scale);
	for (i = 0; i < (int)icons->len; i++) {
		Icon *ic = &g_array_index(icons, Icon, i);

		if (!ic->mapped) continue;
		XMoveResizeWindow(dpy, ic->win, x * scale, 0, size * scale, size * scale);
		XMapRaised(dpy, ic->win);
		x += size + GAP;
	}
	XMapRaised(dpy, box);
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

/* after GTK has allocated the widgets of this frame */
static void after_layout(GdkFrameClock *fc, gpointer p)
{
	(void)fc;
	(void)p;
	if (!place_id) place_id = g_idle_add(place_idle, NULL);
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
	int (*old)(Display *, XErrorEvent *);
	XWindowAttributes wa;
	Icon ic = { w, TRUE };

	if (find(w, NULL)) return;
	old = XSetErrorHandler(ignore_xerror);
	if (!XGetWindowAttributes(dpy, w, &wa)) {
		XSync(dpy, False);
		XSetErrorHandler(old);
		return;
	}
	XSelectInput(dpy, w, StructureNotifyMask | PropertyChangeMask);
	XAddToSaveSet(dpy, w); /* give it back to the root if pdwmbar dies */
	XReparentWindow(dpy, w, box, 0, 0);
	ic.mapped = (info_flags(w) & XEMBED_MAPPED) != 0;
	g_array_append_val(icons, ic);
	send_xembed(w, XEMBED_EMBEDDED_NOTIFY, 0, (long)box, 0);
	XSync(dpy, False);
	XSetErrorHandler(old);
	place();
}

static void undock(Window w)
{
	guint i;

	if (!find(w, &i)) return;
	g_array_remove_index(icons, i);
	place();
}

static gboolean on_xevent(GdkX11Display *d, gpointer xev, gpointer p)
{
	XEvent *e = xev;
	Icon *ic;
	(void)d;
	(void)p;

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
			if (info_flags(ic->win) & XEMBED_MAPPED) XMapRaised(dpy, ic->win);
			return TRUE;
		}
		break;
	case PropertyNotify:
		if ((ic = find(e->xproperty.window, NULL)) && e->xproperty.atom == a_info) {
			gboolean m = (info_flags(ic->win) & XEMBED_MAPPED) != 0;

			if (m != ic->mapped) {
				ic->mapped = m;
				if (!m) XUnmapWindow(dpy, ic->win);
				place();
			}
			return TRUE;
		}
		break;
	case ConfigureNotify:
		/* an icon resized itself: put it back */
		if (find(e->xconfigure.window, NULL) &&
		    (e->xconfigure.width != size || e->xconfigure.height != size)) {
			place();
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
	for (i = 0; i < icons->len; i++) {
		Window w = g_array_index(icons, Icon, i).win;

		XUnmapWindow(dpy, w);
		XReparentWindow(dpy, w, DefaultRootWindow(dpy), 0, 0);
		XRemoveFromSaveSet(dpy, w);
	}
	g_array_unref(icons);
	icons = NULL;
	g_signal_handler_disconnect(gdk_display_get_default(), xevent_id);
	g_signal_handler_disconnect(fclock, layout_id);
	g_clear_object(&fclock);
	if (owner) XDestroyWindow(dpy, owner);
	XDestroyWindow(dpy, box);
	XFlush(dpy);
	owner = box = None;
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
