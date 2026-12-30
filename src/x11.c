/*
 * x11 - the few things GTK4 does not do on X11: dock window type, struts,
 * placing a toplevel, and reading another window's _NET_WM_ICON.
 */
#include "pdwmbar.h"

#include <math.h>

#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/extensions/shape.h>
#include <gdk/x11/gdkx.h>

static Display *xdisplay(void)
{
	GdkDisplay *d = gdk_display_get_default();

	if (!GDK_IS_X11_DISPLAY(d)) return NULL;
	return gdk_x11_display_get_xdisplay(d);
}

static Window xwindow(GtkWindow *win)
{
	GdkSurface *s = gtk_native_get_surface(GTK_NATIVE(win));

	if (!s || !GDK_IS_X11_SURFACE(s)) return None;
	return gdk_x11_surface_get_xid(s);
}

/* Call after gtk_widget_realize and before the window is shown: pdwm decides
 * at map time whether a window is a dock. */
void x11_make_dock(GtkWindow *win, int x, int y, int w, int h, int strut_top,
		   int strut_x0, int strut_x1)
{
	Display *dpy = xdisplay();
	Window xw = xwindow(win);
	Atom type, dock, state, st[2], strut, partial;
	long s4[4] = { 0, 0, strut_top, 0 };
	long s12[12] = { 0 };

	if (!dpy || !xw) return;
	type = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE", False);
	dock = XInternAtom(dpy, "_NET_WM_WINDOW_TYPE_DOCK", False);
	state = XInternAtom(dpy, "_NET_WM_STATE", False);
	st[0] = XInternAtom(dpy, "_NET_WM_STATE_STICKY", False);
	st[1] = XInternAtom(dpy, "_NET_WM_STATE_ABOVE", False);
	strut = XInternAtom(dpy, "_NET_WM_STRUT", False);
	partial = XInternAtom(dpy, "_NET_WM_STRUT_PARTIAL", False);

	XChangeProperty(dpy, xw, type, XA_ATOM, 32, PropModeReplace, (unsigned char *)&dock, 1);
	XChangeProperty(dpy, xw, state, XA_ATOM, 32, PropModeReplace, (unsigned char *)st, 2);
	s12[2] = strut_top;
	s12[8] = strut_x0;
	s12[9] = strut_x1;
	XChangeProperty(dpy, xw, partial, XA_CARDINAL, 32, PropModeReplace,
			(unsigned char *)s12, 12);
	XChangeProperty(dpy, xw, strut, XA_CARDINAL, 32, PropModeReplace, (unsigned char *)s4, 4);
	XMoveResizeWindow(dpy, xw, x, y, w, h);
	XFlush(dpy);
}

void x11_move(GtkWindow *win, int x, int y, int w, int h)
{
	Display *dpy = xdisplay();
	Window xw = xwindow(win);

	if (!dpy || !xw) return;
	XMoveResizeWindow(dpy, xw, x, y, w, h);
	XFlush(dpy);
}

static int ignore_xerror(Display *d, XErrorEvent *e)
{
	(void)d;
	(void)e;
	return 0;
}

/* the _NET_WM_ICON entry closest to size (bigger preferred), as a texture */
GdkPaintable *x11_window_icon(gulong window, int size)
{
	Display *dpy = xdisplay();
	Atom prop, type;
	int fmt;
	unsigned long n = 0, after, i, best = 0, bw = 0, bh = 0;
	unsigned long *p = NULL;
	long bestscore = G_MAXLONG;
	int (*old)(Display *, XErrorEvent *);
	GdkTexture *tex = NULL;

	if (!dpy || !window) return NULL;
	prop = XInternAtom(dpy, "_NET_WM_ICON", False);
	old = XSetErrorHandler(ignore_xerror);
	if (XGetWindowProperty(dpy, (Window)window, prop, 0, 1 << 20, False, XA_CARDINAL, &type,
			       &fmt, &n, &after, (unsigned char **)&p) != Success ||
	    !p || fmt != 32 || n < 3) {
		XSync(dpy, False);
		XSetErrorHandler(old);
		if (p) XFree(p);
		return NULL;
	}
	XSync(dpy, False);
	XSetErrorHandler(old);

	/* entries: width, height, width*height pixels; Xlib hands out longs */
	for (i = 0; i + 2 < n;) {
		unsigned long w = p[i], h = p[i + 1];
		long score;

		if (!w || !h || w > 1024 || h > 1024 || i + 2 + w * h > n) break;
		score = (long)w >= size ? (long)w - size : (size - (long)w) * 4;
		if (score < bestscore) {
			bestscore = score;
			best = i;
			bw = w;
			bh = h;
		}
		i += 2 + w * h;
	}
	if (bw && bh) {
		guint32 *px = g_new(guint32, bw * bh);
		GBytes *bytes;

		for (i = 0; i < bw * bh; i++) px[i] = (guint32)p[best + 2 + i];
		/* ARGB in a native-endian 32 bit word is B,G,R,A in memory on
		 * little-endian machines */
		bytes = g_bytes_new_take(px, bw * bh * 4);
		tex = gdk_memory_texture_new((int)bw, (int)bh,
#if G_BYTE_ORDER == G_LITTLE_ENDIAN
					     GDK_MEMORY_B8G8R8A8,
#else
					     GDK_MEMORY_A8R8G8B8,
#endif
					     bytes, bw * 4);
		g_bytes_unref(bytes);
	}
	XFree(p);
	return tex ? GDK_PAINTABLE(tex) : NULL;
}

gboolean x11_has_compositor(void)
{
	Display *dpy = xdisplay();
	char name[32];
	Atom a;

	if (!dpy) return FALSE;
	g_snprintf(name, sizeof name, "_NET_WM_CM_S%d", DefaultScreen(dpy));
	a = XInternAtom(dpy, name, False);
	return XGetSelectionOwner(dpy, a) != None;
}

/* PDWMBAR_DEBUG=1: say what decides whether the background can be see-through */
void x11_debug_window(GtkWindow *win, gboolean solid)
{
	Display *dpy = xdisplay();
	XWindowAttributes wa;
	GskRenderer *r;
	char name[32];
	Window w, cm = None;

	if (!g_getenv("PDWMBAR_DEBUG") || !dpy) return;
	w = xwindow(win);
	g_snprintf(name, sizeof name, "_NET_WM_CM_S%d", DefaultScreen(dpy));
	cm = XGetSelectionOwner(dpy, XInternAtom(dpy, name, False));
	r = gtk_native_get_renderer(GTK_NATIVE(win));
	if (w != None && XGetWindowAttributes(dpy, w, &wa))
		g_printerr("pdwmbar: window 0x%lx depth %d visual 0x%lx, compositor %s (0x%lx), "
			   "solid %s, renderer %s, gtk %u.%u.%u\n",
			   w, wa.depth, XVisualIDFromVisual(wa.visual), cm ? "yes" : "no", cm,
			   solid ? "on" : "off", r ? G_OBJECT_TYPE_NAME(r) : "none",
			   gtk_get_major_version(), gtk_get_minor_version(), gtk_get_micro_version());
}

void x11_shape(GtkWindow *win, const GdkRectangle *r, int n, int radius)
{
	Display *dpy = xdisplay();
	Window w = xwindow(win);
	XWindowAttributes wa;
	Pixmap mask;
	GC gc;
	int i, ev, er;

	if (!dpy || w == None || !XShapeQueryExtension(dpy, &ev, &er)) return;
	if (n <= 0) {
		XShapeCombineMask(dpy, w, ShapeBounding, 0, 0, None, ShapeSet);
		return;
	}
	if (!XGetWindowAttributes(dpy, w, &wa) || wa.width <= 0 || wa.height <= 0) return;
	mask = XCreatePixmap(dpy, w, wa.width, wa.height, 1);
	gc = XCreateGC(dpy, mask, 0, NULL);
	XSetForeground(dpy, gc, 0);
	XFillRectangle(dpy, mask, gc, 0, 0, wa.width, wa.height);
	XSetForeground(dpy, gc, 1);
	for (i = 0; i < n; i++) {
		int x = r[i].x, y = r[i].y, rw = r[i].width, rh = r[i].height;
		double rad = MIN(radius, MIN(rw, rh) / 2);
		int j;

		if (rw <= 0 || rh <= 0) continue;
		/* one row at a time: a pixel is kept when its centre is inside the
		 * rounded rectangle, the same edge GTK's antialiasing is centred on */
		for (j = 0; j < rh; j++) {
			double yc = j + 0.5, dy = 0;
			int inset = 0;

			if (yc < rad) dy = rad - yc;
			else if (yc > rh - rad) dy = yc - (rh - rad);
			if (dy > 0) inset = (int)ceil(rad - sqrt(rad * rad - dy * dy) - 0.5);
			if (rw - 2 * inset > 0)
				XFillRectangle(dpy, mask, gc, x + inset, y + j, rw - 2 * inset, 1);
		}
	}
	XShapeCombineMask(dpy, w, ShapeBounding, 0, 0, mask, ShapeSet);
	XFreeGC(dpy, gc);
	XFreePixmap(dpy, mask);
}
