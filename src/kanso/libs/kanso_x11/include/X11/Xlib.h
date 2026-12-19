#ifndef KANSO_X11_XLIB_H
#define KANSO_X11_XLIB_H

#include <X11/X.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef unsigned long XID;
typedef XID Window;
typedef XID Drawable;
typedef XID Pixmap;
typedef XID Font;
typedef XID Colormap;
typedef XID Cursor;
typedef XID Atom;
typedef unsigned long Time;
typedef unsigned long VisualID;

typedef char* XPointer;
typedef int Bool;
typedef int Status;

#define True  1
#define False 0
#define Success 0

struct _XDisplay;
struct _XGC;
struct _Visual {
	VisualID visualid;
	int c_class;
	unsigned long red_mask;
	unsigned long green_mask;
	unsigned long blue_mask;
	int bits_per_rgb;
};
struct _Screen {
	int width;
	int height;
	int root_depth;
	struct _Visual* root_visual;
};
typedef struct _XDisplay Display;
typedef struct _XGC* GC;
typedef struct _Visual Visual;
typedef struct _Screen Screen;

typedef struct {
	int x, y;
	int width, height;
	int border_width;
	int depth;
	Visual* visual;
	Window root;
	int c_class;
	int bit_gravity;
	int win_gravity;
	int backing_store;
	unsigned long backing_planes;
	unsigned long backing_pixel;
	Bool save_under;
	Colormap colormap;
	Bool map_installed;
	int map_state;
	long all_event_masks;
	long your_event_mask;
	long do_not_propagate_mask;
	Bool override_redirect;
	Screen* screen;
} XWindowAttributes;

typedef struct {
	Pixmap background_pixmap;
	unsigned long background_pixel;
	Pixmap border_pixmap;
	unsigned long border_pixel;
	int bit_gravity;
	int win_gravity;
	int backing_store;
	unsigned long backing_planes;
	unsigned long backing_pixel;
	Bool save_under;
	long event_mask;
	long do_not_propagate_mask;
	Bool override_redirect;
	Colormap colormap;
	Cursor cursor;
} XSetWindowAttributes;

typedef struct {
	int x, y;
	int width, height;
	int border_width;
	Window sibling;
	int stack_mode;
} XWindowChanges;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window window;
} XAnyEvent;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window window;
	Window root;
	Window subwindow;
	Time time;
	int x, y;
	int x_root, y_root;
	unsigned int state;
	unsigned int keycode;
	Bool same_screen;
} XKeyEvent;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window window;
	Window root;
	Window subwindow;
	Time time;
	int x, y;
	int x_root, y_root;
	unsigned int state;
	unsigned int button;
	Bool same_screen;
} XButtonEvent;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window window;
	Window root;
	Window subwindow;
	Time time;
	int x, y;
	int x_root, y_root;
	unsigned int state;
	char is_hint;
	Bool same_screen;
} XMotionEvent;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window window;
	Window root;
	Window subwindow;
	Time time;
	int x, y;
	int x_root, y_root;
	int mode;
	int detail;
	Bool same_screen;
	Bool focus;
	unsigned int state;
} XCrossingEvent;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window window;
	int x, y;
	int width, height;
	int count;
} XExposeEvent;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window event;
	Window window;
	int x, y;
	int width, height;
	int border_width;
	Window above;
	Bool override_redirect;
} XConfigureEvent;

typedef struct {
	int type;
	unsigned long serial;
	Bool send_event;
	Display* display;
	Window window;
	Atom message_type;
	int format;
	union {
		char b[20];
		short s[10];
		long l[5];
	} data;
} XClientMessageEvent;

typedef union _XEvent {
	int type;
	XAnyEvent xany;
	XKeyEvent xkey;
	XButtonEvent xbutton;
	XMotionEvent xmotion;
	XCrossingEvent xcrossing;
	XExposeEvent xexpose;
	XConfigureEvent xconfigure;
	XClientMessageEvent xclient;
	long pad[24];
} XEvent;

typedef struct _XImage {
	int width;
	int height;
	int xoffset;
	int format;
	char* data;
	int byte_order;
	int bitmap_unit;
	int bitmap_bit_order;
	int bitmap_pad;
	int depth;
	int bytes_per_line;
	int bits_per_pixel;
	unsigned long red_mask;
	unsigned long green_mask;
	unsigned long blue_mask;
	XPointer obdata;
	struct {
		struct _XImage *(*create_image)(
			struct _XDisplay*,
			Visual*,
			unsigned int,
			int,
			int,
			char*,
			unsigned int,
			unsigned int,
			int,
			int);
		int (*destroy_image)(struct _XImage*);
		unsigned long (*get_pixel)(struct _XImage*, int, int);
		int (*put_pixel)(struct _XImage*, int, int, unsigned long);
		struct _XImage *(*sub_image)(struct _XImage*, int, int,
			unsigned int, unsigned int);
		int (*add_pixel)(struct _XImage*, long);
	} f;
} XImage;

Display* XOpenDisplay(const char* name);
int XCloseDisplay(Display* display);
int XFlush(Display* display);
int XSync(Display* display, Bool discard);
int XPending(Display* display);
int XNextEvent(Display* display, XEvent* event);

int DefaultScreen(Display* display);
Window RootWindow(Display* display, int screen);
int DisplayWidth(Display* display, int screen);
int DisplayHeight(Display* display, int screen);
int DefaultDepth(Display* display, int screen);
Visual* DefaultVisual(Display* display, int screen);

Window XCreateSimpleWindow(Display* display, Window parent,
	int x, int y, unsigned width, unsigned height,
	unsigned border_width, unsigned long border, unsigned long background);
Window XCreateWindow(Display* display, Window parent,
	int x, int y, unsigned width, unsigned height, unsigned border_width,
	int depth, unsigned klass, Visual* visual, unsigned long valuemask,
	XSetWindowAttributes* attributes);
int XDestroyWindow(Display* display, Window window);
int XMapWindow(Display* display, Window window);
int XUnmapWindow(Display* display, Window window);
int XStoreName(Display* display, Window window, const char* name);
int XMoveWindow(Display* display, Window window, int x, int y);
int XResizeWindow(Display* display, Window window,
	unsigned width, unsigned height);
int XMoveResizeWindow(Display* display, Window window,
	int x, int y, unsigned width, unsigned height);
int XRaiseWindow(Display* display, Window window);
int XChangeWindowAttributes(Display* display, Window window,
	unsigned long valuemask, XSetWindowAttributes* attributes);
int XSelectInput(Display* display, Window window, long event_mask);
int XSetTransientForHint(Display* display, Window window, Window prop);

Atom XInternAtom(Display* display, const char* name, Bool only_if_exists);
Status XSetWMProtocols(Display* display, Window window,
	Atom* protocols, int count);

GC XCreateGC(Display* display, Drawable drawable,
	unsigned long valuemask, void* values);
int XFreeGC(Display* display, GC gc);
int XSetForeground(Display* display, GC gc, unsigned long pixel);
int XFillRectangle(Display* display, Drawable drawable, GC gc,
	int x, int y, unsigned width, unsigned height);

XImage* XCreateImage(Display* display, Visual* visual, unsigned depth,
	int format, int offset, char* data, unsigned width, unsigned height,
	int bitmap_pad, int bytes_per_line);
int XDestroyImage(XImage* image);
int XPutImage(Display* display, Drawable drawable, GC gc, XImage* image,
	int src_x, int src_y, int dest_x, int dest_y,
	unsigned width, unsigned height);

#ifdef __cplusplus
}
#endif

#endif
