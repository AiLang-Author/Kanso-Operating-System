#include "Internal.h"

#include <Application.h>
#include <Bitmap.h>
#include <Region.h>
#include <Screen.h>
#include <String.h>
#include <View.h>
#include <Window.h>

#include <OS.h>
#include <SupportDefs.h>

status_t get_deskbar_frame(BRect* frame);

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <fcntl.h>
#include <time.h>
#include <unistd.h>

extern "C" Display* kanso_host_display(int fd, int width, int height);

/* Last pointer position. GDK's grab-release path calls XQueryPointer,
 * and the zero stub left the out-params uninitialized, so the child
 * walk spun forever on the second click and the release was never
 * delivered. */
static struct {
	int root_x;
	int root_y;
	unsigned int mask;
} gPointer;

/* BView::Window() hides the X11 Window typedef inside a view subclass. */
typedef ::Window XWindowId;

namespace {

const long kDefaultMask = KeyPressMask | KeyReleaseMask | ButtonPressMask
	| ButtonReleaseMask | PointerMotionMask | ExposureMask
	| StructureNotifyMask | FocusChangeMask;

enum SlotKind {
	kSession = 0,
	kEditor = 1,
	kMenu = 2
};

struct PixmapBits {
	int width;
	int height;
	int stride;
	std::vector<uint8> bytes;
};

struct DisplayImpl;

class ChromeView : public BView {
public:
	ChromeView(BRect frame, DisplayImpl* display, XWindowId id)
		:
		BView(frame, "x11", B_FOLLOW_ALL,
			B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE),
		fDisplay(display),
		fId(id),
		fBitmap(NULL),
		fPaintSerial(0),
		fSeenSerial(0),
		fExposePending(false)
	{
		SetViewColor(32, 32, 36);
	}

	virtual ~ChromeView();

	void ReplaceBitmap(int width, int height);
	void Blit(const uint8* src, int src_stride, int src_x, int src_y,
		int dest_x, int dest_y, int width, int height);
	void Fill(unsigned long pixel, int x, int y, int width, int height);
	void SetCaption(const std::string& caption);
	void NoteDirty(int x, int y, int width, int height);
	void PresentDirty();
	void SetMenu(bool menu)
	{
		fIsMenu = menu;
	}
	BBitmap* Bitmap() const
	{
		return fBitmap;
	}

	virtual void Draw(BRect update);
	virtual void MouseDown(BPoint where);
	virtual void MouseUp(BPoint where);
	virtual void MouseMoved(BPoint where, uint32 transit,
		const BMessage* message);
	virtual void KeyDown(const char* bytes, int32 numBytes);
	virtual void KeyUp(const char* bytes, int32 numBytes);
	virtual void FrameResized(float width, float height);
	void SampleCenter(int* red, int* green, int* blue) const;

private:
	void EnsureLocal(int width, int height);
	uint8* PixelBase(int* width, int* height, int* stride);

	DisplayImpl* fDisplay;
	XWindowId fId;
	BBitmap* fBitmap;
	/* Server bitmap creation can fail after the first windows. GTK
	 * still copied a real image; keep those pixels here so Draw can
	 * show them instead of dropping the blit. */
	std::vector<uint8> fLocal;
	int fLocalW = 0;
	int fLocalH = 0;
	int fLocalStride = 0;
	std::string fCaption;
	/* Bumped on every client Fill/Blit. Draw uses it to tell a server
	 * damage (backing store is stale on screen) from the Invalidate that
	 * follows a client paint, so an expose is not posted forever. */
	std::atomic<uint32> fPaintSerial;
	uint32 fSeenSerial;
	bool fExposePending;
	bool fIsMenu = false;
	/* Copies since the last present. The screen sees this list once
	 * per GTK frame, not once per XCopyArea. */
	std::vector<BRect> fDirty;
};

class ChromeWindow : public BWindow {
public:
	ChromeWindow(BRect frame, const char* title, window_look look,
		window_feel feel, uint32 flags, DisplayImpl* display, XWindowId id)
		:
		BWindow(frame, title, look, feel, flags, B_CURRENT_WORKSPACE),
		fDisplay(display),
		fId(id),
		fView(NULL),
		fLoggedUpdate(false)
	{
	}

	void Adopt(ChromeView* view)
	{
		fView = view;
		AddChild(view);
	}

	ChromeView* View() const
	{
		return fView;
	}

	virtual bool QuitRequested();
	virtual void FrameMoved(BPoint origin);
	virtual void MessageReceived(BMessage* message);
	virtual void DispatchMessage(BMessage* message, BHandler* target);

private:
	DisplayImpl* fDisplay;
	XWindowId fId;
	ChromeView* fView;
	bool fLoggedUpdate;
};

struct Slot {
	Window id;
	Window parent;
	ChromeWindow* window;
	SlotKind kind;
	Window transient_for;
	bool mapped;
	bool input_only;
	long event_mask;
	std::vector<Atom> protocols;
	int x;
	int y;
	int width;
	int height;
	int stack;
	std::string title;
};

struct DisplayImpl {
	BApplication* app;
	bool own_app;
	Visual visual;
	Screen screen_dummy;
	std::mutex mu;
	std::condition_variable cv;
	std::deque<XEvent> queue;
	std::unordered_map<Window, Slot*> windows;
	std::unordered_map<Pixmap, PixmapBits*> pixmaps;
	std::unordered_map<std::string, Atom> atoms;
	/* Index is the atom id. GDK treats ids below 69 as the standard
	 * XA_* atoms and never asks for the name, so custom atoms start
	 * at 69 and this table is what XGetAtomName returns. */
	std::vector<std::string> atom_names;
	Window next_id;
	Atom next_atom;
	int stack_seq;
	unsigned long serial;
	bool closing;
	thread_id pump;
	int wake_read = -1;
	int wake_write = -1;
	/* Views with a non-empty fDirty. The GTK thread is the only writer. */
	std::atomic<int> dirty_views{0};
};

DisplayImpl* gDisplay = NULL;
Display* gHost = NULL;

Display* as_display(DisplayImpl* impl)
{
	(void)impl;
	return gHost;
}

DisplayImpl* as_impl(Display* display)
{
	if (display == NULL || gDisplay == NULL)
		return NULL;
	return gDisplay;
}

ChromeView::~ChromeView()
{
	if (!fDirty.empty() && fDisplay != NULL)
		fDisplay->dirty_views.fetch_sub(1, std::memory_order_relaxed);
	delete fBitmap;
}

void drain_wake(DisplayImpl* impl)
{
	char buf[256];
	if (impl->wake_read < 0)
		return;
	while (read(impl->wake_read, buf, sizeof buf) > 0) {
	}
}

void poke_wake(DisplayImpl* impl)
{
	char byte = 1;
	if (impl->wake_write < 0)
		return;
	if (write(impl->wake_write, &byte, 1) < 0) {
	}
}

Time now_ms()
{
	return static_cast<Time>(system_time() / 1000);
}

/* Caller already holds impl->mu. std::mutex is not recursive. */
void enqueue_event(DisplayImpl* impl, const XEvent& event)
{
	if (impl->closing)
		return;
	XEvent copy = event;
	copy.xany.serial = ++impl->serial;
	copy.xany.send_event = False;
	copy.xany.display = as_display(impl);
	impl->queue.push_back(copy);
	impl->cv.notify_one();
	poke_wake(impl);
}

void post_event(DisplayImpl* impl, const XEvent& event)
{
	std::lock_guard<std::mutex> guard(impl->mu);
	enqueue_event(impl, event);
}

bool wants(const Slot* slot, long mask)
{
	return (slot->event_mask & mask) != 0;
}

void stamp_common(XEvent* event, DisplayImpl* impl, Window id, int type)
{
	memset(event, 0, sizeof(*event));
	event->type = type;
	event->xany.display = as_display(impl);
	event->xany.window = id;
}

void window_root(DisplayImpl* impl, Slot* slot, int local_x, int local_y,
	int* root_x, int* root_y);

void post_button(DisplayImpl* impl, Slot* slot, int type, BPoint where,
	int button)
{
	long mask = type == ButtonPress ? ButtonPressMask : ButtonReleaseMask;
	if (slot == NULL || !wants(slot, mask)) {
		fprintf(stderr, "kanso x11: button drop type %d id %lu mask %lx\n",
			type,
			slot != NULL ? static_cast<unsigned long>(slot->id) : 0UL,
			slot != NULL ? slot->event_mask : 0L);
		return;
	}
	XEvent event;
	stamp_common(&event, impl, slot->id, type);
	event.xbutton.root = 1;
	event.xbutton.time = now_ms();
	event.xbutton.x = static_cast<int>(where.x);
	event.xbutton.y = static_cast<int>(where.y);
	int root_x = 0;
	int root_y = 0;
	window_root(impl, slot, event.xbutton.x, event.xbutton.y, &root_x, &root_y);
	event.xbutton.x_root = root_x;
	event.xbutton.y_root = root_y;
	gPointer.root_x = root_x;
	gPointer.root_y = root_y;
	if (type == ButtonPress) {
		if (button == Button3)
			gPointer.mask = Button3Mask;
		else if (button == Button2)
			gPointer.mask = Button2Mask;
		else
			gPointer.mask = Button1Mask;
	} else {
		gPointer.mask = 0;
	}
	event.xbutton.button = button;
	event.xbutton.state = type == ButtonRelease ? Button1Mask : 0;
	event.xbutton.same_screen = True;
	enqueue_event(impl, event);
}

/* NotifyNormal = 0, NotifyNonlinear = 3. Nonlinear means the pointer
 * came from outside, which is what a click without a prior motion is. */
const int kNotifyNonlinear = 3;

/* GtkButton only emits clicked when in_button is set, and that flag comes
 * from EnterNotify. GDK also suppresses a second enter when it still thinks
 * the pointer is inside, so a later click never sets the flag again.
 * Leave, then enter, forces that crossing on every click. */
void post_crossing(DisplayImpl* impl, Slot* slot, int type, int x, int y)
{
	if (slot == NULL)
		return;
	XEvent event;
	stamp_common(&event, impl, slot->id, type);
	event.xcrossing.root = 1;
	event.xcrossing.subwindow = 0;
	event.xcrossing.time = now_ms();
	event.xcrossing.x = x;
	event.xcrossing.y = y;
	int root_x = 0;
	int root_y = 0;
	window_root(impl, slot, x, y, &root_x, &root_y);
	event.xcrossing.x_root = root_x;
	event.xcrossing.y_root = root_y;
	gPointer.root_x = root_x;
	gPointer.root_y = root_y;
	event.xcrossing.mode = 0;
	event.xcrossing.detail = kNotifyNonlinear;
	event.xcrossing.same_screen = True;
	event.xcrossing.focus = False;
	event.xcrossing.state = 0;
	enqueue_event(impl, event);
}

unsigned letter_keycode(unsigned char plain)
{
	const char* rows[] = {"qwertyuiop", "asdfghjkl", "zxcvbnm"};
	const unsigned starts[] = {24, 38, 52};
	int row;
	for (row = 0; row < 3; row++) {
		const char* found = std::strchr(rows[row], plain);
		if (found != NULL)
			return starts[row] + static_cast<unsigned>(found - rows[row]);
	}
	return 0;
}

unsigned symbol_keycode(unsigned char ch, unsigned* state)
{
	struct Sym {
		unsigned char ch;
		unsigned code;
		bool shift;
	};
	static const Sym table[] = {
		{'1', 10, false}, {'!', 10, true},
		{'2', 11, false}, {'@', 11, true},
		{'3', 12, false}, {'#', 12, true},
		{'4', 13, false}, {'$', 13, true},
		{'5', 14, false}, {'%', 14, true},
		{'6', 15, false}, {'^', 15, true},
		{'7', 16, false}, {'&', 16, true},
		{'8', 17, false}, {'*', 17, true},
		{'9', 18, false}, {'(', 18, true},
		{'0', 19, false}, {')', 19, true},
		{'-', 20, false}, {'_', 20, true},
		{'=', 21, false}, {'+', 21, true},
		{'[', 34, false}, {'{', 34, true},
		{']', 35, false}, {'}', 35, true},
		{';', 47, false}, {':', 47, true},
		{'\'', 48, false}, {'"', 48, true},
		{'`', 49, false}, {'~', 49, true},
		{'\\', 51, false}, {'|', 51, true},
		{',', 59, false}, {'<', 59, true},
		{'.', 60, false}, {'>', 60, true},
		{'/', 61, false}, {'?', 61, true},
		{' ', 65, false},
	};
	unsigned i;
	for (i = 0; i < sizeof table / sizeof table[0]; i++) {
		if (table[i].ch == ch) {
			if (table[i].shift)
				*state |= 1;
			return table[i].code;
		}
	}
	return 0;
}

/* bytes are Haiku UTF-8, not evdev keycodes. Print Screen arrives as
 * B_FUNCTION_KEY (0x10) plus a "key" field of B_PRINT_KEY (0x0e). */
bool map_haiku_key(const char* bytes, int32 numBytes, BMessage* message,
	unsigned* keycode, unsigned* state)
{
	unsigned code = 0;
	unsigned st = 0;
	int32 raw = 0;
	int32 mods = 0;
	unsigned char ch = 0;
	if (message != NULL) {
		message->FindInt32("key", &raw);
		message->FindInt32("modifiers", &mods);
	}
	if ((mods & 0x1) != 0)
		st |= 1;
	if ((mods & 0x4) != 0)
		st |= 4;
	if ((mods & 0x40) != 0)
		st |= 8;
	if ((mods & 0x2) != 0)
		st |= 64;
	if (numBytes >= 1 && bytes != NULL)
		ch = static_cast<unsigned char>(bytes[0]);
	if (ch == 0x10) {
		if (raw >= 0x02 && raw <= 0x0b)
			code = 67 + static_cast<unsigned>(raw - 0x02);
		else if (raw == 0x0c)
			code = 95;
		else if (raw == 0x0d)
			code = 96;
		else if (raw == 0x0e)
			code = 107;
		else if (raw == 0x0f)
			code = 78;
		else if (raw == 0x10)
			code = 127;
	} else if (ch == 0x08) {
		code = 22;
	} else if (ch == 0x09) {
		code = 23;
	} else if (ch == 0x0a || ch == 0x0d) {
		code = 36;
	} else if (ch == 0x1b) {
		code = 9;
	} else if (ch == 0x1c) {
		code = 113;
	} else if (ch == 0x1d) {
		code = 114;
	} else if (ch == 0x1e) {
		code = 111;
	} else if (ch == 0x1f) {
		code = 116;
	} else if (ch == 0x7f) {
		code = 119;
	} else if (ch >= 'a' && ch <= 'z') {
		code = letter_keycode(ch);
	} else if (ch >= 'A' && ch <= 'Z') {
		st |= 1;
		code = letter_keycode(static_cast<unsigned char>(ch - 'A' + 'a'));
	} else {
		code = symbol_keycode(ch, &st);
	}
	*keycode = code;
	*state = st;
	return code != 0;
}

void post_key(DisplayImpl* impl, Slot* slot, int type, unsigned keycode,
	unsigned state)
{
	long mask = type == KeyPress ? KeyPressMask : KeyReleaseMask;
	if (!wants(slot, mask) || keycode == 0)
		return;
	XEvent event;
	stamp_common(&event, impl, slot->id, type);
	event.xkey.root = 1;
	event.xkey.time = now_ms();
	event.xkey.keycode = keycode;
	event.xkey.state = state;
	event.xkey.same_screen = True;
	enqueue_event(impl, event);
}

Slot* find_slot(DisplayImpl* impl, Window id)
{
	std::unordered_map<Window, Slot*>::iterator it = impl->windows.find(id);
	if (it == impl->windows.end())
		return NULL;
	return it->second;
}

/* Caller holds impl->mu. */
void queue_expose(DisplayImpl* impl, Slot* slot, int x, int y, int w, int h)
{
	if (slot == NULL || w <= 0 || h <= 0 || !wants(slot, ExposureMask))
		return;
	XEvent expose;
	stamp_common(&expose, impl, slot->id, Expose);
	expose.xexpose.x = x;
	expose.xexpose.y = y;
	expose.xexpose.width = w;
	expose.xexpose.height = h;
	expose.xexpose.count = 0;
	enqueue_event(impl, expose);
}

void post_expose(DisplayImpl* impl, XWindowId id, int x, int y, int w, int h)
{
	if (impl == NULL)
		return;
	std::lock_guard<std::mutex> guard(impl->mu);
	queue_expose(impl, find_slot(impl, id), x, y, w, h);
}

/* GTK freezes a toplevel after XMoveResizeWindow and paints only when
 * the matching ConfigureNotify arrives. Haiku skips FrameResized when
 * the size is unchanged, and FrameMoved drops the event if the slot
 * was already stored, so a saved window size never replies. */
void post_configure(DisplayImpl* impl, Window id, int x, int y, int w, int h,
	int override_redirect)
{
	if (impl == NULL || w <= 0 || h <= 0)
		return;
	XEvent event;
	stamp_common(&event, impl, id, ConfigureNotify);
	event.xconfigure.event = id;
	event.xconfigure.window = id;
	event.xconfigure.x = x;
	event.xconfigure.y = y;
	event.xconfigure.width = w;
	event.xconfigure.height = h;
	event.xconfigure.override_redirect = override_redirect;
	fprintf(stderr, "kanso x11: configure %lu %d,%d %dx%d\n",
		static_cast<unsigned long>(id), x, y, w, h);
	post_event(impl, event);
}

/* Button faces are drawn on the parent. GTK still creates an input-only
 * child for the click. The event has to land on that child or the button
 * ignores it. */
Slot* hit_window(DisplayImpl* impl, Slot* top, int x, int y, int* local_x,
	int* local_y)
{
	Slot* here = top;
	int hx = x;
	int hy = y;
	for (;;) {
		Slot* best = NULL;
		int best_stack = -1;
		int best_x = 0;
		int best_y = 0;
		std::unordered_map<Window, Slot*>::iterator it;
		for (it = impl->windows.begin(); it != impl->windows.end(); ++it) {
			Slot* child = it->second;
			if (child->parent != here->id || !child->mapped)
				continue;
			int cx = hx - child->x;
			int cy = hy - child->y;
			if (cx < 0 || cy < 0 || cx >= child->width || cy >= child->height)
				continue;
			if (best == NULL || child->stack >= best_stack) {
				best = child;
				best_stack = child->stack;
				best_x = cx;
				best_y = cy;
			}
		}
		if (best == NULL)
			break;
		here = best;
		hx = best_x;
		hy = best_y;
	}
	*local_x = hx;
	*local_y = hy;
	return here;
}

/* Direct child of parent that contains the parent-relative point.
 * Root is window 1; toplevels are stored with parent 0. The highest
 * stack wins, which is the last window we mapped or raised. */
Slot* top_child(DisplayImpl* impl, Window parent, int x, int y)
{
	bool root = parent == 0 || parent == 1;
	Slot* best = NULL;
	int best_stack = -1;
	std::unordered_map<Window, Slot*>::iterator it;
	for (it = impl->windows.begin(); it != impl->windows.end(); ++it) {
		Slot* child = it->second;
		if (!child->mapped)
			continue;
		if (root) {
			if (child->parent != 0)
				continue;
		} else if (child->parent != parent) {
			continue;
		}
		int cx = x - child->x;
		int cy = y - child->y;
		if (cx < 0 || cy < 0 || cx >= child->width || cy >= child->height)
			continue;
		if (best == NULL || child->stack >= best_stack) {
			best = child;
			best_stack = child->stack;
		}
	}
	return best;
}

/* A child that does not select the button mask must not swallow the
 * click. Real X walks up to a parent that does, and the coordinates
 * are then relative to that window. */
Slot* event_target(DisplayImpl* impl, Slot* hit, int* x, int* y, long mask)
{
	Slot* here = hit;
	while (here != NULL && !wants(here, mask)) {
		if (here->parent == 0)
			break;
		Slot* parent = find_slot(impl, here->parent);
		if (parent == NULL)
			break;
		*x += here->x;
		*y += here->y;
		here = parent;
	}
	return here;
}

void window_root(DisplayImpl* impl, Slot* slot, int local_x, int local_y,
	int* root_x, int* root_y)
{
	int x = local_x;
	int y = local_y;
	Slot* here = slot;
	while (here != NULL) {
		x += here->x;
		y += here->y;
		if (here->parent == 0)
			break;
		here = find_slot(impl, here->parent);
	}
	*root_x = x;
	*root_y = y;
}

void apply_chrome(Slot* slot)
{
	window_look look = B_TITLED_WINDOW_LOOK;
	window_feel feel = B_NORMAL_WINDOW_FEEL;
	uint32 flags = slot->window->Flags();
	if (slot->kind == kMenu) {
		/* Native menus use this feel (kits/interface/MenuWindow.cpp).
		 * It stays above this app and a normal window can still cover
		 * it. B_FLOATING_ALL_WINDOW_FEEL cannot be covered by Terminal.
		 * B_NO_BORDER leaves the client unpainted (solid black). Native
		 * menus are bordered, and the border sits outside the frame. */
		look = B_BORDERED_WINDOW_LOOK;
		feel = window_feel(1025);
		flags |= B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE
			| B_AVOID_FOCUS | B_WILL_ACCEPT_FIRST_CLICK | B_NOT_CLOSABLE;
		if (slot->window->View() != NULL)
			slot->window->View()->SetMenu(true);
	} else if (slot->kind == kEditor) {
		/* Floating-app feel leaves the client black: the server only
		 * shows it while a normal window of this app is front, and the
		 * view draws never reach the screen. Normal feel paints, the
		 * same as the editor and Audio/MIDI Setup. */
		look = B_TITLED_WINDOW_LOOK;
		feel = B_NORMAL_WINDOW_FEEL;
	} else {
		look = B_TITLED_WINDOW_LOOK;
		feel = B_NORMAL_WINDOW_FEEL;
	}
	slot->window->SetLook(look);
	slot->window->SetFeel(feel);
	slot->window->SetFlags(flags);
}

const char* kind_name(SlotKind kind)
{
	if (kind == kEditor)
		return "editor";
	if (kind == kMenu)
		return "menu";
	return "session";
}

/* Screen rectangle the decorator must stay inside, in inclusive pixels.
 * The deskbar is queried once. A failure leaves the full screen. */
bool work_area(int* left, int* top, int* right, int* bottom)
{
	BScreen screen;
	if (!screen.IsValid())
		return false;
	BRect desk = screen.Frame();
	*left = static_cast<int>(desk.left);
	*top = static_cast<int>(desk.top);
	*right = static_cast<int>(desk.right);
	*bottom = static_cast<int>(desk.bottom);
	static int cached = 0;
	static BRect bar(0, 0, -1, -1);
	if (cached == 0) {
		cached = 1;
		BRect got(0, 0, -1, -1);
		if (get_deskbar_frame(&got) == B_OK)
			bar = got;
	}
	if (!bar.IsValid())
		return *right > *left && *bottom > *top;
	int bar_w = static_cast<int>(bar.right - bar.left);
	int bar_h = static_cast<int>(bar.bottom - bar.top);
	int desk_w = *right - *left;
	int desk_h = *bottom - *top;
	if (bar_w > desk_w / 2) {
		if (bar.top <= *top + 2)
			*top = static_cast<int>(bar.bottom) + 1;
		else if (bar.bottom >= *bottom - 2)
			*bottom = static_cast<int>(bar.top) - 1;
	} else if (bar_h > desk_h / 2) {
		if (bar.left <= *left + 2)
			*left = static_cast<int>(bar.right) + 1;
		else if (bar.right >= *right - 2)
			*right = static_cast<int>(bar.left) - 1;
	}
	return *right > *left && *bottom > *top;
}

/* Pull a titled window fully on screen, including the tab that sits
 * above the client. Menus and tiny grab windows are left alone.
 * x,y,w,h are the client origin and pixel size. */
void fit_on_screen(ChromeWindow* window, int* x, int* y, int* w, int* h)
{
	if (window == NULL || x == NULL || y == NULL || w == NULL || h == NULL)
		return;
	if (*w < 64 || *h < 64)
		return;
	window_look look = window->Look();
	if (look == B_NO_BORDER_WINDOW_LOOK || look == B_BORDERED_WINDOW_LOOK)
		return;
	int sl = 0;
	int st = 0;
	int sr = 0;
	int sb = 0;
	if (!work_area(&sl, &st, &sr, &sb))
		return;
	int inset_l = 5;
	int inset_r = 5;
	int inset_b = 5;
	int inset_t = 26;
	BRect deco = window->DecoratorFrame();
	BRect client = window->Frame();
	int measured_l = static_cast<int>(client.left - deco.left);
	int measured_t = static_cast<int>(client.top - deco.top);
	int measured_r = static_cast<int>(deco.right - client.right);
	int measured_b = static_cast<int>(deco.bottom - client.bottom);
	if (measured_l >= 0 && measured_t > 0 && measured_r >= 0 && measured_b >= 0
		&& measured_t < 80 && measured_l < 40) {
		inset_l = measured_l;
		inset_t = measured_t;
		inset_r = measured_r;
		inset_b = measured_b;
	}
	int left = *x;
	int top = *y;
	int right = *x + *w - 1;
	int bottom = *y + *h - 1;
	int outer_l = left - inset_l;
	int outer_t = top - inset_t;
	int outer_r = right + inset_r;
	int outer_b = bottom + inset_b;
	int max_w = sr - sl;
	int max_h = sb - st;
	if (outer_r - outer_l > max_w)
		outer_r = outer_l + max_w;
	if (outer_b - outer_t > max_h)
		outer_b = outer_t + max_h;
	if (outer_l < sl) {
		int d = sl - outer_l;
		outer_l += d;
		outer_r += d;
	}
	if (outer_t < st) {
		int d = st - outer_t;
		outer_t += d;
		outer_b += d;
	}
	if (outer_r > sr) {
		int d = outer_r - sr;
		outer_l -= d;
		outer_r -= d;
	}
	if (outer_b > sb) {
		int d = outer_b - sb;
		outer_t -= d;
		outer_b -= d;
	}
	if (outer_l < sl)
		outer_l = sl;
	if (outer_t < st)
		outer_t = st;
	left = outer_l + inset_l;
	top = outer_t + inset_t;
	right = outer_r - inset_r;
	bottom = outer_b - inset_b;
	if (right < left + 63)
		right = left + 63;
	if (bottom < top + 63)
		bottom = top + 63;
	*x = left;
	*y = top;
	*w = right - left + 1;
	*h = bottom - top + 1;
}

void fill_bits(uint8* base, int bw, int bh, int stride, unsigned long pixel,
	int x, int y, int width, int height)
{
	if (base == NULL || width <= 0 || height <= 0)
		return;
	uint8 red = (pixel >> 16) & 0xff;
	uint8 green = (pixel >> 8) & 0xff;
	uint8 blue = pixel & 0xff;
	for (int row = 0; row < height; row++) {
		int dy = y + row;
		if (dy < 0 || dy >= bh)
			continue;
		uint8* dest = base + dy * stride;
		for (int col = 0; col < width; col++) {
			int dx = x + col;
			if (dx < 0 || dx >= bw)
				continue;
			uint8* p = dest + dx * 4;
			p[0] = blue;
			p[1] = green;
			p[2] = red;
			p[3] = 255;
		}
	}
}

void blit_bits(uint8* base, int bw, int bh, int stride, const uint8* src,
	int src_stride, int src_x, int src_y, int dest_x, int dest_y,
	int width, int height)
{
	if (base == NULL || src == NULL || width <= 0 || height <= 0)
		return;
	for (int row = 0; row < height; row++) {
		int dy = dest_y + row;
		int sy = src_y + row;
		if (dy < 0 || dy >= bh || sy < 0)
			continue;
		const uint8* srow = src + sy * src_stride + src_x * 4;
		uint8* drow = base + dy * stride + dest_x * 4;
		int cols = width;
		int dx = dest_x;
		if (dx < 0) {
			srow += (-dx) * 4;
			drow += (-dx) * 4;
			cols -= -dx;
			dx = 0;
		}
		if (dx + cols > bw)
			cols = bw - dx;
		if (cols > 0) {
			memcpy(drow, srow, static_cast<size_t>(cols) * 4);
			/* Cairo RGB24 leaves the unused byte at 0. Force it opaque
			 * so a later blend cannot treat the UI as transparent. */
			for (int col = 0; col < cols; col++)
				drow[col * 4 + 3] = 255;
		}
	}
}

void ChromeView::EnsureLocal(int width, int height)
{
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;
	int stride = width * 4;
	if (fLocalW == width && fLocalH == height
		&& static_cast<int>(fLocal.size()) == stride * height)
		return;
	std::vector<uint8> next(static_cast<size_t>(stride) * height);
	fill_bits(next.data(), width, height, stride,
		(32ul << 16) | (32ul << 8) | 36ul, 0, 0, width, height);
	if (!fLocal.empty()) {
		int copy_w = fLocalW < width ? fLocalW : width;
		int copy_h = fLocalH < height ? fLocalH : height;
		blit_bits(next.data(), width, height, stride, fLocal.data(),
			fLocalStride, 0, 0, 0, 0, copy_w, copy_h);
	} else if (fBitmap != NULL && fBitmap->Bits() != NULL) {
		int old_w = fBitmap->Bounds().IntegerWidth() + 1;
		int old_h = fBitmap->Bounds().IntegerHeight() + 1;
		int copy_w = old_w < width ? old_w : width;
		int copy_h = old_h < height ? old_h : height;
		blit_bits(next.data(), width, height, stride,
			static_cast<uint8*>(fBitmap->Bits()), fBitmap->BytesPerRow(),
			0, 0, 0, 0, copy_w, copy_h);
	}
	fLocal.swap(next);
	fLocalW = width;
	fLocalH = height;
	fLocalStride = stride;
}

uint8*
ChromeView::PixelBase(int* width, int* height, int* stride)
{
	if (fBitmap != NULL && fBitmap->Bits() != NULL) {
		*width = fBitmap->Bounds().IntegerWidth() + 1;
		*height = fBitmap->Bounds().IntegerHeight() + 1;
		*stride = fBitmap->BytesPerRow();
		return static_cast<uint8*>(fBitmap->Bits());
	}
	if (!fLocal.empty()) {
		*width = fLocalW;
		*height = fLocalH;
		*stride = fLocalStride;
		return fLocal.data();
	}
	return NULL;
}

void ChromeView::ReplaceBitmap(int width, int height)
{
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;
	BBitmap* next = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32);
	status_t init = next != NULL ? next->InitCheck() : B_NO_MEMORY;
	if (init != B_OK) {
		static int fails = 0;
		if (fails < 16) {
			fails++;
			fprintf(stderr, "kanso x11: bitmap %lu %dx%d init %ld\n",
				static_cast<unsigned long>(fId), width, height,
				static_cast<long>(init));
		}
		delete next;
		/* A failed server bitmap must not drop the window. Local
		 * pixels still reach the screen through the startup bitmap. */
		EnsureLocal(width, height);
		return;
	}
	/* New area matches the view color. The overlap keeps the pixels GTK
	 * already painted, so a resize does not blank the window. */
	fill_bits(static_cast<uint8*>(next->Bits()), width, height,
		next->BytesPerRow(), (32ul << 16) | (32ul << 8) | 36ul,
		0, 0, width, height);
	if (fBitmap != NULL) {
		if (fBitmap->Bits() != NULL) {
			int old_w = fBitmap->Bounds().IntegerWidth() + 1;
			int old_h = fBitmap->Bounds().IntegerHeight() + 1;
			int copy_w = old_w < width ? old_w : width;
			int copy_h = old_h < height ? old_h : height;
			blit_bits(static_cast<uint8*>(next->Bits()), width, height,
				next->BytesPerRow(), static_cast<uint8*>(fBitmap->Bits()),
				fBitmap->BytesPerRow(), 0, 0, 0, 0, copy_w, copy_h);
		}
		delete fBitmap;
		fBitmap = NULL;
	}
	if (!fLocal.empty()) {
		int copy_w = fLocalW < width ? fLocalW : width;
		int copy_h = fLocalH < height ? fLocalH : height;
		blit_bits(static_cast<uint8*>(next->Bits()), width, height,
			next->BytesPerRow(), fLocal.data(), fLocalStride,
			0, 0, 0, 0, copy_w, copy_h);
		fLocal.clear();
		fLocalW = 0;
		fLocalH = 0;
		fLocalStride = 0;
	}
	fBitmap = next;
	static int oks = 0;
	if (oks < 8) {
		oks++;
		fprintf(stderr, "kanso x11: bitmap %lu %dx%d init 0\n",
			static_cast<unsigned long>(fId), width, height);
	}
}

void ChromeView::SetCaption(const std::string& caption)
{
	/* The decorator already draws the title. Painting it again here
	 * stamps the session name across the menu and transport. */
	fCaption = caption;
}

void ChromeView::NoteDirty(int x, int y, int width, int height)
{
	if (width <= 0 || height <= 0)
		return;
	BRect neu(x, y, x + width - 1, y + height - 1);
	neu = neu & Bounds();
	if (!neu.IsValid())
		return;
	/* Invalidate immediately. Holding rects until XFlush left the
	 * editor's ConfigureNotify unprocessed and the client stayed blank. */
	Invalidate(neu);
}

static bool
rects_share_frame(const BRect& a, const BRect& b)
{
	/* Adjacent playhead copies (the line, then the restored waveform)
	 * are one strip. The clock sits well clear of that strip. */
	BRect grown = a;
	grown.InsetBy(-16, -16);
	return grown.Intersects(b);
}

void ChromeView::PresentDirty()
{
	if (fDirty.empty())
		return;
	std::vector<BRect> merged;
	merged.reserve(fDirty.size());
	for (size_t i = 0; i < fDirty.size(); ++i) {
		BRect neu = fDirty[i];
		size_t j = 0;
		for (; j < merged.size(); ++j) {
			if (!rects_share_frame(merged[j], neu))
				continue;
			merged[j] = merged[j] | neu;
			break;
		}
		if (j == merged.size())
			merged.push_back(neu);
	}
	bool grew = true;
	while (grew) {
		grew = false;
		for (size_t i = 0; i < merged.size(); ++i) {
			for (size_t j = i + 1; j < merged.size();) {
				if (!rects_share_frame(merged[i], merged[j])) {
					++j;
					continue;
				}
				merged[i] = merged[i] | merged[j];
				merged.erase(merged.begin()
					+ static_cast<std::ptrdiff_t>(j));
				grew = true;
			}
		}
	}
	fDirty.clear();
	if (fDisplay != NULL)
		fDisplay->dirty_views.fetch_sub(1, std::memory_order_relaxed);

	static int needle_log = 0;
	if (needle_log < 30) {
		for (size_t i = 0; i < merged.size(); ++i) {
			int w = static_cast<int>(merged[i].IntegerWidth()) + 1;
			int h = static_cast<int>(merged[i].IntegerHeight()) + 1;
			if (h < 200 || w > 80)
				continue;
			struct timespec ts;
			clock_gettime(CLOCK_MONOTONIC, &ts);
			long ms = static_cast<long>(ts.tv_sec * 1000
				+ ts.tv_nsec / 1000000);
			needle_log++;
			fprintf(stderr, "kanso x11: needle %lu %ldms %d,%d %dx%d\n",
				static_cast<unsigned long>(fId), ms,
				static_cast<int>(merged[i].left),
				static_cast<int>(merged[i].top), w, h);
			break;
		}
	}

	if (merged.size() == 1) {
		Invalidate(merged[0]);
		return;
	}
	BRegion region;
	for (size_t i = 0; i < merged.size(); ++i)
		region.Include(merged[i]);
	if (region.CountRects() > 0)
		Invalidate(&region);
}

void ChromeView::Fill(unsigned long pixel, int x, int y, int width, int height)
{
	int bw = 0;
	int bh = 0;
	int stride = 0;
	uint8* base = PixelBase(&bw, &bh, &stride);
	if (base == NULL) {
		int vw = static_cast<int>(Bounds().IntegerWidth()) + 1;
		int vh = static_cast<int>(Bounds().IntegerHeight()) + 1;
		if (vw < width)
			vw = width;
		if (vh < height)
			vh = height;
		ReplaceBitmap(vw, vh);
		base = PixelBase(&bw, &bh, &stride);
	}
	if (base == NULL)
		return;
	fill_bits(base, bw, bh, stride, pixel, x, y, width, height);
	fPaintSerial.fetch_add(1, std::memory_order_release);
	NoteDirty(x, y, width, height);
}

void ChromeView::Blit(const uint8* src, int src_stride, int src_x, int src_y,
	int dest_x, int dest_y, int width, int height)
{
	int bw = 0;
	int bh = 0;
	int stride = 0;
	uint8* base = PixelBase(&bw, &bh, &stride);
	if (base == NULL) {
		int vw = static_cast<int>(Bounds().IntegerWidth()) + 1;
		int vh = static_cast<int>(Bounds().IntegerHeight()) + 1;
		if (vw < dest_x + width)
			vw = dest_x + width;
		if (vh < dest_y + height)
			vh = dest_y + height;
		ReplaceBitmap(vw, vh);
		base = PixelBase(&bw, &bh, &stride);
	}
	if (base == NULL) {
		static int drops = 0;
		if (drops < 8) {
			drops++;
			fprintf(stderr, "kanso x11: blit drop %lu no bitmap\n",
				static_cast<unsigned long>(fId));
		}
		return;
	}
	blit_bits(base, bw, bh, stride, src, src_stride, src_x, src_y,
		dest_x, dest_y, width, height);
	fPaintSerial.fetch_add(1, std::memory_order_release);
	/* The bitmap is the back buffer. Presenting each copy showed the
	 * playhead erase and the new line as two frames, so the needle
	 * stepped. XFlush presents the whole frame at once. */
	NoteDirty(dest_x, dest_y, width, height);
}

static int gMenuDrawLog = 0;

/* One counter per drawable, not one cap for the whole process. The old
 * 80-line log filled up on the splash and never saw Add Track. */
enum {
	kTraceFill = 0,
	kTraceCopy = 1,
	kTracePut = 2,
	kTraceDraw = 3,
	kTraceOps = 4
};

struct PaintTrace {
	unsigned long id;
	int count[kTraceOps];
	bool used;
};

static const int kTraceSlots = 512;
static PaintTrace gTrace[kTraceSlots];
static std::mutex gTraceMu;
static int gTraceFull = 0;

static bool
trace_take(unsigned long id, int op)
{
	std::lock_guard<std::mutex> guard(gTraceMu);
	PaintTrace* slot = NULL;
	PaintTrace* empty = NULL;
	for (int i = 0; i < kTraceSlots; i++) {
		if (gTrace[i].used && gTrace[i].id == id) {
			slot = &gTrace[i];
			break;
		}
		if (!gTrace[i].used && empty == NULL)
			empty = &gTrace[i];
	}
	if (slot == NULL) {
		if (empty == NULL) {
			if (gTraceFull == 0) {
				gTraceFull = 1;
				fprintf(stderr,
					"kanso x11: winpaint table full, dropping id %lu op %d\n",
					id, op);
			}
			return false;
		}
		empty->used = true;
		empty->id = id;
		slot = empty;
	}
	/* Draw runs on every expose. Fill, copy, and put stay high enough
	 * that a dialog's later blit is still recorded after the splash. */
	int cap = op == kTraceDraw ? 8 : 96;
	if (slot->count[op] >= cap) {
		if (slot->count[op] == cap) {
			static const char* names[] = {
				"fill", "copy", "put", "draw"
			};
			fprintf(stderr, "kanso x11: winpaint cap %s %lu\n",
				names[op], id);
			slot->count[op]++;
		}
		return false;
	}
	slot->count[op]++;
	return true;
}

bool lock_window(ChromeWindow* window);

static void
bitmap_center(ChromeWindow* window, int* r, int* g, int* b)
{
	*r = -1;
	*g = -1;
	*b = -1;
	if (!lock_window(window)) {
		/* -2 is a failed lock. -1 is a locked window with no pixels. */
		*r = -2;
		*g = -2;
		*b = -2;
		return;
	}
	if (window->View() == NULL) {
		window->Unlock();
		return;
	}
	window->View()->SampleCenter(r, g, b);
	window->Unlock();
}

static void
log_winpaint(const char* op, int which, unsigned long id, int x, int y,
	int w, int h, int nonzero, const char* fate, ChromeWindow* window)
{
	if (!trace_take(id, which))
		return;
	int r = -1;
	int g = -1;
	int b = -1;
	if (window != NULL)
		bitmap_center(window, &r, &g, &b);
	fprintf(stderr,
		"kanso x11: winpaint %s %lu %d,%d %dx%d nz %d %s center %d,%d,%d\n",
		op, id, x, y, w, h, nonzero, fate, r, g, b);
}

/* Created while bitmap allocation still succeeds. Later popups copy
 * their pixels through this if their own BBitmap never comes up. */
static BBitmap* gSharedBitmap = NULL;
static std::mutex gSharedMu;

static BBitmap*
shared_bitmap(int width, int height)
{
	if (width < 1)
		width = 1;
	if (height < 1)
		height = 1;
	if (gSharedBitmap != NULL && gSharedBitmap->InitCheck() == B_OK) {
		int sw = gSharedBitmap->Bounds().IntegerWidth() + 1;
		int sh = gSharedBitmap->Bounds().IntegerHeight() + 1;
		if (sw >= width && sh >= height)
			return gSharedBitmap;
		delete gSharedBitmap;
		gSharedBitmap = NULL;
	}
	BBitmap* next = new BBitmap(BRect(0, 0, width - 1, height - 1), B_RGB32);
	status_t init = next != NULL ? next->InitCheck() : B_NO_MEMORY;
	if (init != B_OK) {
		fprintf(stderr, "kanso x11: shared bitmap %dx%d init %ld\n",
			width, height, static_cast<long>(init));
		delete next;
		return NULL;
	}
	fprintf(stderr, "kanso x11: shared bitmap %dx%d ok\n", width, height);
	gSharedBitmap = next;
	return gSharedBitmap;
}

void
warm_shared_bitmap()
{
	BScreen screen;
	int width = 1366;
	int height = 768;
	if (screen.IsValid()) {
		width = static_cast<int>(screen.Frame().IntegerWidth()) + 1;
		height = static_cast<int>(screen.Frame().IntegerHeight()) + 1;
	}
	std::lock_guard<std::mutex> guard(gSharedMu);
	shared_bitmap(width, height);
}

void ChromeView::SampleCenter(int* red, int* green, int* blue) const
{
	const uint8* base = NULL;
	int bw = 0;
	int bh = 0;
	int stride = 0;
	if (fBitmap != NULL && fBitmap->Bits() != NULL) {
		base = static_cast<const uint8*>(fBitmap->Bits());
		bw = fBitmap->Bounds().IntegerWidth() + 1;
		bh = fBitmap->Bounds().IntegerHeight() + 1;
		stride = fBitmap->BytesPerRow();
	} else if (!fLocal.empty()) {
		base = fLocal.data();
		bw = fLocalW;
		bh = fLocalH;
		stride = fLocalStride;
	}
	if (base == NULL || bw <= 0 || bh <= 0)
		return;
	int sx = bw / 2;
	int sy = bh / 2;
	const uint8* p = base + sy * stride + sx * 4;
	*red = p[2];
	*green = p[1];
	*blue = p[0];
}

void ChromeView::Draw(BRect update)
{
	/* Promote pixels captured while the server bitmap was missing.
	 * This runs on the window thread, which can still allocate one
	 * after the GTK thread's create has started failing. */
	if (fBitmap == NULL && !fLocal.empty())
		ReplaceBitmap(fLocalW, fLocalH);
	if (fBitmap != NULL) {
		BRect src = update & fBitmap->Bounds();
		if (src.IsValid()) {
			/* Menu clients were staying RGB(0,0,0) even when this
			 * bitmap held the gray menu. Paint the view color first
			 * so a dropped bitmap blit cannot leave the plate black.
			 * The editor must not do that: the fill is the flicker
			 * on every playhead strip. */
			if (fIsMenu) {
				SetHighColor(32, 32, 36);
				FillRect(src);
			}
			DrawBitmap(fBitmap, src, src);
		}
		if (fBitmap != NULL) {
			int bw = fBitmap->Bounds().IntegerWidth() + 1;
			int bh = fBitmap->Bounds().IntegerHeight() + 1;
			log_winpaint("draw", kTraceDraw,
				static_cast<unsigned long>(fId),
				static_cast<int>(update.left),
				static_cast<int>(update.top), bw, bh, 1, "view",
				static_cast<ChromeWindow*>(Window()));
		}
		if (fIsMenu && fBitmap != NULL && fBitmap->Bits() != NULL
			&& gMenuDrawLog < 12) {
			gMenuDrawLog++;
			int bw = fBitmap->Bounds().IntegerWidth() + 1;
			int bh = fBitmap->Bounds().IntegerHeight() + 1;
			int sx = bw / 2;
			int sy = bh / 2;
			const uint8* p = static_cast<const uint8*>(fBitmap->Bits())
				+ sy * fBitmap->BytesPerRow() + sx * 4;
			fprintf(stderr,
				"kanso x11: menu-draw %lu %dx%d center %u,%u,%u\n",
				static_cast<unsigned long>(fId), bw, bh,
				p[2], p[1], p[0]);
		}
	} else if (!fLocal.empty()) {
		std::lock_guard<std::mutex> guard(gSharedMu);
		BBitmap* shared = shared_bitmap(fLocalW, fLocalH);
		BRect src(0, 0, fLocalW - 1, fLocalH - 1);
		if (shared != NULL && shared->Bits() != NULL && src.IsValid()) {
			int sw = shared->Bounds().IntegerWidth() + 1;
			int sh = shared->Bounds().IntegerHeight() + 1;
			blit_bits(static_cast<uint8*>(shared->Bits()), sw, sh,
				shared->BytesPerRow(), fLocal.data(), fLocalStride,
				0, 0, 0, 0, fLocalW, fLocalH);
			SetHighColor(32, 32, 36);
			FillRect(update & src);
			DrawBitmap(shared, src, src);
		} else {
			SetHighColor(32, 32, 36);
			FillRect(update);
		}
		log_winpaint("draw", kTraceDraw,
			static_cast<unsigned long>(fId),
			static_cast<int>(update.left),
			static_cast<int>(update.top), fLocalW, fLocalH, 1, "local",
			static_cast<ChromeWindow*>(Window()));
	} else {
		SetHighColor(32, 32, 36);
		FillRect(update);
		log_winpaint("draw", kTraceDraw,
			static_cast<unsigned long>(fId),
			static_cast<int>(update.left),
			static_cast<int>(update.top),
			static_cast<int>(update.IntegerWidth()) + 1,
			static_cast<int>(update.IntegerHeight()) + 1,
			0, "empty", static_cast<ChromeWindow*>(Window()));
	}
	/* A client paint just updated the bitmap. Showing it is enough.
	 * A server damage (another window dragged across) has the same
	 * serial: the front buffer was filled with the view color, so ask
	 * GTK to repaint that rectangle back into the bitmap. */
	uint32 serial = fPaintSerial.load(std::memory_order_acquire);
	if (serial != fSeenSerial) {
		fSeenSerial = serial;
		fExposePending = false;
		return;
	}
	if (fExposePending)
		return;
	fExposePending = true;
	int x = static_cast<int>(update.left);
	int y = static_cast<int>(update.top);
	int w = static_cast<int>(update.IntegerWidth()) + 1;
	int h = static_cast<int>(update.IntegerHeight()) + 1;
	post_expose(fDisplay, fId, x, y, w, h);
}

void ChromeView::MouseDown(BPoint where)
{
	int32 buttons = 0;
	BMessage* message = Window()->CurrentMessage();
	if (message != NULL)
		message->FindInt32("buttons", &buttons);
	int button = Button1;
	if ((buttons & B_SECONDARY_MOUSE_BUTTON) != 0)
		button = Button3;
	else if ((buttons & B_TERTIARY_MOUSE_BUTTON) != 0)
		button = Button2;
	std::lock_guard<std::mutex> guard(fDisplay->mu);
	Slot* slot = find_slot(fDisplay, fId);
	if (slot == NULL)
		return;
	int local_x = 0;
	int local_y = 0;
	Slot* hit = hit_window(fDisplay, slot, static_cast<int>(where.x),
		static_cast<int>(where.y), &local_x, &local_y);
	int tx = local_x;
	int ty = local_y;
	Slot* target = event_target(fDisplay, hit, &tx, &ty, ButtonPressMask);
	fprintf(stderr,
		"kanso x11: click top %lu hit %lu target %lu local %d,%d "
		"at %d,%d %dx%d in %d mask %lx\n",
		static_cast<unsigned long>(slot->id),
		hit != NULL ? static_cast<unsigned long>(hit->id) : 0UL,
		target != NULL ? static_cast<unsigned long>(target->id) : 0UL,
		tx, ty,
		hit != NULL ? hit->x : -1, hit != NULL ? hit->y : -1,
		hit != NULL ? hit->width : 0, hit != NULL ? hit->height : 0,
		hit != NULL && hit->input_only ? 1 : 0,
		target != NULL ? target->event_mask : 0L);
	/* A Leave here clears GDK's toplevel_under_pointer. The Enter that
	 * used to follow it was discarded by XSync, so the press arrived
	 * with no window under the pointer and the click was dropped.
	 * The Enter stays: it is what arms GtkButton. */
	if (target != NULL && wants(target, EnterWindowMask))
		post_crossing(fDisplay, target, EnterNotify, tx, ty);
	/* This window took the hit, so a later query must report it above
	 * an older sibling that still contains the same screen point. */
	if (slot->parent == 0)
		slot->stack = ++fDisplay->stack_seq;
	post_button(fDisplay, target, ButtonPress, BPoint(tx, ty), button);
}

void ChromeView::MouseUp(BPoint where)
{
	std::lock_guard<std::mutex> guard(fDisplay->mu);
	Slot* slot = find_slot(fDisplay, fId);
	if (slot == NULL)
		return;
	int local_x = 0;
	int local_y = 0;
	Slot* hit = hit_window(fDisplay, slot, static_cast<int>(where.x),
		static_cast<int>(where.y), &local_x, &local_y);
	int tx = local_x;
	int ty = local_y;
	Slot* target = event_target(fDisplay, hit, &tx, &ty, ButtonReleaseMask);
	post_button(fDisplay, target, ButtonRelease, BPoint(tx, ty), Button1);
}

void ChromeView::MouseMoved(BPoint where, uint32 transit, const BMessage* message)
{
	(void)message;
	std::lock_guard<std::mutex> guard(fDisplay->mu);
	Slot* slot = find_slot(fDisplay, fId);
	if (slot == NULL)
		return;
	int x = static_cast<int>(where.x);
	int y = static_cast<int>(where.y);
	/* Outside events belong to a window the pointer has left. Writing
	 * them into gPointer would make the next query lie. */
	if (transit == B_INSIDE_VIEW || transit == B_ENTERED_VIEW) {
		int root_x = 0;
		int root_y = 0;
		window_root(fDisplay, slot, x, y, &root_x, &root_y);
		gPointer.root_x = root_x;
		gPointer.root_y = root_y;
	}
	if (transit == B_ENTERED_VIEW && wants(slot, EnterWindowMask))
		post_crossing(fDisplay, slot, EnterNotify, x, y);
	else if (transit == B_EXITED_VIEW && wants(slot, LeaveWindowMask))
		post_crossing(fDisplay, slot, LeaveNotify, x, y);
	if (!wants(slot, PointerMotionMask))
		return;
	if (transit != B_INSIDE_VIEW && transit != B_ENTERED_VIEW)
		return;
	XEvent event;
	stamp_common(&event, fDisplay, fId, MotionNotify);
	event.xmotion.root = 1;
	event.xmotion.time = now_ms();
	event.xmotion.x = x;
	event.xmotion.y = y;
	int root_x = 0;
	int root_y = 0;
	window_root(fDisplay, slot, x, y, &root_x, &root_y);
	event.xmotion.x_root = root_x;
	event.xmotion.y_root = root_y;
	event.xmotion.state = gPointer.mask;
	event.xmotion.same_screen = True;
	enqueue_event(fDisplay, event);
}

void ChromeView::KeyDown(const char* bytes, int32 numBytes)
{
	BMessage* message = Window() != NULL ? Window()->CurrentMessage() : NULL;
	unsigned keycode = 0;
	unsigned state = 0;
	if (!map_haiku_key(bytes, numBytes, message, &keycode, &state))
		return;
	std::lock_guard<std::mutex> guard(fDisplay->mu);
	Slot* slot = find_slot(fDisplay, fId);
	if (slot == NULL)
		return;
	post_key(fDisplay, slot, KeyPress, keycode, state);
}

void ChromeView::KeyUp(const char* bytes, int32 numBytes)
{
	BMessage* message = Window() != NULL ? Window()->CurrentMessage() : NULL;
	unsigned keycode = 0;
	unsigned state = 0;
	if (!map_haiku_key(bytes, numBytes, message, &keycode, &state))
		return;
	std::lock_guard<std::mutex> guard(fDisplay->mu);
	Slot* slot = find_slot(fDisplay, fId);
	if (slot == NULL)
		return;
	post_key(fDisplay, slot, KeyRelease, keycode, state);
}

void ChromeView::FrameResized(float width, float height)
{
	int w = static_cast<int>(width) + 1;
	int h = static_cast<int>(height) + 1;
	ReplaceBitmap(w, h);
	std::lock_guard<std::mutex> guard(fDisplay->mu);
	Slot* slot = find_slot(fDisplay, fId);
	if (slot == NULL)
		return;
	slot->width = w;
	slot->height = h;
	if (wants(slot, StructureNotifyMask)) {
		XEvent event;
		stamp_common(&event, fDisplay, fId, ConfigureNotify);
		/* xany.window is xconfigure.event. GDK looks up
		 * xconfigure.window and drops the event when it is 0. */
		event.xconfigure.event = fId;
		event.xconfigure.window = fId;
		event.xconfigure.x = slot->x;
		event.xconfigure.y = slot->y;
		event.xconfigure.width = w;
		event.xconfigure.height = h;
		event.xconfigure.override_redirect = slot->kind == kMenu;
		enqueue_event(fDisplay, event);
	}
	queue_expose(fDisplay, slot, 0, 0, w, h);
	fExposePending = true;
	Invalidate();
}

void ChromeWindow::FrameMoved(BPoint origin)
{
	std::lock_guard<std::mutex> guard(fDisplay->mu);
	Slot* slot = find_slot(fDisplay, fId);
	if (slot == NULL)
		return;
	int x = static_cast<int>(origin.x);
	int y = static_cast<int>(origin.y);
	if (slot->x == x && slot->y == y)
		return;
	slot->x = x;
	slot->y = y;
	if (!wants(slot, StructureNotifyMask))
		return;
	XEvent event;
	stamp_common(&event, fDisplay, fId, ConfigureNotify);
	event.xconfigure.event = fId;
	event.xconfigure.window = fId;
	event.xconfigure.x = x;
	event.xconfigure.y = y;
	event.xconfigure.width = slot->width;
	event.xconfigure.height = slot->height;
	event.xconfigure.override_redirect = slot->kind == kMenu;
	enqueue_event(fDisplay, event);
}

bool ChromeWindow::QuitRequested()
{
	bool hide = false;
	{
		std::lock_guard<std::mutex> guard(fDisplay->mu);
		Slot* slot = find_slot(fDisplay, fId);
		if (slot == NULL)
			return true;
		Atom protocols = 0;
		Atom destroy = 0;
		std::unordered_map<std::string, Atom>::iterator proto
			= fDisplay->atoms.find("WM_PROTOCOLS");
		std::unordered_map<std::string, Atom>::iterator del
			= fDisplay->atoms.find("WM_DELETE_WINDOW");
		if (proto != fDisplay->atoms.end())
			protocols = proto->second;
		if (del != fDisplay->atoms.end())
			destroy = del->second;
		bool listed = false;
		for (size_t i = 0; i < slot->protocols.size(); i++) {
			if (slot->protocols[i] == destroy && destroy != 0)
				listed = true;
		}
		fprintf(stderr,
			"kanso x11: close %lu protocols %zu delete-listed %d "
			"proto %lu delete %lu\n",
			static_cast<unsigned long>(fId), slot->protocols.size(),
			listed ? 1 : 0, static_cast<unsigned long>(protocols),
			static_cast<unsigned long>(destroy));
		/* Send WM_DELETE and leave the window up. Hiding it here makes
		 * the Unsaved Session dialog a floating child of a hidden
		 * window, so the dialog stays black and quit never finishes.
		 * GTK withdraws the window itself when it really closes. */
		if (destroy != 0 && protocols != 0
			&& (slot->protocols.empty() || listed)) {
			XEvent event;
			stamp_common(&event, fDisplay, fId, ClientMessage);
			event.xclient.message_type = protocols;
			event.xclient.format = 32;
			event.xclient.data.l[0] = static_cast<long>(destroy);
			enqueue_event(fDisplay, event);
			hide = false;
		} else {
			hide = true;
		}
	}
	if (hide && !IsHidden()) {
		fprintf(stderr, "kanso x11: close-hide %lu\n",
			static_cast<unsigned long>(fId));
		Hide();
	}
	return false;
}

void ChromeWindow::MessageReceived(BMessage* message)
{
	/* Hide() from the GTK thread returns and leaves the pixels up.
	 * Audio/MIDI Setup stayed over the editor for that reason. */
	if (message->what == 'Khid') {
		/* XMapWindow is not a counter. GTK maps some dialogs twice
		 * and unmaps once. One Hide() then leaves the show count at
		 * zero, IsHidden() stays false, and the popup will not go
		 * away. Hide until the count says hidden. */
		int steps = 0;
		while (!IsHidden() && steps < 8) {
			Hide();
			steps++;
		}
		fprintf(stderr, "kanso x11: thread-hide %lu hidden %d steps %d\n",
			static_cast<unsigned long>(fId), IsHidden() ? 1 : 0, steps);
		return;
	}
	if (message->what == 'Kdrw') {
		if (View() != NULL)
			View()->Invalidate();
		return;
	}
	BWindow::MessageReceived(message);
}

void ChromeWindow::DispatchMessage(BMessage* message, BHandler* target)
{
	if (message != NULL && message->what == '_UPD' && !fLoggedUpdate) {
		fLoggedUpdate = true;
		BBitmap* bitmap = View() != NULL ? View()->Bitmap() : NULL;
		fprintf(stderr, "kanso x11: update %lu bitmap %p\n",
			static_cast<unsigned long>(fId), bitmap);
	}
	BWindow::DispatchMessage(message, target);
}

bool lock_window(ChromeWindow* window)
{
	return window != NULL && window->Lock();
}

void note_atom(DisplayImpl* impl, const char* name, Atom atom)
{
	impl->atoms[name] = atom;
	if (impl->atom_names.size() <= static_cast<size_t>(atom))
		impl->atom_names.resize(static_cast<size_t>(atom) + 1);
	impl->atom_names[atom] = name;
}

/* XA_PRIMARY .. XA_WM_TRANSIENT_FOR. Ids must match Xatom.h because GDK
 * converts an X atom below 69 without calling XGetAtomName. */
void seed_atoms(DisplayImpl* impl)
{
	static const char* names[] = {
		"PRIMARY", "SECONDARY", "ARC", "ATOM", "BITMAP", "CARDINAL",
		"COLORMAP", "CURSOR", "CUT_BUFFER0", "CUT_BUFFER1", "CUT_BUFFER2",
		"CUT_BUFFER3", "CUT_BUFFER4", "CUT_BUFFER5", "CUT_BUFFER6",
		"CUT_BUFFER7", "DRAWABLE", "FONT", "INTEGER", "PIXMAP", "POINT",
		"RECTANGLE", "RESOURCE_MANAGER", "RGB_COLOR_MAP", "RGB_BEST_MAP",
		"RGB_BLUE_MAP", "RGB_DEFAULT_MAP", "RGB_GRAY_MAP", "RGB_GREEN_MAP",
		"RGB_RED_MAP", "STRING", "VISUALID", "WINDOW", "WM_COMMAND",
		"WM_HINTS", "WM_CLIENT_MACHINE", "WM_ICON_NAME", "WM_ICON_SIZE",
		"WM_NAME", "WM_NORMAL_HINTS", "WM_SIZE_HINTS", "WM_ZOOM_HINTS",
		"MIN_SPACE", "NORM_SPACE", "MAX_SPACE", "END_SPACE",
		"SUPERSCRIPT_X", "SUPERSCRIPT_Y", "SUBSCRIPT_X", "SUBSCRIPT_Y",
		"UNDERLINE_POSITION", "UNDERLINE_THICKNESS", "STRIKEOUT_ASCENT",
		"STRIKEOUT_DESCENT", "ITALIC_ANGLE", "X_HEIGHT", "QUAD_WIDTH",
		"WEIGHT", "POINT_SIZE", "RESOLUTION", "COPYRIGHT", "NOTICE",
		"FONT_NAME", "FAMILY_NAME", "FULL_NAME", "CAP_HEIGHT", "WM_CLASS",
		"WM_TRANSIENT_FOR"
	};
	for (int i = 0; i < 68; i++)
		note_atom(impl, names[i], static_cast<Atom>(i + 1));
	impl->next_atom = 69;
}

}

extern "C" int32
kanso_x11_pump_app(void* arg)
{
	BApplication* app = static_cast<BApplication*>(arg);
	/* The client thread owns the construction lock. Taking it here moves
	 * the application looper off the thread that will block in XNextEvent. */
	if (app != NULL && app->Lock())
		app->Run();
	return 0;
}

Display* XOpenDisplay(const char* name)
{
	(void)name;
	if (gDisplay != NULL)
		return as_display(gDisplay);
	DisplayImpl* impl = new DisplayImpl();
	impl->app = NULL;
	impl->own_app = false;
	impl->next_id = 2;
	seed_atoms(impl);
	impl->stack_seq = 0;
	impl->serial = 0;
	impl->closing = false;
	impl->pump = -1;
	memset(&impl->visual, 0, sizeof(impl->visual));
	memset(&impl->screen_dummy, 0, sizeof(impl->screen_dummy));
	if (be_app == NULL) {
		impl->app = new BApplication("application/x-vnd.kanso-ardour");
		impl->own_app = true;
		if (impl->app->InitCheck() != B_OK) {
			fprintf(stderr, "kanso x11: application init %s\n",
				strerror(impl->app->InitCheck()));
			delete impl;
			return NULL;
		}
		impl->pump = spawn_thread(kanso_x11_pump_app, "x11 app",
			B_NORMAL_PRIORITY, impl->app);
		if (impl->pump < 0) {
			fprintf(stderr, "kanso x11: app looper spawn failed\n");
			delete impl;
			return NULL;
		}
		resume_thread(impl->pump);
		/* Hand the construction lock to the looper thread. */
		impl->app->Unlock();
	} else {
		impl->app = be_app;
	}
	int width = 1280;
	int height = 720;
	BScreen desktop;
	if (desktop.IsValid()) {
		width = desktop.Frame().IntegerWidth() + 1;
		height = desktop.Frame().IntegerHeight() + 1;
	}
	int fds[2];
	fds[0] = -1;
	fds[1] = -1;
	if (pipe(fds) == 0) {
		fcntl(fds[0], F_SETFL, O_NONBLOCK);
		fcntl(fds[1], F_SETFL, O_NONBLOCK);
	}
	impl->wake_read = fds[0];
	impl->wake_write = fds[1];
	gHost = kanso_host_display(fds[0], width, height);
	if (gHost == NULL) {
		fprintf(stderr, "kanso x11: host display failed\n");
		if (fds[0] >= 0)
			close(fds[0]);
		if (fds[1] >= 0)
			close(fds[1]);
		delete impl;
		return NULL;
	}
	gDisplay = impl;
	/* One server bitmap while allocation still works. Popups that
	 * cannot allocate their own copy their pixels through this. */
	warm_shared_bitmap();
	return as_display(impl);
}

int XCloseDisplay(Display* display)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return 0;
	std::vector<ChromeWindow*> windows;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		impl->closing = true;
		for (std::unordered_map<Window, Slot*>::iterator it
			= impl->windows.begin(); it != impl->windows.end(); ++it) {
			windows.push_back(it->second->window);
			delete it->second;
		}
		impl->windows.clear();
		impl->cv.notify_all();
	}
	for (size_t i = 0; i < windows.size(); i++) {
		if (windows[i] != NULL && windows[i]->Lock())
			windows[i]->Quit();
	}
	if (impl->own_app && impl->pump >= 0 && impl->app != NULL) {
		impl->app->PostMessage(B_QUIT_REQUESTED);
		status_t status = B_OK;
		wait_for_thread(impl->pump, &status);
		impl->app = NULL;
	}
	if (impl->wake_read >= 0)
		close(impl->wake_read);
	if (impl->wake_write >= 0)
		close(impl->wake_write);
	if (gDisplay == impl)
		gDisplay = NULL;
	delete impl;
	return 0;
}

/* GTK draws a frame as many XCopyAreas, then XFlush from
 * gdk_window_process_all_updates. Presenting inside each copy showed
 * the playhead halfway through that frame. */
void present_dirty(DisplayImpl* impl)
{
	if (impl == NULL
		|| impl->dirty_views.load(std::memory_order_relaxed) == 0)
		return;
	std::vector<ChromeWindow*> windows;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		windows.reserve(impl->windows.size());
		for (std::unordered_map<Window, Slot*>::iterator it
			= impl->windows.begin(); it != impl->windows.end(); ++it) {
			if (it->second != NULL && it->second->window != NULL)
				windows.push_back(it->second->window);
		}
	}
	for (size_t i = 0; i < windows.size(); ++i) {
		ChromeWindow* window = windows[i];
		if (!lock_window(window))
			continue;
		if (window->View() != NULL)
			window->View()->PresentDirty();
		window->Unlock();
	}
}

int XFlush(Display* display)
{
	(void)display;
	return 1;
}

int XSync(Display* display, Bool discard)
{
	if (discard && display != NULL) {
		DisplayImpl* impl = as_impl(display);
		if (impl == NULL)
			return 1;
		std::lock_guard<std::mutex> guard(impl->mu);
		/* Discarding the whole queue dropped the button event that
		 * opened a dialog, and it can drop the delete and expose
		 * events this shim posts. Stale motion is the part that is
		 * safe to throw away. */
		std::deque<XEvent> keep;
		for (std::deque<XEvent>::iterator it = impl->queue.begin();
			it != impl->queue.end(); ++it) {
			int type = it->type;
			if (type == ButtonPress || type == ButtonRelease
				|| type == KeyPress || type == KeyRelease
				|| type == ClientMessage || type == Expose
				|| type == ConfigureNotify
				|| type == EnterNotify || type == LeaveNotify)
				keep.push_back(*it);
		}
		impl->queue.swap(keep);
	}
	return 1;
}

extern "C" int
XQueryPointer(Display* display, Window w, Window* root_return,
	Window* child_return, int* root_x_return, int* root_y_return,
	int* win_x_return, int* win_y_return, unsigned int* mask_return)
{
	/* GDK walks from the root by the returned child. None on the root
	 * makes window_at_pointer give up, so an ungrab cannot restore
	 * the toplevel under the pointer and the next click is dropped. */
	int rx = gPointer.root_x;
	int ry = gPointer.root_y;
	unsigned int mask = gPointer.mask;
	int ox = 0;
	int oy = 0;
	Window child = None;
	DisplayImpl* impl = as_impl(display);
	if (impl != NULL) {
		std::lock_guard<std::mutex> guard(impl->mu);
		rx = gPointer.root_x;
		ry = gPointer.root_y;
		mask = gPointer.mask;
		if (w != 0 && w != 1) {
			Slot* slot = find_slot(impl, w);
			if (slot != NULL)
				window_root(impl, slot, 0, 0, &ox, &oy);
		}
		Slot* kid = top_child(impl, w == 0 ? static_cast<Window>(1) : w,
			rx - ox, ry - oy);
		if (kid != NULL)
			child = kid->id;
	}
	if (root_return != NULL)
		*root_return = 1;
	if (child_return != NULL)
		*child_return = child;
	if (root_x_return != NULL)
		*root_x_return = rx;
	if (root_y_return != NULL)
		*root_y_return = ry;
	if (win_x_return != NULL)
		*win_x_return = rx - ox;
	if (win_y_return != NULL)
		*win_y_return = ry - oy;
	if (mask_return != NULL)
		*mask_return = mask;
	return True;
}

int XPending(Display* display)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return 0;
	std::lock_guard<std::mutex> guard(impl->mu);
	drain_wake(impl);
	return static_cast<int>(impl->queue.size());
}

int XNextEvent(Display* display, XEvent* event)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL || event == NULL)
		return BadRequest;
	/* Do not present here. Locking the window during event delivery
	 * reentered the server and the editor's first ConfigureNotify
	 * never produced a backing pixmap. XFlush is the frame boundary. */
	std::unique_lock<std::mutex> guard(impl->mu);
	while (impl->queue.empty() && !impl->closing)
		impl->cv.wait(guard);
	if (impl->queue.empty()) {
		memset(event, 0, sizeof(*event));
		return Success;
	}
	*event = impl->queue.front();
	impl->queue.pop_front();
	return Success;
}

int DefaultScreen(Display* display)
{
	(void)display;
	return 0;
}

Window RootWindow(Display* display, int screen)
{
	(void)display;
	(void)screen;
	return 1;
}

int DisplayWidth(Display* display, int screen)
{
	(void)display;
	(void)screen;
	BScreen desktop;
	if (!desktop.IsValid())
		return 1280;
	return desktop.Frame().IntegerWidth() + 1;
}

int DisplayHeight(Display* display, int screen)
{
	(void)display;
	(void)screen;
	BScreen desktop;
	if (!desktop.IsValid())
		return 720;
	return desktop.Frame().IntegerHeight() + 1;
}

int DefaultDepth(Display* display, int screen)
{
	(void)display;
	(void)screen;
	return 24;
}

Visual* DefaultVisual(Display* display, int screen)
{
	(void)screen;
	if (display == NULL)
		return NULL;
	return &as_impl(display)->visual;
}

Window kanso_x11_create(Display* display, int x, int y, unsigned width,
	unsigned height, int menu, int editor, Window transient)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL || width == 0 || height == 0)
		return None;
	Slot* slot = new Slot();
	slot->id = 0;
	slot->parent = 0;
	slot->window = NULL;
	slot->kind = menu ? kMenu : (editor ? kEditor : kSession);
	slot->transient_for = transient;
	slot->mapped = false;
	slot->input_only = false;
	slot->event_mask = kDefaultMask;
	slot->x = x;
	slot->y = y;
	slot->width = static_cast<int>(width);
	slot->height = static_cast<int>(height);
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		slot->id = impl->next_id++;
		slot->stack = ++impl->stack_seq;
	}
	BRect frame(x, y, x + static_cast<int>(width) - 1,
		y + static_cast<int>(height) - 1);
	/* Menus are born bordered, same as BMenuWindow. A no-border window
	 * keeps a black client: the decorator never draws and the view
	 * pixels never reach the screen. SetLook after the fact does not
	 * repair that. */
	window_look birth_look = menu
		? B_BORDERED_WINDOW_LOOK : B_TITLED_WINDOW_LOOK;
	window_feel birth_feel = menu ? window_feel(1025) : B_NORMAL_WINDOW_FEEL;
	uint32 birth_flags = 0;
	if (menu) {
		birth_flags = B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE
			| B_AVOID_FOCUS | B_WILL_ACCEPT_FIRST_CLICK | B_NOT_CLOSABLE;
	}
	ChromeWindow* window = new ChromeWindow(frame, "",
		birth_look, birth_feel, birth_flags, impl, slot->id);
	ChromeView* view = new ChromeView(
		BRect(0, 0, width - 1, height - 1), impl, slot->id);
	view->ReplaceBitmap(static_cast<int>(width), static_cast<int>(height));
	window->Adopt(view);
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		slot->window = window;
		impl->windows[slot->id] = slot;
	}
	/* Constructor left the looper locked. This Lock/Unlock pair is nested. */
	window->Lock();
	apply_chrome(slot);
	window->Unlock();
	return slot->id;
}

int XDestroyWindow(Display* display, Window window)
{
	return kanso_x11_destroy(display, window);
}

int kanso_x11_destroy(Display* display, Window id)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return BadWindow;
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		window = slot->window;
		slot->window = NULL;
		impl->windows.erase(id);
		delete slot;
	}
	if (window != NULL && window->Lock())
		window->Quit();
	return Success;
}

int kanso_x11_set_title(Display* display, Window id, const char* name)
{
	DisplayImpl* impl = as_impl(display);
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		slot->title = name != NULL ? name : "";
		window = slot->window;
	}
	if (!lock_window(window))
		return BadWindow;
	window->SetTitle(name != NULL ? name : "");
	if (window->View() != NULL)
		window->View()->SetCaption(name != NULL ? name : "");
	window->Unlock();
	return Success;
}

int XStoreName(Display* display, Window window, const char* name)
{
	return kanso_x11_set_title(display, window, name);
}

struct RawTextProp {
	unsigned char* value;
	Atom encoding;
	int format;
	unsigned long nitems;
};

extern "C" void
XSetWMName(Display* display, Window window, RawTextProp* prop)
{
	if (prop != NULL && prop->value != NULL)
		kanso_x11_set_title(display, window,
			reinterpret_cast<const char*>(prop->value));
}

extern "C" void
XSetWMProperties(Display* display, Window window, RawTextProp* window_name,
	RawTextProp* icon_name, char** argv, int argc, void* normal_hints,
	void* wm_hints, void* class_hints)
{
	(void)icon_name;
	(void)argv;
	(void)argc;
	(void)normal_hints;
	(void)wm_hints;
	(void)class_hints;
	if (window_name != NULL && window_name->value != NULL)
		kanso_x11_set_title(display, window,
			reinterpret_cast<const char*>(window_name->value));
}

extern "C" void
XmbSetWMProperties(Display* display, Window window, const char* window_name,
	const char* icon_name, char** argv, int argc, void* normal_hints,
	void* wm_hints, void* class_hints)
{
	(void)icon_name;
	(void)argv;
	(void)argc;
	(void)normal_hints;
	(void)wm_hints;
	(void)class_hints;
	if (window_name != NULL)
		kanso_x11_set_title(display, window, window_name);
}

extern "C" void
Xutf8SetWMProperties(Display* display, Window window, const char* window_name,
	const char* icon_name, char** argv, int argc, void* normal_hints,
	void* wm_hints, void* class_hints)
{
	(void)icon_name;
	(void)argv;
	(void)argc;
	(void)normal_hints;
	(void)wm_hints;
	(void)class_hints;
	if (window_name != NULL)
		kanso_x11_set_title(display, window, window_name);
}

int XMapWindow(Display* display, Window id)
{
	return kanso_x11_map(display, id);
}

int XMapRaised(Display* display, Window id)
{
	int status = kanso_x11_map(display, id);
	if (status != Success)
		return status;
	DisplayImpl* impl = as_impl(display);
	std::lock_guard<std::mutex> guard(impl->mu);
	Slot* slot = find_slot(impl, id);
	if (slot != NULL && slot->window == NULL)
		slot->stack = ++impl->stack_seq;
	return Success;
}

int XReparentWindow(Display* display, Window id, Window parent, int x, int y)
{
	DisplayImpl* impl = as_impl(display);
	std::lock_guard<std::mutex> guard(impl->mu);
	Slot* slot = find_slot(impl, id);
	if (slot == NULL || find_slot(impl, parent) == NULL)
		return BadWindow;
	fprintf(stderr,
		"kanso x11: reparent %lu parent %lu -> %lu at %d,%d\n",
		static_cast<unsigned long>(id),
		static_cast<unsigned long>(slot->parent),
		static_cast<unsigned long>(parent), x, y);
	slot->parent = parent;
	slot->x = x;
	slot->y = y;
	slot->stack = ++impl->stack_seq;
	return Success;
}

int kanso_x11_map(Display* display, Window id)
{
	DisplayImpl* impl = as_impl(display);
	ChromeWindow* window = NULL;
	Slot snapshot;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		slot->mapped = true;
		slot->stack = ++impl->stack_seq;
		window = slot->window;
		snapshot = *slot;
	}
	if (window == NULL) {
		XEvent expose;
		stamp_common(&expose, impl, id, Expose);
		expose.xexpose.width = snapshot.width;
		expose.xexpose.height = snapshot.height;
		post_event(impl, expose);
		return Success;
	}
	if (!lock_window(window))
		return BadWindow;
	if (snapshot.kind != kMenu) {
		int fx = snapshot.x;
		int fy = snapshot.y;
		int fw = snapshot.width;
		int fh = snapshot.height;
		fit_on_screen(window, &fx, &fy, &fw, &fh);
		if (fx != snapshot.x || fy != snapshot.y
			|| fw != snapshot.width || fh != snapshot.height) {
			fprintf(stderr,
				"kanso x11: fit %lu %d,%d %dx%d -> %d,%d %dx%d\n",
				static_cast<unsigned long>(id),
				snapshot.x, snapshot.y, snapshot.width, snapshot.height,
				fx, fy, fw, fh);
			window->MoveTo(fx, fy);
			window->ResizeTo(fw - 1, fh - 1);
			std::lock_guard<std::mutex> guard(impl->mu);
			Slot* slot = find_slot(impl, id);
			if (slot != NULL) {
				slot->x = fx;
				slot->y = fy;
				slot->width = fw;
				slot->height = fh;
			}
			snapshot.x = fx;
			snapshot.y = fy;
			snapshot.width = fw;
			snapshot.height = fh;
		}
	}
	/* A second map must not call Show() again. Show/Hide are a
	 * counter on this side and a single flag on the GTK side. */
	if (window->IsHidden())
		window->Show();
	else
		fprintf(stderr, "kanso x11: map already up %lu\n",
			static_cast<unsigned long>(id));
	if (window->View() != NULL)
		window->PostMessage('Kdrw');
	if (snapshot.kind != kMenu && window->View() != NULL)
		window->View()->MakeFocus(true);
	BRect shown = window->Frame();
	fprintf(stderr,
		"kanso x11: map %lu \"%s\" %s look %u feel %u thread %ld "
		"hidden %d frame %.0f,%.0f-%.0f,%.0f\n",
		static_cast<unsigned long>(id), snapshot.title.c_str(),
		kind_name(snapshot.kind),
		static_cast<unsigned>(window->Look()),
		static_cast<unsigned>(window->Feel()),
		static_cast<long>(window->Thread()),
		window->IsHidden() ? 1 : 0,
		shown.left, shown.top, shown.right, shown.bottom);
	/* Show() starts the looper with one Unlock. If the server link was
	 * dead, Run() never happened and this extra lock would stay held. */
	window->Unlock();
	if (window->Thread() < 0 && window->IsLocked())
		window->Unlock();
	if (snapshot.kind != kMenu && wants(&snapshot, StructureNotifyMask))
		post_configure(impl, id, snapshot.x, snapshot.y,
			snapshot.width, snapshot.height, 0);
	XEvent expose;
	stamp_common(&expose, impl, id, Expose);
	expose.xexpose.width = snapshot.width;
	expose.xexpose.height = snapshot.height;
	post_event(impl, expose);
	return Success;
}

static int hide_x_window(Display* display, Window id, const char* how)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return BadWindow;
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		slot->mapped = false;
		window = slot->window;
	}
	fprintf(stderr, "kanso x11: %s %lu\n", how,
		static_cast<unsigned long>(id));
	if (window == NULL)
		return Success;
	/* Queue the hide onto the window thread. A direct Hide() from
	 * GTK leaves the decorator and the client on screen. */
	window->PostMessage('Khid');
	return Success;
}

int XUnmapWindow(Display* display, Window id)
{
	return hide_x_window(display, id, "unmap");
}

/* GTK hides a toplevel with XWithdrawWindow, not XUnmapWindow. The stub
 * returned without hiding, so the decorator close left the dialog up. */
extern "C" int
XWithdrawWindow(Display* display, Window id, int screen)
{
	(void)screen;
	return hide_x_window(display, id, "withdraw");
}

int XMoveWindow(Display* display, Window id, int x, int y)
{
	return XMoveResizeWindow(display, id, x, y, 0, 0);
}

int XResizeWindow(Display* display, Window id, unsigned width, unsigned height)
{
	DisplayImpl* impl = as_impl(display);
	int x = 0;
	int y = 0;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		x = slot->x;
		y = slot->y;
	}
	return XMoveResizeWindow(display, id, x, y, width, height);
}

int XMoveResizeWindow(Display* display, Window id, int x, int y,
	unsigned width, unsigned height)
{
	DisplayImpl* impl = as_impl(display);
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		if (width == 0)
			width = static_cast<unsigned>(slot->width);
		if (height == 0)
			height = static_cast<unsigned>(slot->height);
		slot->x = x;
		slot->y = y;
		slot->width = static_cast<int>(width);
		slot->height = static_cast<int>(height);
		window = slot->window;
	}
	if (window == NULL)
		return Success;
	if (!lock_window(window))
		return BadWindow;
	bool menu = false;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		menu = slot != NULL && slot->kind == kMenu;
	}
	int fx = x;
	int fy = y;
	int fw = static_cast<int>(width);
	int fh = static_cast<int>(height);
	if (!menu)
		fit_on_screen(window, &fx, &fy, &fw, &fh);
	if (fx != x || fy != y || fw != static_cast<int>(width)
		|| fh != static_cast<int>(height)) {
		fprintf(stderr,
			"kanso x11: fit %lu %d,%d %dx%d -> %d,%d %dx%d\n",
			static_cast<unsigned long>(id), x, y,
			static_cast<int>(width), static_cast<int>(height),
			fx, fy, fw, fh);
		x = fx;
		y = fy;
		width = static_cast<unsigned>(fw);
		height = static_cast<unsigned>(fh);
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot != NULL) {
			slot->x = x;
			slot->y = y;
			slot->width = fw;
			slot->height = fh;
		}
	}
	window->MoveTo(x, y);
	window->ResizeTo(width - 1, height - 1);
	window->Unlock();
	bool tell = false;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		tell = slot != NULL && slot->kind != kMenu
			&& wants(slot, StructureNotifyMask);
		if (tell) {
			x = slot->x;
			y = slot->y;
			width = static_cast<unsigned>(slot->width);
			height = static_cast<unsigned>(slot->height);
		}
	}
	if (tell)
		post_configure(impl, id, x, y, static_cast<int>(width),
			static_cast<int>(height), 0);
	return Success;
}

#ifndef CWX
#define CWX (1 << 0)
#define CWY (1 << 1)
#define CWWidth (1 << 2)
#define CWHeight (1 << 3)
#endif

int XConfigureWindow(Display* display, Window id, unsigned value_mask,
	XWindowChanges* changes)
{
	if (changes == NULL)
		return BadValue;
	DisplayImpl* impl = as_impl(display);
	int x = 0;
	int y = 0;
	unsigned width = 0;
	unsigned height = 0;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		x = slot->x;
		y = slot->y;
		width = static_cast<unsigned>(slot->width);
		height = static_cast<unsigned>(slot->height);
	}
	if ((value_mask & CWX) != 0)
		x = changes->x;
	if ((value_mask & CWY) != 0)
		y = changes->y;
	if ((value_mask & CWWidth) != 0)
		width = static_cast<unsigned>(changes->width);
	if ((value_mask & CWHeight) != 0)
		height = static_cast<unsigned>(changes->height);
	if ((value_mask & (CWX | CWY | CWWidth | CWHeight)) == 0)
		return Success;
	return XMoveResizeWindow(display, id, x, y, width, height);
}

int XRaiseWindow(Display* display, Window id)
{
	DisplayImpl* impl = as_impl(display);
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		window = slot->window;
		slot->stack = ++impl->stack_seq;
	}
	if (window == NULL)
		return Success;
	if (!lock_window(window))
		return BadWindow;
	window->Activate(true);
	window->Unlock();
	return Success;
}

Window XCreateWindow(Display* display, Window parent, int x, int y,
	unsigned width, unsigned height, unsigned border_width, int depth,
	unsigned klass, Visual* visual, unsigned long valuemask,
	XSetWindowAttributes* attributes)
{
	(void)border_width;
	(void)depth;
	(void)visual;
	int menu = 0;
	if (attributes != NULL && (valuemask & CWOverrideRedirect) != 0
		&& attributes->override_redirect)
		menu = 1;
	Window id = None;
	/* Root is window 1. Any other parent is a widget window inside it.
	 * Input-only children are how GTK buttons receive clicks. */
	if (parent != 0 && parent != 1) {
		DisplayImpl* impl = as_impl(display);
		if (impl == NULL || width == 0 || height == 0) {
			fprintf(stderr, "kanso x11: child reject parent %lu %ux%u\n",
				static_cast<unsigned long>(parent), width, height);
			return None;
		}
		Slot* slot = new Slot();
		slot->window = NULL;
		slot->parent = parent;
		slot->kind = kSession;
		slot->transient_for = 0;
		slot->mapped = false;
		slot->input_only = klass == InputOnly;
		slot->event_mask = kDefaultMask;
		slot->x = x;
		slot->y = y;
		slot->width = static_cast<int>(width);
		slot->height = static_cast<int>(height);
		slot->title.clear();
		{
			std::lock_guard<std::mutex> guard(impl->mu);
			if (find_slot(impl, parent) == NULL) {
				fprintf(stderr, "kanso x11: child orphan parent %lu\n",
					static_cast<unsigned long>(parent));
				delete slot;
				return None;
			}
			slot->id = impl->next_id++;
			slot->stack = ++impl->stack_seq;
			impl->windows[slot->id] = slot;
			id = slot->id;
			fprintf(stderr,
				"kanso x11: child %lu parent %lu %d,%d %dx%d in %d\n",
				static_cast<unsigned long>(id),
				static_cast<unsigned long>(parent),
				slot->x, slot->y, slot->width, slot->height,
				slot->input_only ? 1 : 0);
		}
	} else {
		id = kanso_x11_create(display, x, y, width, height, menu, 0, None);
	}
	if (id == None)
		return None;
	if (attributes != NULL && (valuemask & CWEventMask) != 0)
		XSelectInput(display, id, attributes->event_mask);
	return id;
}

Window XCreateSimpleWindow(Display* display, Window parent, int x, int y,
	unsigned width, unsigned height, unsigned border_width,
	unsigned long border, unsigned long background)
{
	(void)border;
	Window id = XCreateWindow(display, parent, x, y, width, height,
		border_width, CopyFromParent, InputOutput, NULL, 0, NULL);
	if (id != None && background != 0)
		kanso_x11_fill(display, id, background, 0, 0, width, height);
	return id;
}

int XChangeWindowAttributes(Display* display, Window id,
	unsigned long valuemask, XSetWindowAttributes* attributes)
{
	if (attributes == NULL)
		return BadValue;
	DisplayImpl* impl = as_impl(display);
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		if ((valuemask & CWOverrideRedirect) != 0) {
			slot->kind = attributes->override_redirect ? kMenu : kSession;
			window = slot->window;
		}
		if ((valuemask & CWEventMask) != 0)
			slot->event_mask = attributes->event_mask;
	}
	if (window != NULL && lock_window(window)) {
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot != NULL)
			apply_chrome(slot);
		window->Unlock();
	}
	return Success;
}

int XSelectInput(Display* display, Window id, long event_mask)
{
	DisplayImpl* impl = as_impl(display);
	std::lock_guard<std::mutex> guard(impl->mu);
	Slot* slot = find_slot(impl, id);
	if (slot == NULL)
		return BadWindow;
	slot->event_mask = event_mask;
	return Success;
}

int XSetTransientForHint(Display* display, Window id, Window prop)
{
	DisplayImpl* impl = as_impl(display);
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadWindow;
		slot->transient_for = prop;
		if (slot->kind != kMenu)
			slot->kind = kEditor;
		window = slot->window;
	}
	if (lock_window(window)) {
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, id);
		if (slot != NULL)
			apply_chrome(slot);
		window->Unlock();
	}
	return Success;
}

void note_op(const char* what, unsigned long id, int a, int b);

/* GDK sets titles with XChangeProperty(WM_NAME / _NET_WM_NAME), not
 * XStoreName. The stub used to ignore the property, so the decorator
 * tab stayed blank. */
extern "C" int
XChangeProperty(Display* display, Window window, Atom property, Atom type,
	int format, int mode, const unsigned char* data, int nelements)
{
	(void)type;
	(void)mode;
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return BadWindow;
	std::string prop_name;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		std::unordered_map<std::string, Atom>::const_iterator it;
		for (it = impl->atoms.begin(); it != impl->atoms.end(); ++it) {
			if (it->second == property) {
				prop_name = it->first;
				break;
			}
		}
	}
	bool title_prop = prop_name == "WM_NAME" || prop_name == "_NET_WM_NAME"
		|| prop_name == "WM_ICON_NAME" || prop_name == "_NET_WM_ICON_NAME";
	if (title_prop) {
		if (data == NULL || nelements < 0 || format != 8)
			return BadValue;
		std::string title(reinterpret_cast<const char*>(data),
			static_cast<size_t>(nelements));
		while (!title.empty() && title.back() == '\0')
			title.pop_back();
		note_op("title", static_cast<unsigned long>(window),
			static_cast<int>(title.size()), 0);
		kanso_x11_set_title(display, window, title.c_str());
	}
	return 1;
}

Atom XInternAtom(Display* display, const char* name, Bool only_if_exists)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL || name == NULL)
		return None;
	std::lock_guard<std::mutex> guard(impl->mu);
	std::unordered_map<std::string, Atom>::iterator it = impl->atoms.find(name);
	if (it != impl->atoms.end())
		return it->second;
	if (only_if_exists)
		return None;
	Atom atom = impl->next_atom++;
	note_atom(impl, name, atom);
	return atom;
}

/* GDK turns ClientMessage atoms back into names. A NULL name here makes
 * the WM_PROTOCOLS filter miss, so the decorator close does nothing. */
extern "C" char*
XGetAtomName(Display* display, Atom atom)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return NULL;
	std::lock_guard<std::mutex> guard(impl->mu);
	if (atom >= impl->atom_names.size())
		return NULL;
	const std::string& found = impl->atom_names[atom];
	if (found.empty())
		return NULL;
	char* copy = static_cast<char*>(std::malloc(found.size() + 1));
	if (copy == NULL)
		return NULL;
	std::memcpy(copy, found.c_str(), found.size() + 1);
	return copy;
}

/* GDK precaches WM_DELETE_WINDOW through XInternAtoms. The stub left
 * those atoms unset, so the decorator close could not be turned into a
 * ClientMessage. */
extern "C" int
XInternAtoms(Display* display, char** names, int count, Bool only_if_exists,
	Atom* atoms_return)
{
	if (names == NULL || atoms_return == NULL || count < 0)
		return 0;
	for (int i = 0; i < count; i++)
		atoms_return[i] = XInternAtom(display, names[i], only_if_exists);
	return 1;
}

/* The stub returned 0 and left dest_x/dest_y untouched. GDK copies those
 * into gtk_menu_item_position_menu, so a menu was placed at a stack
 * leftover (y around 169450656) and then clamped to a negative height. */
extern "C" Bool
XTranslateCoordinates(Display* display, Window src_w, Window dest_w,
	int src_x, int src_y, int* dest_x_return, int* dest_y_return,
	Window* child_return)
{
	if (dest_x_return != NULL)
		*dest_x_return = 0;
	if (dest_y_return != NULL)
		*dest_y_return = 0;
	if (child_return != NULL)
		*child_return = None;

	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return False;

	int root_x = src_x;
	int root_y = src_y;
	int dest_x = 0;
	int dest_y = 0;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		if (src_w != 0 && src_w != 1) {
			Slot* src = find_slot(impl, src_w);
			if (src == NULL)
				return False;
			window_root(impl, src, src_x, src_y, &root_x, &root_y);
		}
		if (dest_w != 0 && dest_w != 1) {
			Slot* dest = find_slot(impl, dest_w);
			if (dest == NULL)
				return False;
			window_root(impl, dest, 0, 0, &dest_x, &dest_y);
		}
	}
	if (dest_x_return != NULL)
		*dest_x_return = root_x - dest_x;
	if (dest_y_return != NULL)
		*dest_y_return = root_y - dest_y;
	static int logged = 0;
	if (logged < 24) {
		logged++;
		fprintf(stderr,
			"kanso x11: translate %lu -> %lu %d,%d = %d,%d\n",
			static_cast<unsigned long>(src_w),
			static_cast<unsigned long>(dest_w),
			src_x, src_y,
			root_x - dest_x, root_y - dest_y);
	}
	return True;
}

/* Success is 0. The stub returned that without writing the outs, so
 * _NET_FRAME_EXTENTS looked like a real property and subtracted garbage.
 * An empty property keeps that branch off and gives XFree nothing. */
extern "C" int
XGetWindowProperty(Display* display, Window w, Atom property,
	long long_offset, long long_length, Bool delete_prop, Atom req_type,
	Atom* actual_type_return, int* actual_format_return,
	unsigned long* nitems_return, unsigned long* bytes_after_return,
	unsigned char** prop_return)
{
	(void)display;
	(void)w;
	(void)property;
	(void)long_offset;
	(void)long_length;
	(void)delete_prop;
	(void)req_type;
	if (actual_type_return != NULL)
		*actual_type_return = None;
	if (actual_format_return != NULL)
		*actual_format_return = 0;
	if (nitems_return != NULL)
		*nitems_return = 0;
	if (bytes_after_return != NULL)
		*bytes_after_return = 0;
	if (prop_return != NULL)
		*prop_return = NULL;
	return Success;
}

extern "C" Status
XGetWindowAttributes(Display* display, Window w, XWindowAttributes* attrs)
{
	if (attrs == NULL)
		return 0;
	memset(attrs, 0, sizeof(*attrs));
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return 0;
	/* visual must be non-NULL. GDK's colormap fallback dereferences it
	 * and then rejects a zero colormap. */
	attrs->visual = &impl->visual;
	attrs->root = 1;
	attrs->depth = 24;
	attrs->c_class = InputOutput;
	attrs->screen = NULL;
	attrs->map_state = IsUnmapped;
	if (w == 0 || w == 1) {
		attrs->width = DisplayWidth(display, 0);
		attrs->height = DisplayHeight(display, 0);
		attrs->map_state = IsViewable;
		return 1;
	}
	std::lock_guard<std::mutex> guard(impl->mu);
	Slot* slot = find_slot(impl, w);
	if (slot == NULL)
		return 0;
	attrs->x = slot->x;
	attrs->y = slot->y;
	attrs->width = slot->width;
	attrs->height = slot->height;
	attrs->your_event_mask = slot->event_mask;
	attrs->all_event_masks = slot->event_mask;
	attrs->override_redirect = slot->kind == kMenu ? True : False;
	attrs->map_state = slot->mapped ? IsViewable : IsUnmapped;
	if (slot->input_only)
		attrs->c_class = InputOnly;
	return 1;
}

Status XSetWMProtocols(Display* display, Window id, Atom* protocols, int count)
{
	DisplayImpl* impl = as_impl(display);
	std::lock_guard<std::mutex> guard(impl->mu);
	Slot* slot = find_slot(impl, id);
	if (slot == NULL)
		return 0;
	slot->protocols.clear();
	for (int i = 0; i < count; i++)
		slot->protocols.push_back(protocols[i]);
	return 1;
}

struct ClipRect {
	int x;
	int y;
	int w;
	int h;
};

struct GCImpl {
	unsigned long pixel = 0;
	bool clip = false;
	int clip_x = 0;
	int clip_y = 0;
	std::vector<ClipRect> rects;
};

/* Real XGCValues puts foreground at byte 16 on LP64. Cairo sets color
 * with XChangeGC, not XSetForeground. */
unsigned long gc_foreground(const void* values)
{
	unsigned long pixel = 0;
	if (values == NULL)
		return 0;
	memcpy(&pixel, static_cast<const uint8*>(values) + 16, sizeof pixel);
	return pixel;
}

template <typename Fn>
void paint_clipped(GCImpl* gc, int x, int y, int w, int h, Fn fn)
{
	if (w <= 0 || h <= 0)
		return;
	if (gc == NULL || !gc->clip) {
		fn(x, y, w, h);
		return;
	}
	for (size_t i = 0; i < gc->rects.size(); i++) {
		int rx = gc->rects[i].x + gc->clip_x;
		int ry = gc->rects[i].y + gc->clip_y;
		int x0 = std::max(x, rx);
		int y0 = std::max(y, ry);
		int x1 = std::min(x + w, rx + gc->rects[i].w);
		int y1 = std::min(y + h, ry + gc->rects[i].h);
		if (x1 > x0 && y1 > y0)
			fn(x0, y0, x1 - x0, y1 - y0);
	}
}

#ifndef GCForeground
#define GCForeground (1L << 2)
#endif

void note_op(const char* what, unsigned long id, int a, int b);

GC XCreateGC(Display* display, Drawable drawable, unsigned long valuemask,
	void* values)
{
	(void)display;
	(void)drawable;
	GCImpl* gc = new GCImpl();
	if (values != NULL && (valuemask & GCForeground) != 0)
		gc->pixel = gc_foreground(values);
	return reinterpret_cast<GC>(gc);
}

int XFreeGC(Display* display, GC gc)
{
	(void)display;
	delete reinterpret_cast<GCImpl*>(gc);
	return Success;
}

int XSetForeground(Display* display, GC gc, unsigned long pixel)
{
	(void)display;
	if (gc == NULL)
		return BadGC;
	reinterpret_cast<GCImpl*>(gc)->pixel = pixel;
	return Success;
}

static int gMenuPaintLog = 0;

static bool
bytes_all_zero(const uint8* data, size_t count)
{
	for (size_t i = 0; i < count; i++) {
		if (data[i] != 0)
			return false;
	}
	return true;
}

static void
log_menu_op(const char* what, unsigned long id, int w, int h, int nonzero)
{
	if (gMenuPaintLog >= 80)
		return;
	gMenuPaintLog++;
	fprintf(stderr, "kanso x11: menu-paint %s %lu %dx%d nz %d\n",
		what, id, w, h, nonzero);
}

int kanso_x11_fill(Display* display, Drawable id, unsigned long pixel,
	int x, int y, unsigned width, unsigned height)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return BadDrawable;
	ChromeWindow* window = NULL;
	bool menu = false;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		std::unordered_map<Pixmap, PixmapBits*>::iterator pix =
			impl->pixmaps.find(id);
		if (pix != impl->pixmaps.end()) {
			fill_bits(pix->second->bytes.data(), pix->second->width,
				pix->second->height, pix->second->stride, pixel,
				x, y, static_cast<int>(width), static_cast<int>(height));
			return Success;
		}
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadDrawable;
		window = slot->window;
		menu = slot->kind == kMenu && window != NULL;
	}
	/* A full black fill is an untouched backing pixmap landing on the
	 * window. It is what turns Add Existing Media, menus, and the
	 * editor client into a solid black plate. Leave the view color. */
	if (window != NULL && (pixel & 0xffffff) == 0 && x <= 0 && y <= 0) {
		log_menu_op("fill0", static_cast<unsigned long>(id),
			static_cast<int>(width), static_cast<int>(height), 0);
		log_winpaint("fill", kTraceFill, static_cast<unsigned long>(id),
			x, y, static_cast<int>(width), static_cast<int>(height),
			0, "skip", window);
		return Success;
	}
	if (window == NULL) {
		log_winpaint("fill", kTraceFill, static_cast<unsigned long>(id),
			x, y, static_cast<int>(width), static_cast<int>(height),
			(pixel & 0xffffff) == 0 ? 0 : 1, "child", NULL);
	}
	if (menu) {
		log_menu_op("fill", static_cast<unsigned long>(id),
			static_cast<int>(width), static_cast<int>(height), 1);
	}
	if (!lock_window(window) || window->View() == NULL)
		return BadWindow;
	window->View()->Fill(pixel, x, y, static_cast<int>(width),
		static_cast<int>(height));
	window->Unlock();
	log_winpaint("fill", kTraceFill, static_cast<unsigned long>(id),
		x, y, static_cast<int>(width), static_cast<int>(height),
		(pixel & 0xffffff) == 0 ? 0 : 1, "write", window);
	return Success;
}

int XFillRectangle(Display* display, Drawable drawable, GC gc,
	int x, int y, unsigned width, unsigned height)
{
	GCImpl* g = reinterpret_cast<GCImpl*>(gc);
	unsigned long pixel = g != NULL ? g->pixel : 0;
	note_op("fill", static_cast<unsigned long>(drawable),
		static_cast<int>(width), static_cast<int>(height));
	int wrote = Success;
	paint_clipped(g, x, y, static_cast<int>(width), static_cast<int>(height),
		[&](int cx, int cy, int cw, int ch) {
			wrote = kanso_x11_fill(display, drawable, pixel, cx, cy,
				static_cast<unsigned>(cw), static_cast<unsigned>(ch));
		});
	return wrote;
}

extern "C" int
XChangeGC(Display* display, GC gc, unsigned long mask, void* values)
{
	(void)display;
	if (gc == NULL)
		return BadGC;
	GCImpl* g = reinterpret_cast<GCImpl*>(gc);
	if (values != NULL && (mask & GCForeground) != 0)
		g->pixel = gc_foreground(values);
	return 1;
}

extern "C" int XDestroyImage(XImage* image);

extern "C" unsigned long
kanso_ximage_get_pixel(XImage* image, int x, int y)
{
	if (image == NULL || image->data == NULL || image->bytes_per_line <= 0)
		return 0;
	if (x < 0 || y < 0 || x >= image->width || y >= image->height)
		return 0;
	const uint8* pixel = reinterpret_cast<const uint8*>(image->data)
		+ static_cast<size_t>(y) * static_cast<size_t>(image->bytes_per_line)
		+ static_cast<size_t>(x) * 4;
	return static_cast<unsigned long>(pixel[0])
		| (static_cast<unsigned long>(pixel[1]) << 8)
		| (static_cast<unsigned long>(pixel[2]) << 16)
		| (static_cast<unsigned long>(pixel[3]) << 24);
}

extern "C" int
kanso_ximage_put_pixel(XImage* image, int x, int y, unsigned long pixel)
{
	if (image == NULL || image->data == NULL || image->bytes_per_line <= 0)
		return 0;
	if (x < 0 || y < 0 || x >= image->width || y >= image->height)
		return 0;
	uint8* dest = reinterpret_cast<uint8*>(image->data)
		+ static_cast<size_t>(y) * static_cast<size_t>(image->bytes_per_line)
		+ static_cast<size_t>(x) * 4;
	dest[0] = static_cast<uint8>(pixel);
	dest[1] = static_cast<uint8>(pixel >> 8);
	dest[2] = static_cast<uint8>(pixel >> 16);
	dest[3] = static_cast<uint8>(pixel >> 24);
	return 1;
}

static void
install_image_funcs(XImage* image)
{
	if (image == NULL)
		return;
	image->f.create_image = NULL;
	image->f.destroy_image = XDestroyImage;
	image->f.get_pixel = kanso_ximage_get_pixel;
	image->f.put_pixel = kanso_ximage_put_pixel;
	image->f.sub_image = NULL;
	image->f.add_pixel = NULL;
}

extern "C" int
XInitImage(XImage* image)
{
	if (image == NULL)
		return 0;
	install_image_funcs(image);
	return 1;
}

struct RawRect {
	short x;
	short y;
	unsigned short width;
	unsigned short height;
};

extern "C" int
XSetClipRectangles(Display* display, GC gc, int clip_x_origin,
	int clip_y_origin, void* rectangles, int n, int ordering)
{
	(void)display;
	(void)ordering;
	if (gc == NULL)
		return BadGC;
	GCImpl* g = reinterpret_cast<GCImpl*>(gc);
	g->clip = true;
	g->clip_x = clip_x_origin;
	g->clip_y = clip_y_origin;
	g->rects.clear();
	const RawRect* rects = static_cast<const RawRect*>(rectangles);
	for (int i = 0; i < n; i++) {
		ClipRect clip;
		clip.x = rects[i].x;
		clip.y = rects[i].y;
		clip.w = rects[i].width;
		clip.h = rects[i].height;
		g->rects.push_back(clip);
	}
	return 1;
}

extern "C" int
XSetClipMask(Display* display, GC gc, Pixmap mask)
{
	(void)display;
	if (gc == NULL)
		return BadGC;
	if (mask == None) {
		GCImpl* g = reinterpret_cast<GCImpl*>(gc);
		g->clip = false;
		g->rects.clear();
	}
	return 1;
}

extern "C" int
XSetClipOrigin(Display* display, GC gc, int x, int y)
{
	(void)display;
	if (gc == NULL)
		return BadGC;
	GCImpl* g = reinterpret_cast<GCImpl*>(gc);
	g->clip_x = x;
	g->clip_y = y;
	return 1;
}

static int gNote = 0;

void note_op(const char* what, unsigned long id, int a, int b)
{
	if (gNote >= 200)
		return;
	gNote++;
	fprintf(stderr, "kanso x11: %s %lu %d %d\n", what, id, a, b);
}

extern "C" Pixmap
XCreatePixmap(Display* display, Drawable drawable, unsigned width,
	unsigned height, unsigned depth)
{
	(void)drawable;
	(void)depth;
	note_op("pixmap", 0, static_cast<int>(width), static_cast<int>(height));
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL || width == 0 || height == 0)
		return None;
	if (width > 16384 || height > 16384)
		return None;
	PixmapBits* bits = new PixmapBits();
	bits->width = static_cast<int>(width);
	bits->height = static_cast<int>(height);
	bits->stride = bits->width * 4;
	bits->bytes.assign(static_cast<size_t>(bits->stride) * bits->height, 0);
	std::lock_guard<std::mutex> guard(impl->mu);
	Pixmap id = impl->next_id++;
	impl->pixmaps[id] = bits;
	return id;
}

extern "C" int
XFreePixmap(Display* display, Pixmap pixmap)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return BadDrawable;
	std::lock_guard<std::mutex> guard(impl->mu);
	std::unordered_map<Pixmap, PixmapBits*>::iterator it =
		impl->pixmaps.find(pixmap);
	if (it == impl->pixmaps.end())
		return BadDrawable;
	delete it->second;
	impl->pixmaps.erase(it);
	return 1;
}

bool read_drawable(DisplayImpl* impl, Drawable id, int x, int y, int w, int h,
	std::vector<uint8>* out)
{
	if (w <= 0 || h <= 0)
		return false;
	out->assign(static_cast<size_t>(w) * static_cast<size_t>(h) * 4, 0);
	PixmapBits* pix = NULL;
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		std::unordered_map<Pixmap, PixmapBits*>::iterator it =
			impl->pixmaps.find(id);
		if (it != impl->pixmaps.end())
			pix = it->second;
		else {
			Slot* slot = find_slot(impl, id);
			if (slot != NULL)
				window = slot->window;
		}
		if (pix != NULL) {
			blit_bits(out->data(), w, h, w * 4, pix->bytes.data(),
				pix->stride, x, y, 0, 0, w, h);
			return true;
		}
	}
	if (window == NULL || !lock_window(window))
		return false;
	if (window->View() == NULL || window->View()->Bitmap() == NULL) {
		window->Unlock();
		return false;
	}
	BBitmap* bitmap = window->View()->Bitmap();
	blit_bits(out->data(), w, h, w * 4,
		static_cast<uint8*>(bitmap->Bits()), bitmap->BytesPerRow(),
		x, y, 0, 0, w, h);
	window->Unlock();
	return true;
}

int write_drawable(DisplayImpl* impl, Drawable id, int x, int y, int w, int h,
	const uint8* src, int src_stride)
{
	PixmapBits* pix = NULL;
	ChromeWindow* window = NULL;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		std::unordered_map<Pixmap, PixmapBits*>::iterator it =
			impl->pixmaps.find(id);
		if (it != impl->pixmaps.end())
			pix = it->second;
		else {
			Slot* slot = find_slot(impl, id);
			if (slot != NULL)
				window = slot->window;
		}
		if (pix != NULL) {
			blit_bits(pix->bytes.data(), pix->width, pix->height,
				pix->stride, src, src_stride, 0, 0, x, y, w, h);
			return Success;
		}
	}
	if (window == NULL || !lock_window(window) || window->View() == NULL)
		return BadDrawable;
	window->View()->Blit(src, src_stride, 0, 0, x, y, w, h);
	window->Unlock();
	return Success;
}

extern "C" int
XCopyArea(Display* display, Drawable src, Drawable dest, GC gc,
	int src_x, int src_y, unsigned width, unsigned height,
	int dest_x, int dest_y)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return BadDrawable;
	int w = static_cast<int>(width);
	int h = static_cast<int>(height);
	note_op("copy", static_cast<unsigned long>(dest), w, h);
	std::vector<uint8> pixels;
	if (!read_drawable(impl, src, src_x, src_y, w, h, &pixels))
		return BadDrawable;
	ChromeWindow* dest_window = NULL;
	bool child_dest = false;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		Slot* slot = find_slot(impl, dest);
		if (slot != NULL) {
			dest_window = slot->window;
			child_dest = dest_window == NULL;
		}
	}
	int nonzero = bytes_all_zero(pixels.data(), pixels.size()) ? 0 : 1;
	if (dest_window != NULL) {
		log_menu_op("copy", static_cast<unsigned long>(dest), w, h, nonzero);
		/* Copying an untouched backing pixmap paints the client pure
		 * black over the view-color fill. Drop that copy. */
		if (nonzero == 0) {
			log_winpaint("copy", kTraceCopy,
				static_cast<unsigned long>(dest), dest_x, dest_y, w, h,
				0, "skip", dest_window);
			return 1;
		}
	} else if (child_dest) {
		log_winpaint("copy", kTraceCopy, static_cast<unsigned long>(dest),
			dest_x, dest_y, w, h, nonzero, "child", NULL);
	}
	GCImpl* g = reinterpret_cast<GCImpl*>(gc);
	int wrote = Success;
	static int copies = 0;
	paint_clipped(g, dest_x, dest_y, w, h,
		[&](int cx, int cy, int cw, int ch) {
			int ox = cx - dest_x;
			int oy = cy - dest_y;
			wrote = write_drawable(impl, dest, cx, cy, cw, ch,
				pixels.data() + (static_cast<size_t>(oy) * w + ox) * 4,
				w * 4);
			if (copies < 8) {
				copies++;
				fprintf(stderr,
					"kanso x11: copy %lu -> %lu %dx%d at %d,%d\n",
					static_cast<unsigned long>(src),
					static_cast<unsigned long>(dest),
					cw, ch, cx, cy);
			}
		});
	if (dest_window != NULL) {
		log_winpaint("copy", kTraceCopy, static_cast<unsigned long>(dest),
			dest_x, dest_y, w, h, nonzero,
			wrote == Success ? "write" : "fail", dest_window);
	}
	return wrote == Success ? 1 : wrote;
}

extern "C" int
XGetGeometry(Display* display, Drawable drawable, Window* root, int* x,
	int* y, unsigned* width, unsigned* height, unsigned* border,
	unsigned* depth)
{
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return 0;
	int gx = 0;
	int gy = 0;
	unsigned gw = 0;
	unsigned gh = 0;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		std::unordered_map<Pixmap, PixmapBits*>::iterator pix =
			impl->pixmaps.find(drawable);
		if (pix != impl->pixmaps.end()) {
			gw = static_cast<unsigned>(pix->second->width);
			gh = static_cast<unsigned>(pix->second->height);
		} else {
			Slot* slot = find_slot(impl, drawable);
			if (slot == NULL && drawable != 1)
				return 0;
			if (slot != NULL) {
				gx = slot->x;
				gy = slot->y;
				gw = static_cast<unsigned>(slot->width);
				gh = static_cast<unsigned>(slot->height);
			}
		}
	}
	if (drawable == 1 && gw == 0) {
		BScreen desktop;
		if (desktop.IsValid()) {
			gw = static_cast<unsigned>(desktop.Frame().IntegerWidth() + 1);
			gh = static_cast<unsigned>(desktop.Frame().IntegerHeight() + 1);
		}
	}
	if (root != NULL)
		*root = 1;
	if (x != NULL)
		*x = gx;
	if (y != NULL)
		*y = gy;
	if (width != NULL)
		*width = gw;
	if (height != NULL)
		*height = gh;
	if (border != NULL)
		*border = 0;
	if (depth != NULL)
		*depth = 24;
	return 1;
}

XImage* XCreateImage(Display* display, Visual* visual, unsigned depth,
	int format, int offset, char* data, unsigned width, unsigned height,
	int bitmap_pad, int bytes_per_line)
{
	(void)display;
	(void)visual;
	(void)offset;
	(void)bitmap_pad;
	XImage* image = new XImage();
	memset(image, 0, sizeof(*image));
	image->width = static_cast<int>(width);
	image->height = static_cast<int>(height);
	image->format = format;
	image->data = data;
	image->depth = static_cast<int>(depth);
	image->bits_per_pixel = 32;
	image->byte_order = LSBFirst;
	image->bytes_per_line = bytes_per_line > 0
		? bytes_per_line : static_cast<int>(width) * 4;
	image->red_mask = 0x00ff0000;
	image->green_mask = 0x0000ff00;
	image->blue_mask = 0x000000ff;
	install_image_funcs(image);
	return image;
}

int XDestroyImage(XImage* image)
{
	if (image == NULL)
		return Success;
	free(image->data);
	image->data = NULL;
	delete image;
	return Success;
}

/* Cairo's core compositor has no glyph hook. Text and complex strokes
 * map the drawable, draw, and put the image back. A NULL XGetImage is
 * reported as CAIRO_STATUS_NO_MEMORY, so labels never reach the pixmap. */
extern "C" XImage*
XGetImage(Display* display, Drawable drawable, int x, int y,
	unsigned width, unsigned height, unsigned long plane_mask, int format)
{
	(void)plane_mask;
	if (format != ZPixmap || width == 0 || height == 0)
		return NULL;
	if (width > 16384 || height > 16384)
		return NULL;
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return NULL;
	note_op("get", static_cast<unsigned long>(drawable),
		static_cast<int>(width), static_cast<int>(height));
	std::vector<uint8> pixels;
	if (!read_drawable(impl, drawable, x, y,
			static_cast<int>(width), static_cast<int>(height), &pixels))
		return NULL;
	XImage* image = new XImage();
	memset(image, 0, sizeof(*image));
	image->width = static_cast<int>(width);
	image->height = static_cast<int>(height);
	image->format = ZPixmap;
	image->byte_order = LSBFirst;
	image->bitmap_unit = 32;
	image->bitmap_bit_order = LSBFirst;
	image->bitmap_pad = 32;
	image->depth = 24;
	image->bits_per_pixel = 32;
	image->bytes_per_line = static_cast<int>(width) * 4;
	image->red_mask = 0x00ff0000;
	image->green_mask = 0x0000ff00;
	image->blue_mask = 0x000000ff;
	image->data = static_cast<char*>(malloc(pixels.size()));
	if (image->data == NULL) {
		delete image;
		return NULL;
	}
	memcpy(image->data, pixels.data(), pixels.size());
	install_image_funcs(image);
	return image;
}

int kanso_x11_put_image(Display* display, Drawable id, XImage* image,
	int src_x, int src_y, int dest_x, int dest_y,
	unsigned width, unsigned height)
{
	if (image == NULL || image->data == NULL || image->bits_per_pixel != 32)
		return BadValue;
	DisplayImpl* impl = as_impl(display);
	if (impl == NULL)
		return BadDrawable;
	ChromeWindow* window = NULL;
	bool child = false;
	bool skip = false;
	const uint8* src = reinterpret_cast<const uint8*>(image->data);
	size_t nbytes = static_cast<size_t>(image->bytes_per_line)
		* static_cast<size_t>(image->height);
	int nonzero = bytes_all_zero(src, nbytes) ? 0 : 1;
	{
		std::lock_guard<std::mutex> guard(impl->mu);
		std::unordered_map<Pixmap, PixmapBits*>::iterator pix =
			impl->pixmaps.find(id);
		if (pix != impl->pixmaps.end()) {
			blit_bits(pix->second->bytes.data(), pix->second->width,
				pix->second->height, pix->second->stride,
				src, image->bytes_per_line, src_x, src_y, dest_x, dest_y,
				static_cast<int>(width), static_cast<int>(height));
			return Success;
		}
		Slot* slot = find_slot(impl, id);
		if (slot == NULL)
			return BadDrawable;
		window = slot->window;
		if (window != NULL) {
			log_menu_op("put", static_cast<unsigned long>(id),
				static_cast<int>(width), static_cast<int>(height),
				nonzero);
			skip = nonzero == 0;
		} else {
			child = true;
		}
	}
	if (skip) {
		log_winpaint("put", kTracePut, static_cast<unsigned long>(id),
			dest_x, dest_y, static_cast<int>(width),
			static_cast<int>(height), 0, "skip", window);
		return Success;
	}
	if (child) {
		log_winpaint("put", kTracePut, static_cast<unsigned long>(id),
			dest_x, dest_y, static_cast<int>(width),
			static_cast<int>(height), nonzero, "child", NULL);
		return BadWindow;
	}
	if (!lock_window(window) || window->View() == NULL)
		return BadWindow;
	window->View()->Blit(reinterpret_cast<const uint8*>(image->data),
		image->bytes_per_line, src_x, src_y, dest_x, dest_y,
		static_cast<int>(width), static_cast<int>(height));
	window->Unlock();
	log_winpaint("put", kTracePut, static_cast<unsigned long>(id),
		dest_x, dest_y, static_cast<int>(width),
		static_cast<int>(height), nonzero, "write", window);
	return Success;
}

int XPutImage(Display* display, Drawable drawable, GC gc, XImage* image,
	int src_x, int src_y, int dest_x, int dest_y,
	unsigned width, unsigned height)
{
	GCImpl* g = reinterpret_cast<GCImpl*>(gc);
	int wrote = Success;
	note_op("put", static_cast<unsigned long>(drawable),
		static_cast<int>(width), static_cast<int>(height));
	paint_clipped(g, dest_x, dest_y, static_cast<int>(width),
		static_cast<int>(height),
		[&](int cx, int cy, int cw, int ch) {
			wrote = kanso_x11_put_image(display, drawable, image,
				src_x + (cx - dest_x), src_y + (cy - dest_y),
				cx, cy, static_cast<unsigned>(cw),
				static_cast<unsigned>(ch));
		});
	return wrote;
}
