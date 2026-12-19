#include <X11/Xlib.h>

#include <kanso/plugin/Formats.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>

static void
print_formats(void)
{
	int count = 0;
	const kanso_plugin_format_info* info = kanso_plugin_formats(&count);
	fprintf(stderr, "kanso plugin formats: %d\n", count);
	for (int i = 0; i < count; i++) {
		fprintf(stderr, "  %s editor=%d x11=%d %s\n",
			info[i].name, info[i].has_editor, info[i].editor_is_x11,
			info[i].attach);
	}
}

static void
paint_stripe(Display* display, Window window, GC gc)
{
	const unsigned width = 700;
	const unsigned height = 48;
	unsigned char* pixels = static_cast<unsigned char*>(
		malloc(width * height * 4));
	if (pixels == NULL)
		return;
	for (unsigned i = 0; i < width * height; i++) {
		pixels[i * 4 + 0] = 0x38;
		pixels[i * 4 + 1] = 0xa8;
		pixels[i * 4 + 2] = 0xe8;
		pixels[i * 4 + 3] = 255;
	}
	XImage* image = XCreateImage(display, DefaultVisual(display, 0), 24,
		ZPixmap, 0, reinterpret_cast<char*>(pixels), width, height, 32, 0);
	if (image == NULL) {
		free(pixels);
		return;
	}
	XPutImage(display, window, gc, image, 0, 0, 0, 88, width, height);
	XDestroyImage(image);
}

int
main()
{
	print_formats();

	Display* display = XOpenDisplay(NULL);
	if (display == NULL) {
		fprintf(stderr, "kanso x11: XOpenDisplay failed\n");
		return 1;
	}
	fprintf(stderr, "kanso x11: screen %dx%d depth %d\n",
		DisplayWidth(display, 0), DisplayHeight(display, 0),
		DefaultDepth(display, 0));

	Window session = XCreateSimpleWindow(display, RootWindow(display, 0),
		60, 60, 700, 400, 0, 0, 0);
	if (session == None) {
		fprintf(stderr, "kanso x11: session window failed\n");
		XCloseDisplay(display);
		return 1;
	}
	XStoreName(display, session, "Ardour session");
	Atom wm_delete = XInternAtom(display, "WM_DELETE_WINDOW", False);
	XSetWMProtocols(display, session, &wm_delete, 1);

	GC gc = XCreateGC(display, session, 0, NULL);
	XSetForeground(display, gc, 0x00142848);
	XFillRectangle(display, session, gc, 0, 0, 700, 400);
	paint_stripe(display, session, gc);
	XMapWindow(display, session);

	Window editor = kanso_plugin_editor_open(display, session,
		KANSO_PLUGIN_VST3, "Gain", 800, 80, 380, 260);
	kanso_plugin_attach attach;
	if (kanso_plugin_attach_for(display, editor, &attach)) {
		fprintf(stderr,
			"kanso plugin: VST3 attach window %lu platform %s "
			"(VST2 open opcode would be %d)\n",
			static_cast<unsigned long>(attach.window),
			attach.platform != NULL ? attach.platform : "-",
			KANSO_VST2_EFF_EDIT_OPEN);
	}

	Window ladspa = kanso_plugin_editor_open(display, session,
		KANSO_PLUGIN_LADSPA, "Amp", 0, 0, 200, 80);
	fprintf(stderr, "kanso plugin: LADSPA editor %s\n",
		ladspa == None ? "none" : "unexpected");

	XSetWindowAttributes attributes;
	memset(&attributes, 0, sizeof(attributes));
	attributes.override_redirect = True;
	Window menu = XCreateWindow(display, RootWindow(display, 0),
		80, 140, 220, 160, 0, CopyFromParent, InputOutput,
		DefaultVisual(display, 0), CWOverrideRedirect, &attributes);
	XStoreName(display, menu, "File");
	XSetForeground(display, gc, 0x00201818);
	XFillRectangle(display, menu, gc, 0, 0, 220, 160);
	XMapWindow(display, menu);

	fprintf(stderr,
		"kanso x11: three windows up session %lu editor %lu menu %lu. "
		"Close the session window to quit.\n",
		static_cast<unsigned long>(session),
		static_cast<unsigned long>(editor),
		static_cast<unsigned long>(menu));

	for (;;) {
		XEvent event;
		XNextEvent(display, &event);
		if (event.type == MotionNotify || event.type == Expose)
			continue;
		if (event.type == ClientMessage
			&& event.xclient.window == session
			&& event.xclient.data.l[0] == static_cast<long>(wm_delete)) {
			fprintf(stderr, "kanso x11: session close\n");
			break;
		}
		if (editor != None && event.type == ClientMessage
			&& event.xclient.window == editor) {
			fprintf(stderr, "kanso x11: editor close\n");
			kanso_plugin_editor_close(display, editor);
			editor = None;
		}
		if (menu != None && event.type == ClientMessage
			&& event.xclient.window == menu) {
			XDestroyWindow(display, menu);
			menu = None;
		}
	}

	XFreeGC(display, gc);
	XCloseDisplay(display);
	return 0;
}
