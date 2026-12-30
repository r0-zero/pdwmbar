/*
 * A tiny old-style (XEmbed) tray icon for tests: it docks with whoever owns
 * _NET_SYSTEM_TRAY_S0, docks again when a new tray announces itself
 * (MANAGER), paints itself red, and prints "click N" and "parent 0x..." lines.
 * With "fight" it resizes itself back to 30x30 whenever the tray resizes it,
 * the way some GTK 3 icons do, and prints "fight N" each time.
 */
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <stdio.h>
#include <string.h>

static Display *dpy;
static Window win;
static Atom sel, opcode, manager, info;

static void dock(void)
{
	Window owner = XGetSelectionOwner(dpy, sel);
	XEvent ev;

	if (!owner) return;
	memset(&ev, 0, sizeof ev);
	ev.xclient.type = ClientMessage;
	ev.xclient.window = owner;
	ev.xclient.message_type = opcode;
	ev.xclient.format = 32;
	ev.xclient.data.l[0] = CurrentTime;
	ev.xclient.data.l[1] = 0; /* SYSTEM_TRAY_REQUEST_DOCK */
	ev.xclient.data.l[2] = (long)win;
	XSendEvent(dpy, owner, False, NoEventMask, &ev);
	XFlush(dpy);
	printf("dock 0x%lx\n", (unsigned long)owner);
	fflush(stdout);
}

int main(int argc, char **argv)
{
	int fight = argc > 1 && !strcmp(argv[1], "fight"), fights = 0;
	long xinfo[2] = { 0, 1 }; /* version 0, XEMBED_MAPPED */
	XEvent ev;

	if (!(dpy = XOpenDisplay(NULL))) return 1;
	sel = XInternAtom(dpy, "_NET_SYSTEM_TRAY_S0", False);
	opcode = XInternAtom(dpy, "_NET_SYSTEM_TRAY_OPCODE", False);
	manager = XInternAtom(dpy, "MANAGER", False);
	info = XInternAtom(dpy, "_XEMBED_INFO", False);
	win = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 18, 18, 0, 0, 0xff3b3b);
	XStoreName(dpy, win, "xembed-test-icon");
	XChangeProperty(dpy, win, info, info, 32, PropModeReplace, (unsigned char *)xinfo, 2);
	XSelectInput(dpy, win, ButtonPressMask | StructureNotifyMask);
	XSelectInput(dpy, DefaultRootWindow(dpy), StructureNotifyMask);
	dock();
	for (;;) {
		XNextEvent(dpy, &ev);
		if (ev.type == ButtonPress) {
			printf("click %u\n", ev.xbutton.button);
		} else if (fight && ev.type == ConfigureNotify && ev.xconfigure.window == win &&
			   (ev.xconfigure.width != 30 || ev.xconfigure.height != 30)) {
			XResizeWindow(dpy, win, 30, 30);
			printf("fight %d\n", ++fights);
		} else if (ev.type == ReparentNotify && ev.xreparent.window == win) {
			printf("parent 0x%lx\n", (unsigned long)ev.xreparent.parent);
		} else if (ev.type == ClientMessage && ev.xclient.message_type == manager &&
			   (Atom)ev.xclient.data.l[1] == sel) {
			dock();
		}
		fflush(stdout);
	}
}
