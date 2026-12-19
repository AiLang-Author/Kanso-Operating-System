/* Real Xlib Display/Screen/Visual for callers compiled against the
 * prefix headers. The shim's own Display type is a different object.
 * GDK reads these fields through macros, so the layout has to be the
 * Xorg one. Compile this file against the prefix X11 headers only.
 */
#include <X11/Xlib.h>
#include <X11/Xlibint.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>

#include <stdlib.h>
#include <string.h>

static struct _XDisplay* host;
static Screen host_screen;
static Visual host_visual;
static Depth host_depth;
static ScreenFormat host_format;
static char host_vendor[] = "Kanso";
static char host_name[] = ":0";
static char host_buffer[65536];

Display*
kanso_host_display(int fd, int width, int height)
{
	if (host != NULL)
		return (Display*)host;

	host = (struct _XDisplay*)calloc(1, sizeof *host);
	if (host == NULL)
		return NULL;

	host_visual.visualid = 0x21;
	host_visual.class = TrueColor;
	host_visual.red_mask = 0x00ff0000;
	host_visual.green_mask = 0x0000ff00;
	host_visual.blue_mask = 0x000000ff;
	host_visual.bits_per_rgb = 8;
	host_visual.map_entries = 256;

	host_depth.depth = 24;
	host_depth.nvisuals = 1;
	host_depth.visuals = &host_visual;

	host_format.depth = 24;
	host_format.bits_per_pixel = 32;
	host_format.scanline_pad = 32;

	host_screen.display = host;
	host_screen.root = 1;
	host_screen.width = width;
	host_screen.height = height;
	host_screen.mwidth = width > 0 ? width * 254 / 960 : 1;
	host_screen.mheight = height > 0 ? height * 254 / 960 : 1;
	host_screen.ndepths = 1;
	host_screen.depths = &host_depth;
	host_screen.root_depth = 24;
	host_screen.root_visual = &host_visual;
	host_screen.white_pixel = 0x00ffffff;
	host_screen.black_pixel = 0;
	host_screen.max_maps = 1;
	host_screen.min_maps = 1;

	host->fd = fd;
	host->proto_major_version = 11;
	host->proto_minor_version = 0;
	host->vendor = host_vendor;
	host->byte_order = LSBFirst;
	host->bitmap_unit = 32;
	host->bitmap_pad = 32;
	host->bitmap_bit_order = LSBFirst;
	host->nformats = 1;
	host->pixmap_format = &host_format;
	host->release = 11100000;
	host->max_request_size = 65535;
	host->display_name = host_name;
	host->default_screen = 0;
	host->nscreens = 1;
	host->screens = &host_screen;
	host->min_keycode = 8;
	host->max_keycode = 255;
	host->buffer = host_buffer;
	host->bufptr = host_buffer;
	host->bufmax = host_buffer + sizeof host_buffer;
	host->last_req = host_buffer;
	return (Display*)host;
}

void*
_XGetRequest(Display* dpy, CARD8 type, size_t len)
{
	struct _XDisplay* d = (struct _XDisplay*)dpy;
	size_t padded;

	if (d == NULL || d->buffer == NULL || len > sizeof host_buffer)
		return NULL;
	padded = (len + 3) & ~(size_t)3;
	if (d->bufptr + padded > d->bufmax)
		d->bufptr = d->buffer;
	memset(d->bufptr, 0, padded);
	d->last_req = d->bufptr;
	((unsigned char*)d->bufptr)[0] = type;
	d->bufptr += padded;
	d->request++;
	return d->last_req;
}

XVisualInfo*
XGetVisualInfo(Display* display, long vinfo_mask,
	XVisualInfo* vinfo_template, int* nitems_return)
{
	XVisualInfo* info;
	Screen* screen;

	(void)vinfo_mask;
	(void)vinfo_template;
	if (nitems_return != NULL)
		*nitems_return = 0;
	if (display == NULL || host == NULL)
		return NULL;
	screen = &host->screens[host->default_screen];
	info = (XVisualInfo*)malloc(sizeof *info);
	if (info == NULL)
		return NULL;
	memset(info, 0, sizeof *info);
	info->visual = screen->root_visual;
	info->visualid = screen->root_visual->visualid;
	info->screen = host->default_screen;
	info->depth = screen->root_depth;
	info->class = TrueColor;
	info->red_mask = screen->root_visual->red_mask;
	info->green_mask = screen->root_visual->green_mask;
	info->blue_mask = screen->root_visual->blue_mask;
	info->colormap_size = screen->root_visual->map_entries;
	info->bits_per_rgb = screen->root_visual->bits_per_rgb;
	if (nitems_return != NULL)
		*nitems_return = 1;
	return info;
}

int
XFree(void* data)
{
	free(data);
	return 1;
}

/* Cairo treats a NULL XAddExtension as out-of-memory and then every
 * xlib surface is an error surface. Theme drawing no-ops; pixbuf
 * XPutImage still paints, which is the black dialog with a few icons.
 */
XExtCodes*
XAddExtension(Display* display)
{
	XExtCodes* codes;

	(void)display;
	codes = (XExtCodes*)calloc(1, sizeof *codes);
	if (codes == NULL)
		return NULL;
	codes->extension = 128;
	return codes;
}

XClassHint*
XAllocClassHint(void)
{
	return (XClassHint*)calloc(1, sizeof(XClassHint));
}

XPixmapFormatValues*
XListPixmapFormats(Display* display, int* count_return)
{
	XPixmapFormatValues* format;

	(void)display;
	format = (XPixmapFormatValues*)calloc(1, sizeof *format);
	if (format == NULL)
		return NULL;
	format->depth = 24;
	format->bits_per_pixel = 32;
	format->scanline_pad = 32;
	if (count_return != NULL)
		*count_return = 1;
	return format;
}

/* GDK's core keymap path does
 *   index = 2 * (group % ((keysyms_per_keycode + 1) / 2)) + level
 * A stub that leaves keysyms_per_keycode at 0 is a divide by zero.
 * keycode == evdev + 8, which is the Xorg evdev table.
 */

static KeySym us_plain[256];
static KeySym us_shift[256];
static int us_ready;

static void
us_key(int code, KeySym plain, KeySym shifted)
{
	if (code < 0 || code > 255)
		return;
	us_plain[code] = plain;
	us_shift[code] = shifted;
}

static void
us_letters(int start, const char* plain)
{
	for (; *plain != '\0'; plain++, start++)
		us_key(start, (KeySym)(unsigned char)*plain,
			(KeySym)(unsigned char)(*plain - 'a' + 'A'));
}

static void
us_init(void)
{
	int i;

	if (us_ready)
		return;
	us_key(9, XK_Escape, NoSymbol);
	us_key(10, XK_1, XK_exclam);
	us_key(11, XK_2, XK_at);
	us_key(12, XK_3, XK_numbersign);
	us_key(13, XK_4, XK_dollar);
	us_key(14, XK_5, XK_percent);
	us_key(15, XK_6, XK_asciicircum);
	us_key(16, XK_7, XK_ampersand);
	us_key(17, XK_8, XK_asterisk);
	us_key(18, XK_9, XK_parenleft);
	us_key(19, XK_0, XK_parenright);
	us_key(20, XK_minus, XK_underscore);
	us_key(21, XK_equal, XK_plus);
	us_key(22, XK_BackSpace, NoSymbol);
	us_key(23, XK_Tab, XK_ISO_Left_Tab);
	us_letters(24, "qwertyuiop");
	us_key(34, XK_bracketleft, XK_braceleft);
	us_key(35, XK_bracketright, XK_braceright);
	us_key(36, XK_Return, NoSymbol);
	us_key(37, XK_Control_L, NoSymbol);
	us_letters(38, "asdfghjkl");
	us_key(47, XK_semicolon, XK_colon);
	us_key(48, XK_apostrophe, XK_quotedbl);
	us_key(49, XK_grave, XK_asciitilde);
	us_key(50, XK_Shift_L, NoSymbol);
	us_key(51, XK_backslash, XK_bar);
	us_letters(52, "zxcvbnm");
	us_key(59, XK_comma, XK_less);
	us_key(60, XK_period, XK_greater);
	us_key(61, XK_slash, XK_question);
	us_key(62, XK_Shift_R, NoSymbol);
	us_key(63, XK_KP_Multiply, NoSymbol);
	us_key(64, XK_Alt_L, NoSymbol);
	us_key(65, XK_space, XK_space);
	us_key(66, XK_Caps_Lock, NoSymbol);
	for (i = 0; i < 10; i++)
		us_key(67 + i, XK_F1 + i, NoSymbol);
	us_key(77, XK_Num_Lock, NoSymbol);
	us_key(78, XK_Scroll_Lock, NoSymbol);
	us_key(79, XK_KP_7, XK_KP_Home);
	us_key(80, XK_KP_8, XK_KP_Up);
	us_key(81, XK_KP_9, XK_KP_Prior);
	us_key(82, XK_KP_Subtract, NoSymbol);
	us_key(83, XK_KP_4, XK_KP_Left);
	us_key(84, XK_KP_5, XK_KP_Begin);
	us_key(85, XK_KP_6, XK_KP_Right);
	us_key(86, XK_KP_Add, NoSymbol);
	us_key(87, XK_KP_1, XK_KP_End);
	us_key(88, XK_KP_2, XK_KP_Down);
	us_key(89, XK_KP_3, XK_KP_Next);
	us_key(90, XK_KP_0, XK_KP_Insert);
	us_key(91, XK_KP_Decimal, XK_KP_Delete);
	us_key(95, XK_F11, NoSymbol);
	us_key(96, XK_F12, NoSymbol);
	us_key(104, XK_KP_Enter, NoSymbol);
	us_key(105, XK_Control_R, NoSymbol);
	us_key(106, XK_KP_Divide, NoSymbol);
	us_key(108, XK_Alt_R, NoSymbol);
	us_key(110, XK_Home, NoSymbol);
	us_key(111, XK_Up, NoSymbol);
	us_key(112, XK_Page_Up, NoSymbol);
	us_key(113, XK_Left, NoSymbol);
	us_key(114, XK_Right, NoSymbol);
	us_key(115, XK_End, NoSymbol);
	us_key(116, XK_Down, NoSymbol);
	us_key(117, XK_Page_Down, NoSymbol);
	us_key(118, XK_Insert, NoSymbol);
	us_key(119, XK_Delete, NoSymbol);
	us_key(107, XK_Print, NoSymbol);
	us_key(127, XK_Pause, NoSymbol);
	us_key(133, XK_Super_L, NoSymbol);
	us_key(134, XK_Super_R, NoSymbol);
	us_key(135, XK_Menu, NoSymbol);
	us_ready = 1;
}

int
XDisplayKeycodes(Display* display, int* min_keycodes_return,
	int* max_keycodes_return)
{
	(void)display;
	if (min_keycodes_return != NULL)
		*min_keycodes_return = 8;
	if (max_keycodes_return != NULL)
		*max_keycodes_return = 255;
	return 1;
}

KeySym*
XGetKeyboardMapping(Display* display, KeyCode first_keycode,
	int keycode_count, int* keysyms_per_keycode_return)
{
	KeySym* map;
	int i;
	int code;
	const int per = 2;

	(void)display;
	us_init();
	if (keysyms_per_keycode_return != NULL)
		*keysyms_per_keycode_return = per;
	if (keycode_count <= 0)
		return NULL;
	map = (KeySym*)calloc((size_t)keycode_count * (size_t)per, sizeof(KeySym));
	if (map == NULL)
		return NULL;
	for (i = 0; i < keycode_count; i++) {
		code = (int)first_keycode + i;
		if (code < 0 || code > 255)
			continue;
		map[i * per] = us_plain[code];
		map[i * per + 1] = us_shift[code];
	}
	return map;
}

XModifierKeymap*
XGetModifierMapping(Display* display)
{
	XModifierKeymap* map;
	KeyCode* codes;
	const int per = 2;

	(void)display;
	map = (XModifierKeymap*)calloc(1, sizeof *map);
	codes = (KeyCode*)calloc(8 * (size_t)per, sizeof(KeyCode));
	if (map == NULL || codes == NULL) {
		free(map);
		free(codes);
		return NULL;
	}
	map->max_keypermod = per;
	map->modifiermap = codes;
	/* Shift, Lock, Control, Mod1, Mod2, Mod3, Mod4, Mod5. */
	codes[0] = 50;  /* Shift_L */
	codes[1] = 62;  /* Shift_R */
	codes[2] = 66;  /* Caps_Lock */
	codes[4] = 37;  /* Control_L */
	codes[5] = 105; /* Control_R */
	codes[6] = 64;  /* Alt_L */
	codes[7] = 108; /* Alt_R */
	codes[8] = 77;  /* Num_Lock */
	codes[12] = 133; /* Super_L */
	codes[13] = 134; /* Super_R */
	return map;
}

int
XFreeModifiermap(XModifierKeymap* modmap)
{
	if (modmap == NULL)
		return 0;
	free(modmap->modifiermap);
	free(modmap);
	return 1;
}
