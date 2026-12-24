#ifndef KANSO_OZONE_H
#define KANSO_OZONE_H

// Ozone platform for Chromium, Chrome, and Electron.
//
// Those programs select a window system by implementing OzonePlatform.
// This library is that platform's native side. The browser calls it
// from ui/ozone/platform/kanso. The calls map onto the same app_server
// path Firefox uses in widget/kanso: one BWindow, one BView, one
// B_RGBA32 bitmap, presented with DrawBitmap.
//
//   InitializeUI                  kanso_ozone_initialize
//   CreatePlatformWindow          kanso_ozone_window_create
//   SurfaceOzoneCanvas::Present   kanso_ozone_window_present
//   PlatformEventSource fd        the fd from initialize
//   CreateScreen / display        kanso_ozone_screen
//   SetCursor                     kanso_ozone_window_set_cursor
//   Maximize / Minimize /         kanso_ozone_window_set_state
//     Fullscreen
//   GetPlatformWindowState        kanso_ozone_window_get_state
//   SizeConstraints               kanso_ozone_window_set_size_limits
//   GetBounds / restored bounds   kanso_ozone_window_bounds
//                                 kanso_ozone_window_restored_bounds
//   decoration insets             kanso_ozone_window_frame_insets
//   SetCapture / ReleaseCapture   kanso_ozone_window_set_capture
//   display work area             kanso_ozone_screen work_* fields
//
// Jail (SANDBOX.md). A connection may create and draw its own windows,
// read its own input, use fonts and UI colors, and read its own buffers.
// The calls below are refused with -EPERM, in a jail and on the host, so
// this platform cannot ask for them:
//
//   kanso_ozone_read_framebuffer   another team's pixels, or the screen
//   kanso_ozone_inject_input       synthetic input
//   kanso_ozone_clipboard_put      clipboard ownership
//   kanso_ozone_start_drag         a drag the user did not start
//
// A user paste in that window is kanso_ozone_clipboard_paste, and only
// after a Command-V or Control-V in that window. A user drop is an event.
// It carries no path. The app does not receive a host path and does not
// write a dropped file.
//
// Compiled output stays on the x86-64 baseline (SSE2). The pixel copy
// uses SSE2 loads and stores and is not built with a later ISA.

#include <errno.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum kanso_ozone_window_kind {
	KANSO_OZONE_WINDOW_TOPLEVEL = 0,
	KANSO_OZONE_WINDOW_DIALOG = 1,
	KANSO_OZONE_WINDOW_POPUP = 2,
	KANSO_OZONE_WINDOW_INVISIBLE = 3
};

enum kanso_ozone_event_type {
	KANSO_OZONE_EVENT_NONE = 0,
	KANSO_OZONE_EVENT_MOUSE_MOVE = 1,
	KANSO_OZONE_EVENT_MOUSE_DOWN = 2,
	KANSO_OZONE_EVENT_MOUSE_UP = 3,
	KANSO_OZONE_EVENT_MOUSE_ENTER = 4,
	KANSO_OZONE_EVENT_MOUSE_EXIT = 5,
	KANSO_OZONE_EVENT_WHEEL = 6,
	KANSO_OZONE_EVENT_KEY_DOWN = 7,
	KANSO_OZONE_EVENT_KEY_UP = 8,
	KANSO_OZONE_EVENT_BOUNDS = 9,
	KANSO_OZONE_EVENT_ACTIVATED = 10,
	KANSO_OZONE_EVENT_CLOSE = 11,
	KANSO_OZONE_EVENT_MINIMIZE = 12,
	KANSO_OZONE_EVENT_ZOOM = 13,
	KANSO_OZONE_EVENT_DROP = 14,
	KANSO_OZONE_EVENT_IME = 15
};

enum {
	KANSO_OZONE_TEXT_MAX = 256,
	KANSO_OZONE_IME_COMPOSING = 0,
	KANSO_OZONE_IME_CONFIRMED = 1,
	KANSO_OZONE_IME_STARTED = 2,
	KANSO_OZONE_IME_STOPPED = 3
};

enum kanso_ozone_window_state {
	KANSO_OZONE_STATE_NORMAL = 0,
	KANSO_OZONE_STATE_MINIMIZED = 1,
	KANSO_OZONE_STATE_MAXIMIZED = 2,
	KANSO_OZONE_STATE_FULLSCREEN = 3
};

// Chromium cursor types that the Firefox widget already maps onto
// BCursor. A pointer warp is not a cursor and is not offered here.
enum kanso_ozone_cursor {
	KANSO_OZONE_CURSOR_DEFAULT = 0,
	KANSO_OZONE_CURSOR_IBEAM = 1,
	KANSO_OZONE_CURSOR_CROSS = 2,
	KANSO_OZONE_CURSOR_HAND = 3,
	KANSO_OZONE_CURSOR_WAIT = 4,
	KANSO_OZONE_CURSOR_HELP = 5,
	KANSO_OZONE_CURSOR_MOVE = 6,
	KANSO_OZONE_CURSOR_NOT_ALLOWED = 7,
	KANSO_OZONE_CURSOR_GRAB = 8,
	KANSO_OZONE_CURSOR_GRABBING = 9,
	KANSO_OZONE_CURSOR_NORTH_SOUTH = 10,
	KANSO_OZONE_CURSOR_EAST_WEST = 11,
	KANSO_OZONE_CURSOR_NORTH = 12,
	KANSO_OZONE_CURSOR_SOUTH = 13,
	KANSO_OZONE_CURSOR_WEST = 14,
	KANSO_OZONE_CURSOR_EAST = 15,
	KANSO_OZONE_CURSOR_NORTH_EAST = 16,
	KANSO_OZONE_CURSOR_NORTH_WEST = 17,
	KANSO_OZONE_CURSOR_SOUTH_EAST = 18,
	KANSO_OZONE_CURSOR_SOUTH_WEST = 19,
	KANSO_OZONE_CURSOR_NORTH_WEST_SOUTH_EAST = 20,
	KANSO_OZONE_CURSOR_NORTH_EAST_SOUTH_WEST = 21,
	KANSO_OZONE_CURSOR_ZOOM_IN = 22,
	KANSO_OZONE_CURSOR_ZOOM_OUT = 23,
	KANSO_OZONE_CURSOR_NONE = 24,
	KANSO_OZONE_CURSOR_CONTEXT_MENU = 25,
	KANSO_OZONE_CURSOR_COPY = 26,
	KANSO_OZONE_CURSOR_PROGRESS = 27,
	KANSO_OZONE_CURSOR_NO_DROP = 28,
	KANSO_OZONE_CURSOR_ROW_RESIZE = 29,
	KANSO_OZONE_CURSOR_COLUMN_RESIZE = 30,
	KANSO_OZONE_CURSOR_VERTICAL_TEXT = 31
};

// One pipe record. A write of this size is atomic (it is under PIPE_BUF).
// text holds key bytes or an IME string. detail is 1 for key-down,
// activation, minimize, and zoom-larger. For IME it is one of the
// KANSO_OZONE_IME_* values. dx and dy are the wheel deltas, or the
// window width and height for a bounds event.
struct kanso_ozone_event {
	int32_t type;
	int32_t window;
	float x;
	float y;
	float dx;
	float dy;
	int32_t buttons;
	int32_t modifiers;
	int32_t key;
	int32_t raw_char;
	int32_t clicks;
	int32_t detail;
	int32_t text_len;
	char text[KANSO_OZONE_TEXT_MAX];
};

struct kanso_ozone_window_spec {
	int32_t kind;
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	int32_t borderless;
	int32_t always_on_top;
	const char* title;
};

// Bits the client paints, B8G8R8A8, the same layout as B_RGBA32.
// Valid until the next buffer, present, or destroy on this window,
// and only on the thread that calls those functions.
struct kanso_ozone_buffer {
	uint8_t* bits;
	int32_t width;
	int32_t height;
	int32_t stride;
};

// src is the dirty rectangle, tightly packed, or null when the client
// already painted the buffer from kanso_ozone_window_buffer. A non-positive
// width or height presents the whole window.
struct kanso_ozone_present {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	const uint8_t* src;
	int32_t src_stride;
};

// Client frame in screen pixels. width and height count pixels.
struct kanso_ozone_bounds {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
};

// Decorator pixels outside the client. A borderless window is all zero.
struct kanso_ozone_insets {
	int32_t left;
	int32_t top;
	int32_t right;
	int32_t bottom;
};

struct kanso_ozone_screen {
	int32_t x;
	int32_t y;
	int32_t width;
	int32_t height;
	int32_t depth;
	double scale;
	// Screen minus the deskbar. Equal to the screen when the bar is hidden.
	int32_t work_x;
	int32_t work_y;
	int32_t work_width;
	int32_t work_height;
};

// signature may be null. The default is application/x-vnd.kanso-ozone.
// event_fd is the read end. Wait on it, then call kanso_ozone_poll.
// Returns 0, or a negative errno.
int kanso_ozone_initialize(const char* signature, int32_t* event_fd);
void kanso_ozone_shutdown(void);

int kanso_ozone_poll(struct kanso_ozone_event* events, int32_t max_events);

// The function name hides the struct in C++. Callers write
// struct kanso_ozone_screen.
int kanso_ozone_screen(struct kanso_ozone_screen* screen);

// Returns a window id greater than 0, or a negative errno.
int32_t kanso_ozone_window_create(const struct kanso_ozone_window_spec* spec);
int kanso_ozone_window_destroy(int32_t window);
int kanso_ozone_window_show(int32_t window, int32_t visible);
int kanso_ozone_window_set_title(int32_t window, const char* title);
int kanso_ozone_window_set_bounds(int32_t window, int32_t x, int32_t y,
	int32_t width, int32_t height);
int kanso_ozone_window_activate(int32_t window);

// NORMAL, MINIMIZED, MAXIMIZED, or FULLSCREEN. A popup ignores this.
int kanso_ozone_window_set_state(int32_t window, int32_t state);

// Writes one kanso_ozone_window_state value.
int kanso_ozone_window_get_state(int32_t window, int32_t* state);

// Client frame in screen pixels.
int kanso_ozone_window_bounds(int32_t window, struct kanso_ozone_bounds* bounds);

// Normal windows report the current bounds. Maximized and fullscreen
// report the frame saved before that mode. -ENOENT when it was not saved.
int kanso_ozone_window_restored_bounds(int32_t window,
	struct kanso_ozone_bounds* bounds);

// Decorator outside the client.
int kanso_ozone_window_frame_insets(int32_t window,
	struct kanso_ozone_insets* insets);

// 1 when the window is the active one.
int kanso_ozone_window_active(int32_t window, int32_t* active);

// Non-zero holds pointer events after the buttons go up. Zero releases
// that hold. Does not move the pointer.
int kanso_ozone_window_set_capture(int32_t window, int32_t capture);

// Pixel limits passed through to BWindow::SetSizeLimits. A non-positive
// maximum means 32767. A popup or a fullscreen window ignores this.
int kanso_ozone_window_set_size_limits(int32_t window, int32_t min_width,
	int32_t min_height, int32_t max_width, int32_t max_height);

// One of the kanso_ozone_cursor values. Does not move the pointer.
int kanso_ozone_window_set_cursor(int32_t window, int32_t cursor);

int kanso_ozone_window_buffer(int32_t window, struct kanso_ozone_buffer* buffer);
int kanso_ozone_window_present(int32_t window,
	const struct kanso_ozone_present* present);

// View coordinates of the caret. The input method asks for this.
int kanso_ozone_window_set_caret(int32_t window, float x, float y,
	float height);

// Text the user pasted into this window. Requires a recent Command-V
// or Control-V there. Does not write the clipboard.
int kanso_ozone_clipboard_paste(int32_t window, char* buffer, int32_t cap,
	int32_t* out_len);

static inline int kanso_ozone_read_framebuffer(void) { return -EPERM; }
static inline int kanso_ozone_inject_input(void) { return -EPERM; }
static inline int kanso_ozone_clipboard_put(void) { return -EPERM; }
static inline int kanso_ozone_start_drag(void) { return -EPERM; }

#ifdef __cplusplus
}
#endif

#endif
