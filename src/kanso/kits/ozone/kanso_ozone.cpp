#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "kanso_ozone.h"
#include "cursor_map.h"
#include "frame_metrics.h"
#include "isa_floor.h"
#include "sse2_blit.h"
#include "window_policy.h"
#include "work_area.h"

#include <Application.h>
#include <Bitmap.h>
#include <Clipboard.h>
#include <Cursor.h>
#include <Deskbar.h>
#include <Font.h>
#include <Input.h>
#include <Messenger.h>
#include <Screen.h>
#include <View.h>
#include <Window.h>

#include <algorithm>
#include <atomic>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <mutex>
#include <new>
#include <unistd.h>
#include <vector>

namespace {

constexpr int32_t kMaxWindows = 256;
constexpr int32_t kMaxEdge = 8192;
constexpr int32_t kPasteCredits = 4;
constexpr bigtime_t kLockUse = 50000;
constexpr bigtime_t kLockPresent = 15000;
constexpr bigtime_t kLockDestroy = 1000000;
constexpr char kDefaultSignature[] = "application/x-vnd.kanso-ozone";

static_assert(sizeof(kanso_ozone_event) <= 512,
	"an event has to fit in one atomic pipe write");

int gEventRead = -1;
int gEventWrite = -1;
sem_id gInitSem = -1;
thread_id gAppThread = -1;
status_t gInitStatus = B_ERROR;
bool gShutdown = false;
bool gReady = false;

class OzoneWindow;

struct Slot {
	OzoneWindow* window;
	int32_t id;
	int refs;
	bool dead;
};

std::mutex gTable;
std::vector<Slot> gSlots;
int32_t gNextId = 0;

void PostEvent(const kanso_ozone_event& event);
uint32_t PanelPixel();

class OzoneView : public BView {
public:
	OzoneView(BRect frame, OzoneWindow* window)
		:
		BView(frame, "OzoneRootView", B_FOLLOW_ALL,
			B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE | B_INPUT_METHOD_AWARE),
		fWindow(window),
		fLastButtons(0)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void Detach() { fWindow = nullptr; }

	void Draw(BRect update) override;
	void FrameResized(float width, float height) override;
	void MouseDown(BPoint where) override;
	void MouseUp(BPoint where) override;
	void MouseMoved(BPoint where, uint32 transit, const BMessage* message) override;
	void MessageReceived(BMessage* message) override;

private:
	void Buttons(int32_t* buttons, int32_t* modifiers) const;

	OzoneWindow* fWindow;
	int32_t fLastButtons;
};

class OzoneWindow : public BWindow {
public:
	OzoneWindow(BRect frame, const char* title, window_look look,
		window_feel feel, uint32 flags, int32_t id, bool popup)
		:
		BWindow(frame, title, look, feel, flags),
		fId(id),
		fPopup(popup),
		fState(KANSO_OZONE_STATE_NORMAL),
		fBeforeMinimize(KANSO_OZONE_STATE_NORMAL),
		fHasRestored(false),
		fRestored(0, 0, -1, -1),
		fAlive(true),
		fShown(false),
		fForceQuit(false),
		fCapture(false),
		fPasteCredit(0),
		fCaretX(0),
		fCaretY(0),
		fCaretHeight(20),
		fBack(nullptr),
		fFront(nullptr),
		fView(nullptr)
	{
		RemoveShortcut('W', B_COMMAND_KEY);
		RemoveShortcut('Q', B_COMMAND_KEY);
		RemoveShortcut('X', B_COMMAND_KEY);
		RemoveShortcut('C', B_COMMAND_KEY);
		RemoveShortcut('V', B_COMMAND_KEY);
		RemoveShortcut('A', B_COMMAND_KEY);
		RemoveShortcut('M', B_COMMAND_KEY | B_CONTROL_KEY);
		RemoveShortcut('Z', B_COMMAND_KEY | B_CONTROL_KEY);
		RemoveShortcut('Z', B_SHIFT_KEY | B_COMMAND_KEY | B_CONTROL_KEY);
		RemoveShortcut('H', B_COMMAND_KEY | B_CONTROL_KEY);
		RemoveShortcut('F', B_COMMAND_KEY | B_CONTROL_KEY);
		RemoveShortcut('B', B_COMMAND_KEY | B_CONTROL_KEY);

		fView = new OzoneView(Bounds(), this);
		AddChild(fView);
		if (popup)
			SetSizeLimits(1, 32767, 1, 32767);
	}

	int32_t Id() const { return fId; }
	bool Alive() const { return fAlive; }
	OzoneView* Root() const { return fView; }

	void DispatchMessage(BMessage* message, BHandler* handler) override;
	bool QuitRequested() override;
	void WindowActivated(bool active) override;
	void FrameMoved(BPoint origin) override;
	void Zoom(BPoint origin, float width, float height) override;
	void Minimize(bool minimize) override;
	void MessageReceived(BMessage* message) override;

	void NoteKey(bool down, int32_t key, int32_t raw_char, int32_t modifiers,
		const char* bytes, int32_t byte_count);
	void NoteMouse(int32_t type, float x, float y, int32_t buttons,
		int32_t changed, int32_t clicks, int32_t modifiers);
	void NoteWheel(float x, float y, float dx, float dy, int32_t modifiers);
	void NoteBounds();
	void NoteDrop(float x, float y);
	void NoteIme(int32_t detail, const char* text);

	int ShowWindow(int32_t visible);
	int SetTitleText(const char* title);
	int SetFrame(int32_t x, int32_t y, int32_t width, int32_t height);
	int SetState(int32_t state);
	int SetLimits(int32_t min_width, int32_t min_height, int32_t max_width,
		int32_t max_height);
	int SetCursor(int32_t cursor);
	int CopyBounds(kanso_ozone_bounds* bounds) const;
	int CopyRestored(kanso_ozone_bounds* bounds) const;
	int CopyInsets(kanso_ozone_insets* insets) const;
	int CopyState(int32_t* state) const;
	int CopyActive(int32_t* active) const;
	int SetCapture(int32_t capture);
	int ActivateWindow();
	int MapBuffer(kanso_ozone_buffer* buffer);
	int Present(const kanso_ozone_present* present);
	int SetCaret(float x, float y, float height);
	int Paste(char* buffer, int32_t cap, int32_t* out_len);
	bool HasPasteCredit() const { return fPasteCredit.load() > 0; }
	void SpendPasteCredit() { fPasteCredit.fetch_sub(1); }

	void PrepareQuit();

private:
	void KeepOnScreen();
	void RestoreFrame(bool forget);
	void EnterFullscreen();
	void ApplyVisibleState(int32_t from, int32_t to);
	status_t EnsureBitmaps(int32_t width, int32_t height);
	void Paint(int32_t x, int32_t y, int32_t width, int32_t height);
	int32_t ClientWidth() const;
	int32_t ClientHeight() const;

	friend class OzoneView;

	int32_t fId;
	bool fPopup;
	int32_t fState;
	int32_t fBeforeMinimize;
	bool fHasRestored;
	BRect fRestored;
	bool fAlive;
	bool fShown;
	bool fForceQuit;
	bool fCapture;
	std::atomic<int32_t> fPasteCredit;
	float fCaretX;
	float fCaretY;
	float fCaretHeight;
	BMessenger fImeReply;
	std::mutex fBits;
	BBitmap* fBack;
	BBitmap* fFront;
	OzoneView* fView;
};

class OzoneApp : public BApplication {
public:
	explicit OzoneApp(const char* signature)
		:
		BApplication(signature)
	{
	}

	void ReadyToRun() override
	{
		gInitStatus = InitCheck();
		if (gInitStatus != B_OK)
			PostMessage(B_QUIT_REQUESTED);
		if (gInitSem >= 0)
			release_sem(gInitSem);
	}

	bool QuitRequested() override
	{
		return gShutdown || gInitStatus != B_OK;
	}

	void MessageReceived(BMessage* message) override
	{
		// Clipboard ownership is refused. A change notice is not a paste.
		if (message->what == B_CLIPBOARD_CHANGED)
			return;
		BApplication::MessageReceived(message);
	}
};

OzoneApp* gApp = nullptr;

void
ZeroEvent(kanso_ozone_event* event)
{
	std::memset(event, 0, sizeof(*event));
}

void
SetText(kanso_ozone_event* event, const char* bytes, int32_t length)
{
	if (bytes == nullptr || length <= 0) {
		event->text_len = 0;
		return;
	}
	if (length > KANSO_OZONE_TEXT_MAX)
		length = KANSO_OZONE_TEXT_MAX;
	std::memcpy(event->text, bytes, static_cast<size_t>(length));
	event->text_len = length;
}

void
PostEvent(const kanso_ozone_event& event)
{
	if (gEventWrite < 0)
		return;
	ssize_t wrote = write(gEventWrite, &event, sizeof(event));
	if (wrote < 0 && errno == EINTR)
		wrote = write(gEventWrite, &event, sizeof(event));
	(void)wrote;
}

uint32_t
PanelPixel()
{
	rgb_color color = ui_color(B_PANEL_BACKGROUND_COLOR);
	return (uint32_t(255) << 24)
		| (uint32_t(color.red) << 16)
		| (uint32_t(color.green) << 8)
		| uint32_t(color.blue);
}

double
SystemScale()
{
	const char* forced = std::getenv("MOZ_KANSO_SCALE");
	if (forced != nullptr) {
		double value = std::atof(forced);
		if (value > 0.0)
			return value;
	}
	if (be_plain_font != nullptr && be_plain_font->Size() > 0.0f)
		return std::max(1.0, static_cast<double>(be_plain_font->Size() / 12.0f));
	return 1.0;
}

bool
SignatureOk(const char* signature)
{
	static const char prefix[] = "application/";
	if (signature == nullptr)
		return false;
	if (std::strncmp(signature, prefix, sizeof(prefix) - 1) != 0)
		return false;
	size_t length = std::strlen(signature);
	if (length < sizeof(prefix) || length > 128)
		return false;
	return true;
}

struct Held {
	OzoneWindow* window;
	int32_t id;
};

Held
Acquire(int32_t id)
{
	Held held;
	held.window = nullptr;
	held.id = id;
	std::lock_guard<std::mutex> guard(gTable);
	for (Slot& slot : gSlots) {
		if (slot.id != id || slot.dead || slot.window == nullptr)
			continue;
		slot.refs += 1;
		held.window = slot.window;
		return held;
	}
	return held;
}

void
Release(Held held)
{
	if (held.window == nullptr)
		return;
	OzoneWindow* quit = nullptr;
	{
		std::lock_guard<std::mutex> guard(gTable);
		for (auto it = gSlots.begin(); it != gSlots.end(); ++it) {
			if (it->id != held.id)
				continue;
			it->refs -= 1;
			if (it->dead && it->refs == 0) {
				quit = it->window;
				gSlots.erase(it);
			}
			break;
		}
	}
	if (quit == nullptr)
		return;
	if (quit->LockWithTimeout(kLockDestroy) == B_OK)
		quit->PrepareQuit();
}

template <typename Fn>
int
WithWindow(int32_t id, bigtime_t timeout, Fn fn)
{
	Held held = Acquire(id);
	if (held.window == nullptr)
		return -ENOENT;
	if (held.window->LockWithTimeout(timeout) != B_OK) {
		Release(held);
		return -EBUSY;
	}
	int result = fn(held.window);
	held.window->Unlock();
	Release(held);
	return result;
}

int32_t
OzoneWindow::ClientWidth() const
{
	BRect bounds = fView != nullptr ? fView->Bounds() : Bounds();
	return std::max(int32_t(1), int32_t(bounds.Width()) + 1);
}

int32_t
OzoneWindow::ClientHeight() const
{
	BRect bounds = fView != nullptr ? fView->Bounds() : Bounds();
	return std::max(int32_t(1), int32_t(bounds.Height()) + 1);
}

void
OzoneWindow::KeepOnScreen()
{
	if (fPopup || IsHidden())
		return;
	BScreen screen(B_MAIN_SCREEN_ID);
	if (!screen.IsValid())
		return;
	BRect screen_frame = screen.Frame();
	BRect decor = DecoratorFrame();
	BRect frame = Frame();
	if (!decor.IsValid() || !frame.IsValid())
		return;
	if (decor.Width() <= 0 || decor.Height() <= 0)
		return;
	if (decor.left > frame.left || decor.top > frame.top
		|| decor.right < frame.right || decor.bottom < frame.bottom)
		return;

	float move_x = 0;
	float move_y = 0;
	if (decor.left < screen_frame.left)
		move_x = screen_frame.left - decor.left;
	else if (decor.right > screen_frame.right)
		move_x = screen_frame.right - decor.right;
	if (decor.top < screen_frame.top)
		move_y = screen_frame.top - decor.top;
	else if (decor.bottom > screen_frame.bottom)
		move_y = screen_frame.bottom - decor.bottom;
	if (decor.left + move_x < screen_frame.left)
		move_x = screen_frame.left - decor.left;
	if (decor.top + move_y < screen_frame.top)
		move_y = screen_frame.top - decor.top;
	if (move_x != 0 || move_y != 0)
		MoveBy(move_x, move_y);
}

status_t
OzoneWindow::EnsureBitmaps(int32_t width, int32_t height)
{
	if (width <= 0 || height <= 0 || width > kMaxEdge || height > kMaxEdge)
		return B_BAD_VALUE;
	if (fBack != nullptr
		&& int32_t(fBack->Bounds().Width()) + 1 == width
		&& int32_t(fBack->Bounds().Height()) + 1 == height
		&& fFront != nullptr)
		return B_OK;

	BRect bounds(0, 0, width - 1, height - 1);
	BBitmap* back = new (std::nothrow) BBitmap(bounds, 0, B_RGBA32);
	BBitmap* front = new (std::nothrow) BBitmap(bounds, 0, B_RGBA32);
	if (back == nullptr || front == nullptr || back->InitCheck() != B_OK
		|| front->InitCheck() != B_OK || back->Bits() == nullptr
		|| front->Bits() == nullptr) {
		delete back;
		delete front;
		return B_NO_MEMORY;
	}

	uint32_t pixel = PanelPixel();
	kanso_sse2_fill_rows(static_cast<uint8_t*>(back->Bits()),
		back->BytesPerRow(), width * 4, height, pixel);
	kanso_sse2_fill_rows(static_cast<uint8_t*>(front->Bits()),
		front->BytesPerRow(), width * 4, height, pixel);

	BBitmap* previous = fFront != nullptr ? fFront : fBack;
	if (previous != nullptr && previous->Bits() != nullptr) {
		int32_t src_width = int32_t(previous->Bounds().Width()) + 1;
		int32_t src_height = int32_t(previous->Bounds().Height()) + 1;
		int32_t copy_width = std::min(width, src_width);
		int32_t copy_height = std::min(height, src_height);
		kanso_sse2_copy_rows(static_cast<uint8_t*>(back->Bits()),
			back->BytesPerRow(), static_cast<uint8_t*>(previous->Bits()),
			previous->BytesPerRow(), copy_width * 4, copy_height);
		kanso_sse2_copy_rows(static_cast<uint8_t*>(front->Bits()),
			front->BytesPerRow(), static_cast<uint8_t*>(back->Bits()),
			back->BytesPerRow(), copy_width * 4, copy_height);
	}

	delete fBack;
	delete fFront;
	fBack = back;
	fFront = front;
	return B_OK;
}

void
OzoneWindow::Paint(int32_t x, int32_t y, int32_t width, int32_t height)
{
	if (fView == nullptr || fFront == nullptr || !fFront->IsValid())
		return;
	BRect rect(x, y, x + width - 1, y + height - 1);
	BRect source = rect & fFront->Bounds();
	if (!source.IsValid())
		return;
	fView->DrawBitmap(fFront, source, source);
	fView->Sync();
}

void
OzoneWindow::NoteKey(bool down, int32_t key, int32_t raw_char,
	int32_t modifiers, const char* bytes, int32_t byte_count)
{
	if (!fAlive)
		return;
	if (down && KansoOzonePasteChord(modifiers, raw_char, bytes, byte_count))
		fPasteCredit.store(kPasteCredits);
	else if (down)
		fPasteCredit.store(0);

	kanso_ozone_event event;
	ZeroEvent(&event);
	event.type = down ? KANSO_OZONE_EVENT_KEY_DOWN : KANSO_OZONE_EVENT_KEY_UP;
	event.window = fId;
	event.modifiers = modifiers;
	event.key = key;
	event.raw_char = raw_char;
	event.detail = down ? 1 : 0;
	SetText(&event, bytes, byte_count);
	PostEvent(event);
}

void
OzoneWindow::NoteMouse(int32_t type, float x, float y, int32_t buttons,
	int32_t changed, int32_t clicks, int32_t modifiers)
{
	if (!fAlive)
		return;
	kanso_ozone_event event;
	ZeroEvent(&event);
	event.type = type;
	event.window = fId;
	event.x = x;
	event.y = y;
	event.buttons = buttons;
	event.detail = changed;
	event.clicks = clicks;
	event.modifiers = modifiers;
	PostEvent(event);
}

void
OzoneWindow::NoteWheel(float x, float y, float dx, float dy, int32_t modifiers)
{
	if (!fAlive)
		return;
	kanso_ozone_event event;
	ZeroEvent(&event);
	event.type = KANSO_OZONE_EVENT_WHEEL;
	event.window = fId;
	event.x = x;
	event.y = y;
	event.dx = dx;
	event.dy = dy;
	event.modifiers = modifiers;
	PostEvent(event);
}

void
OzoneWindow::NoteBounds()
{
	if (!fAlive)
		return;
	BRect frame = Frame();
	kanso_ozone_event event;
	ZeroEvent(&event);
	event.type = KANSO_OZONE_EVENT_BOUNDS;
	event.window = fId;
	event.x = frame.left;
	event.y = frame.top;
	event.dx = frame.Width() + 1;
	event.dy = frame.Height() + 1;
	PostEvent(event);
}

void
OzoneWindow::NoteDrop(float x, float y)
{
	if (!fAlive)
		return;
	kanso_ozone_event event;
	ZeroEvent(&event);
	event.type = KANSO_OZONE_EVENT_DROP;
	event.window = fId;
	event.x = x;
	event.y = y;
	PostEvent(event);
}

void
OzoneWindow::NoteIme(int32_t detail, const char* text)
{
	if (!fAlive)
		return;
	kanso_ozone_event event;
	ZeroEvent(&event);
	event.type = KANSO_OZONE_EVENT_IME;
	event.window = fId;
	event.detail = detail;
	if (text != nullptr)
		SetText(&event, text, int32_t(std::strlen(text)));
	PostEvent(event);
}

void
OzoneWindow::DispatchMessage(BMessage* message, BHandler* handler)
{
	int32 what = message->what;
	bool key = what == B_KEY_DOWN || what == B_KEY_UP
		|| what == B_UNMAPPED_KEY_DOWN || what == B_UNMAPPED_KEY_UP;
	if (key && fAlive) {
		int32 key_code = 0;
		int32 raw_char = 0;
		int32 modifiers = 0;
		const char* bytes = nullptr;
		message->FindInt32("key", &key_code);
		message->FindInt32("raw_char", &raw_char);
		if (message->FindInt32("modifiers", &modifiers) != B_OK)
			modifiers = ::modifiers();
		message->FindString("bytes", &bytes);
		bool down = what == B_KEY_DOWN || what == B_UNMAPPED_KEY_DOWN;
		int32_t byte_count = 0;
		if (bytes != nullptr)
			byte_count = int32_t(std::strlen(bytes));
		NoteKey(down, key_code, raw_char, modifiers, bytes, byte_count);
	}
	BWindow::DispatchMessage(message, handler);
}

bool
OzoneWindow::QuitRequested()
{
	if (fForceQuit)
		return true;
	if (fAlive) {
		kanso_ozone_event event;
		ZeroEvent(&event);
		event.type = KANSO_OZONE_EVENT_CLOSE;
		event.window = fId;
		PostEvent(event);
	}
	return false;
}

void
OzoneWindow::WindowActivated(bool active)
{
	if (fAlive) {
		kanso_ozone_event event;
		ZeroEvent(&event);
		event.type = KANSO_OZONE_EVENT_ACTIVATED;
		event.window = fId;
		event.detail = active ? 1 : 0;
		PostEvent(event);
	}
	BWindow::WindowActivated(active);
}

void
OzoneWindow::FrameMoved(BPoint origin)
{
	BWindow::FrameMoved(origin);
	NoteBounds();
}

void
OzoneWindow::Zoom(BPoint origin, float width, float height)
{
	BRect before = Frame();
	BWindow::Zoom(origin, width, height);
	BRect after = Frame();
	bool larger = (after.Width() * after.Height())
		> (before.Width() * before.Height());
	if (fAlive) {
		kanso_ozone_event event;
		ZeroEvent(&event);
		event.type = KANSO_OZONE_EVENT_ZOOM;
		event.window = fId;
		event.detail = larger ? 1 : 0;
		event.x = after.left;
		event.y = after.top;
		event.dx = after.Width() + 1;
		event.dy = after.Height() + 1;
		PostEvent(event);
	}
}

void
OzoneWindow::Minimize(bool minimize)
{
	BWindow::Minimize(minimize);
	if (!fAlive)
		return;
	kanso_ozone_event event;
	ZeroEvent(&event);
	event.type = KANSO_OZONE_EVENT_MINIMIZE;
	event.window = fId;
	event.detail = minimize ? 1 : 0;
	PostEvent(event);
}

void
OzoneWindow::MessageReceived(BMessage* message)
{
	if (message->what != B_INPUT_METHOD_EVENT) {
		BWindow::MessageReceived(message);
		return;
	}
	int32 opcode = -1;
	if (message->FindInt32("be:opcode", &opcode) != B_OK)
		return;
	if (opcode == B_INPUT_METHOD_STARTED) {
		BMessenger reply;
		if (message->FindMessenger("be:reply_to", &reply) == B_OK)
			fImeReply = reply;
		NoteIme(KANSO_OZONE_IME_STARTED, nullptr);
		return;
	}
	if (opcode == B_INPUT_METHOD_STOPPED) {
		NoteIme(KANSO_OZONE_IME_STOPPED, nullptr);
		return;
	}
	if (opcode == B_INPUT_METHOD_LOCATION_REQUEST) {
		float caret_x = 0;
		float caret_y = 0;
		float height = 20;
		{
			std::lock_guard<std::mutex> bits(fBits);
			caret_x = fCaretX;
			caret_y = fCaretY;
			height = fCaretHeight;
		}
		BPoint point(caret_x, caret_y);
		if (fView != nullptr)
			fView->ConvertToScreen(&point);
		BMessage reply(B_INPUT_METHOD_EVENT);
		reply.AddInt32("be:opcode", B_INPUT_METHOD_LOCATION_REQUEST);
		int32 index = 0;
		while (index < 64) {
			reply.AddPoint("be:location_reply", point);
			reply.AddFloat("be:height_reply", height);
			index += 1;
		}
		if (fImeReply.IsValid())
			fImeReply.SendMessage(&reply);
		else
			message->SendReply(&reply);
		return;
	}
	if (opcode == B_INPUT_METHOD_CHANGED) {
		const char* text = nullptr;
		bool confirmed = false;
		message->FindString("be:string", &text);
		message->FindBool("be:confirmed", &confirmed);
		NoteIme(confirmed ? KANSO_OZONE_IME_CONFIRMED
			: KANSO_OZONE_IME_COMPOSING, text);
	}
}

int
OzoneWindow::ShowWindow(int32_t visible)
{
	if (visible) {
		if (IsHidden())
			Show();
		if (IsMinimized())
			Minimize(false);
		if (!fShown && !fPopup) {
			KeepOnScreen();
			fShown = true;
			Activate(true);
		}
		if (fView != nullptr)
			fView->Invalidate();
		NoteBounds();
		return 0;
	}
	if (!IsHidden())
		Hide();
	return 0;
}

int
OzoneWindow::SetTitleText(const char* title)
{
	SetTitle(title != nullptr ? title : "");
	return 0;
}

int
OzoneWindow::SetFrame(int32_t x, int32_t y, int32_t width, int32_t height)
{
	if (width <= 0 || height <= 0 || width > kMaxEdge || height > kMaxEdge)
		return -EINVAL;
	MoveTo(x, y);
	ResizeTo(width - 1, height - 1);
	// An explicit frame wins over a later unzoom or unfullscreen.
	if (fState == KANSO_OZONE_STATE_MINIMIZED)
		fBeforeMinimize = KANSO_OZONE_STATE_NORMAL;
	if (fState == KANSO_OZONE_STATE_MAXIMIZED
		|| fState == KANSO_OZONE_STATE_FULLSCREEN
		|| fState == KANSO_OZONE_STATE_MINIMIZED) {
		if (fState != KANSO_OZONE_STATE_MINIMIZED)
			fState = KANSO_OZONE_STATE_NORMAL;
		fHasRestored = false;
	}
	NoteBounds();
	return 0;
}

void
OzoneWindow::RestoreFrame(bool forget)
{
	if (!fHasRestored)
		return;
	MoveTo(fRestored.left, fRestored.top);
	ResizeTo(fRestored.Width(), fRestored.Height());
	if (forget)
		fHasRestored = false;
}

void
OzoneWindow::EnterFullscreen()
{
	SetSizeLimits(1, 32767, 1, 32767);
	BScreen screen(B_MAIN_SCREEN_ID);
	if (!screen.IsValid())
		return;
	BRect frame = screen.Frame();
	MoveTo(frame.left, frame.top);
	ResizeTo(frame.Width(), frame.Height());
	Activate(true);
}

void
OzoneWindow::ApplyVisibleState(int32_t from, int32_t to)
{
	if (from == KANSO_OZONE_STATE_NORMAL
		&& (to == KANSO_OZONE_STATE_MAXIMIZED
			|| to == KANSO_OZONE_STATE_FULLSCREEN)) {
		fRestored = Frame();
		fHasRestored = true;
	}
	// Leave fullscreen before zoom. Keep the saved frame when the next
	// mode is maximized, so a later restore still has the normal bounds.
	if (from == KANSO_OZONE_STATE_FULLSCREEN
		&& to != KANSO_OZONE_STATE_FULLSCREEN)
		RestoreFrame(to != KANSO_OZONE_STATE_MAXIMIZED);
	if (from == KANSO_OZONE_STATE_MAXIMIZED && to == KANSO_OZONE_STATE_NORMAL) {
		if (fHasRestored)
			RestoreFrame(true);
		else
			BWindow::Zoom();
	}
	if (to == KANSO_OZONE_STATE_MAXIMIZED && from != KANSO_OZONE_STATE_MAXIMIZED)
		BWindow::Zoom();
	if (to == KANSO_OZONE_STATE_FULLSCREEN)
		EnterFullscreen();
}

int
OzoneWindow::SetState(int32_t state)
{
	if (fPopup)
		return 0;
	if (state != KANSO_OZONE_STATE_NORMAL
		&& state != KANSO_OZONE_STATE_MINIMIZED
		&& state != KANSO_OZONE_STATE_MAXIMIZED
		&& state != KANSO_OZONE_STATE_FULLSCREEN)
		return -EINVAL;
	if (state == fState)
		return 0;

	int32_t visible = fState == KANSO_OZONE_STATE_MINIMIZED
		? fBeforeMinimize : fState;

	if (state == KANSO_OZONE_STATE_MINIMIZED) {
		fBeforeMinimize = visible;
		if (!IsMinimized())
			Minimize(true);
		fState = KANSO_OZONE_STATE_MINIMIZED;
		return 0;
	}

	if (fState == KANSO_OZONE_STATE_MINIMIZED && IsMinimized())
		Minimize(false);
	if (visible != state)
		ApplyVisibleState(visible, state);
	fState = state;
	NoteBounds();
	return 0;
}

int
OzoneWindow::SetLimits(int32_t min_width, int32_t min_height, int32_t max_width,
	int32_t max_height)
{
	if (fPopup || fState == KANSO_OZONE_STATE_FULLSCREEN)
		return 0;
	if (min_width < 1)
		min_width = 1;
	if (min_height < 1)
		min_height = 1;
	if (max_width <= 0)
		max_width = 32767;
	if (max_height <= 0)
		max_height = 32767;
	if (min_width > max_width || min_height > max_height)
		return -EINVAL;
	SetSizeLimits(min_width, max_width, min_height, max_height);
	return 0;
}

const BCursor*
CursorFor(int32_t id)
{
	if (id <= 0 || id > 29)
		return nullptr;
	static BCursor* kept[30] = {};
	if (kept[id] == nullptr)
		kept[id] = new (std::nothrow) BCursor(static_cast<BCursorID>(id));
	if (kept[id] == nullptr || kept[id]->InitCheck() != B_OK)
		return nullptr;
	return kept[id];
}

int
OzoneWindow::SetCursor(int32_t cursor)
{
	bool known = false;
	int32_t native = KansoOzoneNativeCursor(cursor, &known);
	if (!known)
		return -EINVAL;
	if (fView == nullptr)
		return -ENOENT;
	const BCursor* object = CursorFor(native);
	if (object == nullptr)
		return -ENOMEM;
	fView->SetViewCursor(object, true);
	return 0;
}

void
StorePixels(kanso_ozone_bounds* bounds, KansoOzonePixels pixels)
{
	bounds->x = pixels.x;
	bounds->y = pixels.y;
	bounds->width = pixels.width;
	bounds->height = pixels.height;
}

KansoOzonePixels
PixelsFromRect(BRect frame)
{
	return KansoOzonePixelsFromEdges(frame.left, frame.top, frame.right,
		frame.bottom);
}

int
OzoneWindow::CopyBounds(kanso_ozone_bounds* bounds) const
{
	if (bounds == nullptr)
		return -EINVAL;
	StorePixels(bounds, PixelsFromRect(Frame()));
	return 0;
}

int
OzoneWindow::CopyRestored(kanso_ozone_bounds* bounds) const
{
	if (bounds == nullptr)
		return -EINVAL;
	KansoOzonePixels restored;
	bool found = KansoOzoneRestoredPixels(fState, fBeforeMinimize,
		PixelsFromRect(Frame()), fHasRestored, PixelsFromRect(fRestored),
		&restored);
	if (!found)
		return -ENOENT;
	StorePixels(bounds, restored);
	return 0;
}

int
OzoneWindow::CopyInsets(kanso_ozone_insets* insets) const
{
	if (insets == nullptr)
		return -EINVAL;
	BRect client = Frame();
	BRect decor = DecoratorFrame();
	KansoOzoneInsets gap = KansoOzoneFrameInsets(client.left, client.top,
		client.right, client.bottom, decor.left, decor.top, decor.right,
		decor.bottom);
	insets->left = gap.left;
	insets->top = gap.top;
	insets->right = gap.right;
	insets->bottom = gap.bottom;
	return 0;
}

int
OzoneWindow::CopyState(int32_t* state) const
{
	if (state == nullptr)
		return -EINVAL;
	*state = fState;
	return 0;
}

int
OzoneWindow::CopyActive(int32_t* active) const
{
	if (active == nullptr)
		return -EINVAL;
	*active = IsActive() ? 1 : 0;
	return 0;
}

int
OzoneWindow::SetCapture(int32_t capture)
{
	if (fView == nullptr)
		return -ENOENT;
	fCapture = capture != 0;
	if (fCapture)
		fView->SetEventMask(B_POINTER_EVENTS, B_NO_POINTER_HISTORY);
	else
		fView->SetEventMask(0, 0);
	return 0;
}

int
OzoneWindow::ActivateWindow()
{
	if (fPopup)
		return 0;
	Activate();
	if (fView != nullptr)
		fView->MakeFocus(true);
	return 0;
}

int
OzoneWindow::MapBuffer(kanso_ozone_buffer* buffer)
{
	if (buffer == nullptr)
		return -EINVAL;
	std::lock_guard<std::mutex> bits(fBits);
	status_t status = EnsureBitmaps(ClientWidth(), ClientHeight());
	if (status != B_OK || fBack == nullptr || fBack->Bits() == nullptr)
		return -ENOMEM;
	buffer->bits = static_cast<uint8_t*>(fBack->Bits());
	buffer->width = int32_t(fBack->Bounds().Width()) + 1;
	buffer->height = int32_t(fBack->Bounds().Height()) + 1;
	buffer->stride = fBack->BytesPerRow();
	return 0;
}

int
OzoneWindow::Present(const kanso_ozone_present* present)
{
	if (present == nullptr)
		return -EINVAL;
	std::lock_guard<std::mutex> bits(fBits);
	int32_t width = ClientWidth();
	int32_t height = ClientHeight();
	if (EnsureBitmaps(width, height) != B_OK)
		return -ENOMEM;

	int32_t x = present->x;
	int32_t y = present->y;
	int32_t copy_width = present->width;
	int32_t copy_height = present->height;
	if (copy_width <= 0 || copy_height <= 0) {
		x = 0;
		y = 0;
		copy_width = width;
		copy_height = height;
	}
	if (x < 0 || y < 0 || x >= width || y >= height)
		return -EINVAL;
	if (x + copy_width > width)
		copy_width = width - x;
	if (y + copy_height > height)
		copy_height = height - y;
	if (copy_width <= 0 || copy_height <= 0)
		return 0;

	if (present->src != nullptr) {
		if (present->src_stride < copy_width * 4)
			return -EINVAL;
		uint8_t* destination = static_cast<uint8_t*>(fBack->Bits())
			+ static_cast<int64_t>(y) * fBack->BytesPerRow()
			+ static_cast<int64_t>(x) * 4;
		kanso_sse2_copy_rows(destination, fBack->BytesPerRow(), present->src,
			present->src_stride, copy_width * 4, copy_height);
	}

	uint8_t* back_row = static_cast<uint8_t*>(fBack->Bits())
		+ static_cast<int64_t>(y) * fBack->BytesPerRow()
		+ static_cast<int64_t>(x) * 4;
	uint8_t* front_row = static_cast<uint8_t*>(fFront->Bits())
		+ static_cast<int64_t>(y) * fFront->BytesPerRow()
		+ static_cast<int64_t>(x) * 4;
	kanso_sse2_copy_rows(front_row, fFront->BytesPerRow(), back_row,
		fBack->BytesPerRow(), copy_width * 4, copy_height);
	Paint(x, y, copy_width, copy_height);
	return 0;
}

int
OzoneWindow::SetCaret(float x, float y, float height)
{
	std::lock_guard<std::mutex> bits(fBits);
	fCaretX = x;
	fCaretY = y;
	if (height > 0)
		fCaretHeight = height;
	return 0;
}

int
OzoneWindow::Paste(char* buffer, int32_t cap, int32_t* out_len)
{
	if (buffer == nullptr || cap < 2 || out_len == nullptr)
		return -EINVAL;
	if (fPasteCredit.load() <= 0)
		return -EPERM;
	if (be_clipboard == nullptr || !be_clipboard->Lock())
		return -EIO;
	fPasteCredit.fetch_sub(1);
	BMessage* data = be_clipboard->Data();
	const void* bytes = nullptr;
	ssize_t size = 0;
	status_t found = B_NAME_NOT_FOUND;
	if (data != nullptr) {
		found = data->FindData("text/plain", B_MIME_TYPE, &bytes, &size);
	}
	if (found != B_OK || bytes == nullptr || size <= 0) {
		be_clipboard->Unlock();
		return -ENOENT;
	}
	int32_t length = int32_t(size);
	int32_t copy = length;
	if (copy > cap - 1)
		copy = cap - 1;
	std::memcpy(buffer, bytes, static_cast<size_t>(copy));
	buffer[copy] = '\0';
	*out_len = length;
	be_clipboard->Unlock();
	if (copy < length)
		return -ENOSPC;
	return 0;
}

void
OzoneWindow::PrepareQuit()
{
	// Called with the window lock held. The window thread deletes this.
	fAlive = false;
	fForceQuit = true;
	if (fImeReply.IsValid()) {
		BMessage stop(B_INPUT_METHOD_EVENT);
		stop.AddInt32("be:opcode", B_INPUT_METHOD_STOPPED);
		fImeReply.SendMessage(&stop);
	}
	{
		std::lock_guard<std::mutex> bits(fBits);
		delete fBack;
		delete fFront;
		fBack = nullptr;
		fFront = nullptr;
	}
	if (fView != nullptr)
		fView->Detach();
	// Quit() from this thread waits for the window thread, and that thread
	// needs the looper lock to leave. Post the quit, drop the lock, then wait.
	thread_id thread = Thread();
	PostMessage(B_QUIT_REQUESTED);
	Unlock();
	status_t status = 0;
	wait_for_thread(thread, &status);
}

void
OzoneView::Buttons(int32_t* buttons, int32_t* modifiers) const
{
	*buttons = 0;
	*modifiers = 0;
	BWindow* window = Window();
	if (window != nullptr && window->CurrentMessage() != nullptr) {
		window->CurrentMessage()->FindInt32("buttons", buttons);
		if (window->CurrentMessage()->FindInt32("modifiers", modifiers) != B_OK)
			*modifiers = ::modifiers();
		return;
	}
	*modifiers = ::modifiers();
}

void
OzoneView::Draw(BRect update)
{
	if (fWindow == nullptr)
		return;
	std::lock_guard<std::mutex> bits(fWindow->fBits);
	if (fWindow->fFront != nullptr && fWindow->fFront->IsValid()) {
		BRect source = update & fWindow->fFront->Bounds();
		if (source.IsValid())
			DrawBitmap(fWindow->fFront, source, source);
		return;
	}
	SetHighColor(ui_color(B_PANEL_BACKGROUND_COLOR));
	FillRect(update);
}

void
OzoneView::FrameResized(float width, float height)
{
	(void)width;
	(void)height;
	if (fWindow != nullptr && !fWindow->fPopup)
		fWindow->NoteBounds();
}

void
OzoneView::MouseDown(BPoint where)
{
	if (fWindow == nullptr)
		return;
	int32_t buttons = 0;
	int32_t modifiers = 0;
	int32_t clicks = 1;
	Buttons(&buttons, &modifiers);
	BWindow* window = Window();
	if (window != nullptr && window->CurrentMessage() != nullptr)
		window->CurrentMessage()->FindInt32("clicks", &clicks);
	int32_t changed = buttons & ~fLastButtons;
	if (changed == 0)
		changed = buttons;
	fLastButtons = buttons;
	SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
	fWindow->NoteMouse(KANSO_OZONE_EVENT_MOUSE_DOWN, where.x, where.y,
		buttons, changed, clicks, modifiers);
}

void
OzoneView::MouseUp(BPoint where)
{
	if (fWindow == nullptr)
		return;
	int32_t remaining = 0;
	int32_t modifiers = 0;
	Buttons(&remaining, &modifiers);
	int32_t released = fLastButtons & ~remaining;
	if (released == 0)
		released = fLastButtons;
	fLastButtons = remaining;
	if (remaining == 0)
		SetMouseEventMask(0, 0);
	fWindow->NoteMouse(KANSO_OZONE_EVENT_MOUSE_UP, where.x, where.y,
		remaining, released, 0, modifiers);
}

void
OzoneView::MouseMoved(BPoint where, uint32 transit, const BMessage* message)
{
	(void)message;
	if (fWindow == nullptr)
		return;
	int32_t buttons = 0;
	int32_t modifiers = 0;
	Buttons(&buttons, &modifiers);
	fLastButtons = buttons;
	int32_t type = KANSO_OZONE_EVENT_MOUSE_MOVE;
	if (transit == B_ENTERED_VIEW)
		type = KANSO_OZONE_EVENT_MOUSE_ENTER;
	else if (transit == B_EXITED_VIEW)
		type = KANSO_OZONE_EVENT_MOUSE_EXIT;
	else if (!KansoOzoneDeliverPointer(transit, buttons, fWindow->fCapture))
		return;
	fWindow->NoteMouse(type, where.x, where.y, buttons, 0, 0, modifiers);
}

void
OzoneView::MessageReceived(BMessage* message)
{
	if (message->WasDropped() && fWindow != nullptr) {
		BPoint where = message->DropPoint();
		ConvertFromScreen(&where);
		fWindow->NoteDrop(where.x, where.y);
		return;
	}
	if (message->what == B_MOUSE_WHEEL_CHANGED && fWindow != nullptr) {
		float dx = 0;
		float dy = 0;
		int32 modifiers = 0;
		message->FindFloat("be:wheel_delta_x", &dx);
		message->FindFloat("be:wheel_delta_y", &dy);
		if (message->FindInt32("modifiers", &modifiers) != B_OK)
			modifiers = ::modifiers();
		BPoint where;
		uint32 buttons = 0;
		GetMouse(&where, &buttons, false);
		fWindow->NoteWheel(where.x, where.y, dx, dy, modifiers);
		return;
	}
	BView::MessageReceived(message);
}

int32
AppThread(void* data)
{
	const char* signature = static_cast<const char*>(data);
	gApp = new OzoneApp(signature);
	// Run does not return. Quit() deletes gApp on the looper thread.
	gApp->Run();
	return 0;
}

int32_t
NextIdLocked()
{
	int32_t tries = 0;
	while (tries < kMaxWindows + 2) {
		gNextId += 1;
		if (gNextId <= 0)
			gNextId = 1;
		bool used = false;
		for (const Slot& slot : gSlots) {
			if (slot.id == gNextId)
				used = true;
		}
		if (!used)
			return gNextId;
		tries += 1;
	}
	return 0;
}

void
Center(int32_t* x, int32_t* y, int32_t width, int32_t height)
{
	BScreen screen(B_MAIN_SCREEN_ID);
	if (!screen.IsValid()) {
		*x = 50;
		*y = 50;
		return;
	}
	BRect frame = screen.Frame();
	*x = int32_t(frame.left + (frame.Width() - width) / 2);
	*y = int32_t(frame.top + (frame.Height() - height) / 2);
}

}  // namespace

int
kanso_ozone_initialize(const char* signature, int32_t* event_fd)
{
	if (event_fd == nullptr)
		return -EINVAL;
	if (gReady) {
		*event_fd = gEventRead;
		return 0;
	}

	const char* use = signature != nullptr ? signature : kDefaultSignature;
	if (!SignatureOk(use))
		return -EINVAL;

	// KANSO_GATE is set by kanso-jaild. The window connection is still
	// BApplication's app_server socket. This platform does not open
	// DISPLAY, WAYLAND_DISPLAY, /dev/dri/card*, or /dev/input.
	(void)std::getenv("KANSO_GATE");

	int pipes[2] = {-1, -1};
	if (pipe2(pipes, O_CLOEXEC | O_NONBLOCK) != 0)
		return -errno;
	gEventRead = pipes[0];
	gEventWrite = pipes[1];

	gInitStatus = B_ERROR;
	gShutdown = false;
	gInitSem = create_sem(0, "ozone app");
	if (gInitSem < 0) {
		close(gEventRead);
		close(gEventWrite);
		gEventRead = -1;
		gEventWrite = -1;
		return -EIO;
	}

	// The signature has to stay alive until ReadyToRun. The thread copies
	// it in the BApplication constructor, which finishes before the sem.
	static char signature_copy[129];
	std::memset(signature_copy, 0, sizeof(signature_copy));
	std::strncpy(signature_copy, use, sizeof(signature_copy) - 1);

	gAppThread = spawn_thread(AppThread, "ozone app", B_NORMAL_PRIORITY,
		signature_copy);
	if (gAppThread < 0 || resume_thread(gAppThread) != B_OK) {
		delete_sem(gInitSem);
		gInitSem = -1;
		close(gEventRead);
		close(gEventWrite);
		gEventRead = -1;
		gEventWrite = -1;
		return -EIO;
	}

	status_t acquired = acquire_sem_etc(gInitSem, 1, B_RELATIVE_TIMEOUT,
		10000000);
	delete_sem(gInitSem);
	gInitSem = -1;
	if (acquired != B_OK || gInitStatus != B_OK) {
		gShutdown = true;
		status_t thread_status = 0;
		wait_for_thread(gAppThread, &thread_status);
		gAppThread = -1;
		close(gEventRead);
		close(gEventWrite);
		gEventRead = -1;
		gEventWrite = -1;
		if (acquired != B_OK)
			return -ETIMEDOUT;
		return -EIO;
	}

	gReady = true;
	*event_fd = gEventRead;
	return 0;
}

void
kanso_ozone_shutdown(void)
{
	std::vector<OzoneWindow*> windows;
	{
		std::lock_guard<std::mutex> guard(gTable);
		for (Slot& slot : gSlots) {
			if (slot.refs == 0 && slot.window != nullptr)
				windows.push_back(slot.window);
			slot.dead = true;
			slot.window = nullptr;
		}
		gSlots.clear();
	}
	for (OzoneWindow* window : windows) {
		if (window->LockWithTimeout(kLockDestroy) == B_OK)
			window->PrepareQuit();
	}

	gShutdown = true;
	gReady = false;
	if (gApp != nullptr && gApp->LockWithTimeout(kLockDestroy) == B_OK) {
		gApp->PostMessage(B_QUIT_REQUESTED);
		gApp->Unlock();
	}
	gApp = nullptr;
	if (gAppThread >= 0) {
		status_t thread_status = 0;
		wait_for_thread(gAppThread, &thread_status);
		gAppThread = -1;
	}
	if (gEventRead >= 0)
		close(gEventRead);
	if (gEventWrite >= 0)
		close(gEventWrite);
	gEventRead = -1;
	gEventWrite = -1;
}

int
kanso_ozone_poll(kanso_ozone_event* events, int32_t max_events)
{
	if (events == nullptr || max_events <= 0)
		return -EINVAL;
	if (gEventRead < 0)
		return -ENOENT;
	int32_t count = 0;
	while (count < max_events) {
		ssize_t got = read(gEventRead, &events[count], sizeof(events[count]));
		if (got < 0 && errno == EINTR)
			continue;
		if (got < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
			break;
		if (got <= 0)
			break;
		if (got != static_cast<ssize_t>(sizeof(events[count])))
			return -EIO;
		count += 1;
	}
	return count;
}

int
kanso_ozone_screen(struct kanso_ozone_screen* screen)
{
	if (!gReady || screen == nullptr)
		return -ENOENT;
	BScreen display(B_MAIN_SCREEN_ID);
	if (!display.IsValid())
		return -ENOENT;
	BRect frame = display.Frame();
	screen->x = int32_t(frame.left);
	screen->y = int32_t(frame.top);
	screen->width = int32_t(frame.Width()) + 1;
	screen->height = int32_t(frame.Height()) + 1;
	color_space space = display.ColorSpace();
	if (space == B_RGBA32 || space == B_RGB32)
		screen->depth = 32;
	else
		screen->depth = 24;
	screen->scale = SystemScale();
	screen->work_x = screen->x;
	screen->work_y = screen->y;
	screen->work_width = screen->width;
	screen->work_height = screen->height;
	BDeskbar bar;
	if (bar.IsRunning()) {
		BRect bar_frame = bar.Frame();
		bool expanded = false;
		int32_t location = int32_t(bar.Location(&expanded));
		KansoOzonePixels work = KansoOzoneWorkArea(frame.left, frame.top,
			frame.right, frame.bottom, bar_frame.left, bar_frame.top,
			bar_frame.right, bar_frame.bottom, location, expanded,
			bar.IsAlwaysOnTop(), bar.IsAutoRaise(), bar.IsAutoHide(),
			bar_frame.IsValid());
		screen->work_x = work.x;
		screen->work_y = work.y;
		screen->work_width = work.width;
		screen->work_height = work.height;
	}
	return 0;
}

int32_t
kanso_ozone_window_create(const kanso_ozone_window_spec* spec)
{
	if (!gReady || spec == nullptr)
		return -ENOENT;
	if (spec->width <= 0 || spec->height <= 0 || spec->width > kMaxEdge
		|| spec->height > kMaxEdge)
		return -EINVAL;

	KansoOzoneWindowPolicy policy = KansoOzonePolicyFor(spec->kind,
		spec->borderless, spec->always_on_top);
	int32_t x = spec->x;
	int32_t y = spec->y;
	bool popup = spec->kind == KANSO_OZONE_WINDOW_POPUP;
	if (!popup && (x < 0 || y < 0))
		Center(&x, &y, spec->width, spec->height);

	const char* title = spec->title;
	if (title == nullptr)
		title = popup ? "" : "Ozone";

	int32_t id = 0;
	{
		std::lock_guard<std::mutex> guard(gTable);
		if (static_cast<int32_t>(gSlots.size()) >= kMaxWindows)
			return -ENOMEM;
		id = NextIdLocked();
	}
	if (id == 0)
		return -ENOMEM;

	BRect frame(x, y, x + spec->width - 1, y + spec->height - 1);
	OzoneWindow* window = new (std::nothrow) OzoneWindow(frame, title,
		static_cast<window_look>(policy.look),
		static_cast<window_feel>(policy.feel), policy.flags, id, popup);
	if (window == nullptr)
		return -ENOMEM;

	{
		std::lock_guard<std::mutex> guard(gTable);
		if (static_cast<int32_t>(gSlots.size()) >= kMaxWindows) {
			if (window->LockWithTimeout(kLockDestroy) == B_OK)
				window->PrepareQuit();
			return -ENOMEM;
		}
		Slot slot;
		slot.window = window;
		slot.id = id;
		slot.refs = 0;
		slot.dead = false;
		gSlots.push_back(slot);
	}
	return id;
}

int
kanso_ozone_window_destroy(int32_t window)
{
	if (!gReady)
		return -ENOENT;
	OzoneWindow* quit = nullptr;
	{
		std::lock_guard<std::mutex> guard(gTable);
		for (auto it = gSlots.begin(); it != gSlots.end(); ++it) {
			if (it->id != window)
				continue;
			it->dead = true;
			if (it->refs == 0) {
				quit = it->window;
				gSlots.erase(it);
			}
			break;
		}
	}
	if (quit == nullptr)
		return 0;
	if (quit->LockWithTimeout(kLockDestroy) != B_OK)
		return -EBUSY;
	quit->PrepareQuit();
	return 0;
}

int
kanso_ozone_window_show(int32_t window, int32_t visible)
{
	return WithWindow(window, kLockUse, [visible](OzoneWindow* native) {
		return native->ShowWindow(visible);
	});
}

int
kanso_ozone_window_set_title(int32_t window, const char* title)
{
	return WithWindow(window, kLockUse, [title](OzoneWindow* native) {
		return native->SetTitleText(title);
	});
}

int
kanso_ozone_window_set_bounds(int32_t window, int32_t x, int32_t y,
	int32_t width, int32_t height)
{
	return WithWindow(window, kLockUse,
		[x, y, width, height](OzoneWindow* native) {
			return native->SetFrame(x, y, width, height);
		});
}

int
kanso_ozone_window_activate(int32_t window)
{
	return WithWindow(window, kLockUse, [](OzoneWindow* native) {
		return native->ActivateWindow();
	});
}

int
kanso_ozone_window_buffer(int32_t window, kanso_ozone_buffer* buffer)
{
	return WithWindow(window, kLockPresent, [buffer](OzoneWindow* native) {
		return native->MapBuffer(buffer);
	});
}

int
kanso_ozone_window_present(int32_t window, const kanso_ozone_present* present)
{
	return WithWindow(window, kLockPresent, [present](OzoneWindow* native) {
		return native->Present(present);
	});
}

int
kanso_ozone_window_set_caret(int32_t window, float x, float y, float height)
{
	return WithWindow(window, kLockUse, [x, y, height](OzoneWindow* native) {
		return native->SetCaret(x, y, height);
	});
}

int
kanso_ozone_window_set_state(int32_t window, int32_t state)
{
	return WithWindow(window, kLockUse, [state](OzoneWindow* native) {
		return native->SetState(state);
	});
}

int
kanso_ozone_window_set_size_limits(int32_t window, int32_t min_width,
	int32_t min_height, int32_t max_width, int32_t max_height)
{
	return WithWindow(window, kLockUse,
		[min_width, min_height, max_width, max_height](OzoneWindow* native) {
			return native->SetLimits(min_width, min_height, max_width,
				max_height);
		});
}

int
kanso_ozone_window_set_cursor(int32_t window, int32_t cursor)
{
	return WithWindow(window, kLockUse, [cursor](OzoneWindow* native) {
		return native->SetCursor(cursor);
	});
}

int
kanso_ozone_window_get_state(int32_t window, int32_t* state)
{
	return WithWindow(window, kLockUse, [state](OzoneWindow* native) {
		return native->CopyState(state);
	});
}

int
kanso_ozone_window_bounds(int32_t window, struct kanso_ozone_bounds* bounds)
{
	return WithWindow(window, kLockUse, [bounds](OzoneWindow* native) {
		return native->CopyBounds(bounds);
	});
}

int
kanso_ozone_window_restored_bounds(int32_t window,
	struct kanso_ozone_bounds* bounds)
{
	return WithWindow(window, kLockUse, [bounds](OzoneWindow* native) {
		return native->CopyRestored(bounds);
	});
}

int
kanso_ozone_window_frame_insets(int32_t window, struct kanso_ozone_insets* insets)
{
	return WithWindow(window, kLockUse, [insets](OzoneWindow* native) {
		return native->CopyInsets(insets);
	});
}

int
kanso_ozone_window_active(int32_t window, int32_t* active)
{
	return WithWindow(window, kLockUse, [active](OzoneWindow* native) {
		return native->CopyActive(active);
	});
}

int
kanso_ozone_window_set_capture(int32_t window, int32_t capture)
{
	return WithWindow(window, kLockUse, [capture](OzoneWindow* native) {
		return native->SetCapture(capture);
	});
}

int
kanso_ozone_clipboard_paste(int32_t window, char* buffer, int32_t cap,
	int32_t* out_len)
{
	return WithWindow(window, kLockUse,
		[buffer, cap, out_len](OzoneWindow* native) {
			return native->Paste(buffer, cap, out_len);
		});
}
