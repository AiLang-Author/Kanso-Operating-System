#ifndef KANSO_X11_INTERNAL_H
#define KANSO_X11_INTERNAL_H

#include <X11/Xlib.h>

/* editor: floating titled window (plugin UI).
 * menu: borderless override-redirect (menus and tooltips). */
Window kanso_x11_create(Display* display, int x, int y,
	unsigned width, unsigned height, int menu, int editor, Window transient);
int kanso_x11_destroy(Display* display, Window window);
int kanso_x11_map(Display* display, Window window);
int kanso_x11_set_title(Display* display, Window window, const char* name);
int kanso_x11_fill(Display* display, Window window,
	unsigned long pixel, int x, int y, unsigned width, unsigned height);
int kanso_x11_put_image(Display* display, Window window, XImage* image,
	int src_x, int src_y, int dest_x, int dest_y,
	unsigned width, unsigned height);

#endif
