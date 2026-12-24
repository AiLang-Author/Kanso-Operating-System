#include "cursor_map.h"
#include "frame_metrics.h"
#include "kanso_ozone.h"
#include "sse2_blit.h"
#include "window_policy.h"
#include "work_area.h"

#include <Cursor.h>
#include <Deskbar.h>
#include <View.h>
#include <Window.h>

#include <cstdio>
#include <cstring>
#include <cstdint>

namespace {

int gFails = 0;

void
Expect(bool condition, const char* message)
{
	if (condition)
		return;
	std::fprintf(stderr, "fail: %s\n", message);
	gFails += 1;
}

void
ExpectBytes(const uint8_t* got, const uint8_t* want, int32_t count,
	const char* message)
{
	if (std::memcmp(got, want, static_cast<size_t>(count)) == 0)
		return;
	std::fprintf(stderr, "fail: %s\n", message);
	gFails += 1;
}

void
TestFill()
{
	uint8_t row[68];
	std::memset(row, 0x5a, sizeof(row));
	kanso_sse2_fill_rows(row, 68, 68, 1, 0x11223344u);
	uint8_t want[68];
	int32_t index = 0;
	while (index < 68) {
		want[index] = static_cast<uint8_t>(0x11223344u >> ((index & 3) * 8));
		index += 1;
	}
	ExpectBytes(row, want, 68, "17-pixel fill");

	uint8_t one[4] = {0, 0, 0, 0};
	kanso_sse2_fill_rows(one, 4, 4, 1, 0x04030201u);
	uint8_t one_want[4] = {0x01, 0x02, 0x03, 0x04};
	ExpectBytes(one, one_want, 4, "1-pixel fill");

	uint8_t seven[28];
	std::memset(seven, 0, sizeof(seven));
	kanso_sse2_fill_rows(seven, 28, 28, 1, 0xaabbccddu);
	uint8_t seven_want[28];
	index = 0;
	while (index < 28) {
		seven_want[index] = static_cast<uint8_t>(
			0xaabbccddu >> ((index & 3) * 8));
		index += 1;
	}
	ExpectBytes(seven, seven_want, 28, "7-pixel fill");

	uint8_t untouched[4] = {9, 9, 9, 9};
	kanso_sse2_fill_rows(nullptr, 4, 4, 1, 1);
	kanso_sse2_fill_rows(untouched, 4, 0, 1, 1);
	kanso_sse2_fill_rows(untouched, 4, 4, 0, 1);
	uint8_t still[4] = {9, 9, 9, 9};
	ExpectBytes(untouched, still, 4, "fill ignores an empty size");
}

void
TestCopy()
{
	uint8_t src[64];
	uint8_t dst[40];
	int32_t index = 0;
	while (index < 64) {
		src[index] = static_cast<uint8_t>(index + 1);
		index += 1;
	}
	std::memset(dst, 0x5a, sizeof(dst));
	kanso_sse2_copy_rows(dst, 20, src, 32, 12, 2);

	uint8_t want[40];
	std::memset(want, 0x5a, sizeof(want));
	std::memcpy(want, src, 12);
	std::memcpy(want + 20, src + 32, 12);
	ExpectBytes(dst, want, 40, "copy with a stride larger than the row");

	uint8_t src_one[4] = {1, 2, 3, 4};
	uint8_t dst_one[4] = {0, 0, 0, 0};
	kanso_sse2_copy_rows(dst_one, 4, src_one, 4, 4, 1);
	ExpectBytes(dst_one, src_one, 4, "1-pixel copy");

	uint8_t src_seven[28];
	uint8_t dst_seven[28];
	index = 0;
	while (index < 28) {
		src_seven[index] = static_cast<uint8_t>(200 - index);
		index += 1;
	}
	std::memset(dst_seven, 0, sizeof(dst_seven));
	kanso_sse2_copy_rows(dst_seven, 28, src_seven, 28, 28, 1);
	ExpectBytes(dst_seven, src_seven, 28, "7-pixel copy");

	uint8_t keep[4] = {3, 3, 3, 3};
	kanso_sse2_copy_rows(nullptr, 4, src_one, 4, 4, 1);
	kanso_sse2_copy_rows(keep, 4, nullptr, 4, 4, 1);
	kanso_sse2_copy_rows(keep, 4, src_one, 4, 0, 1);
	kanso_sse2_copy_rows(keep, 4, src_one, 4, 4, 0);
	uint8_t keep_want[4] = {3, 3, 3, 3};
	ExpectBytes(keep, keep_want, 4, "copy ignores an empty size");
}

void
ExpectPolicy(int32_t kind, int borderless, int always_on_top, int32_t look,
	int32_t feel, uint32_t flags, const char* message)
{
	KansoOzoneWindowPolicy policy = KansoOzonePolicyFor(kind, borderless,
		always_on_top);
	if (policy.look == look && policy.feel == feel && policy.flags == flags)
		return;
	std::fprintf(stderr, "fail: %s look %d feel %d flags %#x\n", message,
		policy.look, policy.feel, policy.flags);
	gFails += 1;
}

void
TestPolicy()
{
	Expect(B_TITLED_WINDOW_LOOK == 1, "titled look");
	Expect(B_NO_BORDER_WINDOW_LOOK == 19, "borderless look");
	Expect(B_NORMAL_WINDOW_FEEL == 0, "normal feel");
	Expect(B_FLOATING_APP_WINDOW_FEEL == 4, "floating app feel");
	Expect(B_FLOATING_ALL_WINDOW_FEEL == 6, "floating all feel");
	Expect(B_ASYNCHRONOUS_CONTROLS == 0x00080000, "async controls");

	uint32_t popup = B_AVOID_FOCUS | B_NO_WORKSPACE_ACTIVATION
		| B_NOT_ANCHORED_ON_ACTIVATE | B_NOT_MOVABLE | B_NOT_RESIZABLE
		| B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE;
	ExpectPolicy(KANSO_OZONE_WINDOW_POPUP, 0, 1, B_NO_BORDER_WINDOW_LOOK,
		B_FLOATING_APP_WINDOW_FEEL, popup, "popup ignores border and top");

	uint32_t dialog = B_ASYNCHRONOUS_CONTROLS | B_NOT_ZOOMABLE
		| B_NOT_MINIMIZABLE;
	ExpectPolicy(KANSO_OZONE_WINDOW_DIALOG, 1, 1, B_TITLED_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL, dialog, "dialog");

	uint32_t invisible = B_AVOID_FOCUS | B_NO_WORKSPACE_ACTIVATION
		| B_NOT_MOVABLE | B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE;
	Expect((invisible & B_NOT_ANCHORED_ON_ACTIVATE) == 0,
		"invisible is anchored");
	ExpectPolicy(KANSO_OZONE_WINDOW_INVISIBLE, 0, 0, B_NO_BORDER_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL, invisible, "invisible");

	ExpectPolicy(KANSO_OZONE_WINDOW_TOPLEVEL, 0, 0, B_TITLED_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL, B_ASYNCHRONOUS_CONTROLS, "toplevel");
	ExpectPolicy(KANSO_OZONE_WINDOW_TOPLEVEL, 1, 0, B_NO_BORDER_WINDOW_LOOK,
		B_NORMAL_WINDOW_FEEL, B_ASYNCHRONOUS_CONTROLS, "borderless toplevel");
	ExpectPolicy(KANSO_OZONE_WINDOW_TOPLEVEL, 0, 1, B_TITLED_WINDOW_LOOK,
		B_FLOATING_ALL_WINDOW_FEEL, B_ASYNCHRONOUS_CONTROLS, "topmost toplevel");
}

void
TestPasteChord()
{
	char vee[] = {'v', '\0'};
	char capital[] = {'V', '\0'};
	char two[] = {'v', 'v'};
	Expect(KansoOzonePasteChord(B_COMMAND_KEY, 'v', nullptr, 0),
		"command raw v");
	Expect(KansoOzonePasteChord(B_CONTROL_KEY, 'V', nullptr, 0),
		"control raw V");
	Expect(KansoOzonePasteChord(B_COMMAND_KEY, 0, vee, 1), "command byte v");
	Expect(KansoOzonePasteChord(B_CONTROL_KEY, 0, capital, 1),
		"control byte V");
	Expect(!KansoOzonePasteChord(B_SHIFT_KEY, 'v', vee, 1), "shift is not a paste");
	Expect(!KansoOzonePasteChord(B_COMMAND_KEY, 'x', nullptr, 0),
		"command x");
	Expect(!KansoOzonePasteChord(B_COMMAND_KEY, 0, two, 2), "two bytes");
	Expect(!KansoOzonePasteChord(B_COMMAND_KEY, 0, nullptr, 1), "null bytes");
	Expect(!KansoOzonePasteChord(0, 'v', vee, 1), "no modifier");
}

void
ExpectCursor(int32_t cursor, int32_t native, const char* message)
{
	bool known = false;
	int32_t got = KansoOzoneNativeCursor(cursor, &known);
	if (known && got == native)
		return;
	std::fprintf(stderr, "fail: %s cursor %d known %d\n", message, got,
		known ? 1 : 0);
	gFails += 1;
}

void
TestCursors()
{
	ExpectCursor(KANSO_OZONE_CURSOR_DEFAULT, B_CURSOR_ID_SYSTEM_DEFAULT,
		"default");
	ExpectCursor(KANSO_OZONE_CURSOR_IBEAM, B_CURSOR_ID_I_BEAM, "ibeam");
	ExpectCursor(KANSO_OZONE_CURSOR_HAND, B_CURSOR_ID_FOLLOW_LINK, "hand");
	ExpectCursor(KANSO_OZONE_CURSOR_WAIT, B_CURSOR_ID_PROGRESS, "wait");
	ExpectCursor(KANSO_OZONE_CURSOR_COLUMN_RESIZE, B_CURSOR_ID_RESIZE_EAST_WEST,
		"column");
	ExpectCursor(KANSO_OZONE_CURSOR_NONE, B_CURSOR_ID_NO_CURSOR, "none");
	ExpectCursor(KANSO_OZONE_CURSOR_ZOOM_IN, B_CURSOR_ID_ZOOM_IN, "zoom in");
	bool known = true;
	KansoOzoneNativeCursor(999, &known);
	Expect(!known, "unknown cursor");
}

void
ExpectPixels(KansoOzonePixels got, int32_t x, int32_t y, int32_t width,
	int32_t height, const char* message)
{
	if (got.x == x && got.y == y && got.width == width && got.height == height)
		return;
	std::fprintf(stderr, "fail: %s got %d,%d %dx%d\n", message, got.x, got.y,
		got.width, got.height);
	gFails += 1;
}

void
TestFrames()
{
	KansoOzonePixels ten = KansoOzonePixelsFromEdges(10, 20, 19, 29);
	ExpectPixels(ten, 10, 20, 10, 10, "10 pixel span");
	KansoOzonePixels empty = KansoOzonePixelsFromEdges(5, 5, 4, 4);
	ExpectPixels(empty, 5, 5, 0, 0, "inverted span");

	KansoOzoneInsets gap = KansoOzoneFrameInsets(5, 25, 200, 100, 0, 0, 205,
		105);
	Expect(gap.left == 5 && gap.top == 25 && gap.right == 5 && gap.bottom == 5,
		"decorator insets");
	KansoOzoneInsets none = KansoOzoneFrameInsets(5, 25, 200, 100, 5, 25, 200,
		100);
	Expect(none.left == 0 && none.top == 0 && none.right == 0
		&& none.bottom == 0, "borderless insets");
	KansoOzoneInsets outside = KansoOzoneFrameInsets(5, 25, 200, 100, 10, 30,
		190, 90);
	Expect(outside.left == 0 && outside.top == 0 && outside.right == 0
		&& outside.bottom == 0, "decorator inside the client");

	KansoOzonePixels current;
	current.x = 10;
	current.y = 20;
	current.width = 100;
	current.height = 80;
	KansoOzonePixels saved;
	saved.x = 1;
	saved.y = 2;
	saved.width = 300;
	saved.height = 200;
	KansoOzonePixels out;
	Expect(KansoOzoneRestoredPixels(KANSO_OZONE_STATE_NORMAL,
		KANSO_OZONE_STATE_MAXIMIZED, current, false, saved, &out),
		"normal restore");
	ExpectPixels(out, 10, 20, 100, 80, "normal uses current");
	Expect(KansoOzoneRestoredPixels(KANSO_OZONE_STATE_MAXIMIZED,
		KANSO_OZONE_STATE_NORMAL, current, true, saved, &out),
		"maximized restore");
	ExpectPixels(out, 1, 2, 300, 200, "maximized uses saved");
	Expect(!KansoOzoneRestoredPixels(KANSO_OZONE_STATE_MAXIMIZED,
		KANSO_OZONE_STATE_NORMAL, current, false, saved, &out),
		"maximized without a saved frame");
	Expect(KansoOzoneRestoredPixels(KANSO_OZONE_STATE_FULLSCREEN,
		KANSO_OZONE_STATE_NORMAL, current, true, saved, &out),
		"fullscreen restore");
	ExpectPixels(out, 1, 2, 300, 200, "fullscreen uses saved");
	Expect(KansoOzoneRestoredPixels(KANSO_OZONE_STATE_MINIMIZED,
		KANSO_OZONE_STATE_NORMAL, current, false, saved, &out),
		"minimized from normal");
	ExpectPixels(out, 10, 20, 100, 80, "minimized normal uses current");
	Expect(KansoOzoneRestoredPixels(KANSO_OZONE_STATE_MINIMIZED,
		KANSO_OZONE_STATE_MAXIMIZED, current, true, saved, &out),
		"minimized from maximized");
	ExpectPixels(out, 1, 2, 300, 200, "minimized maximized uses saved");
	Expect(!KansoOzoneRestoredPixels(KANSO_OZONE_STATE_MINIMIZED,
		KANSO_OZONE_STATE_MAXIMIZED, current, false, saved, &out),
		"minimized maximized without a saved frame");
	Expect(!KansoOzoneRestoredPixels(KANSO_OZONE_STATE_NORMAL,
		KANSO_OZONE_STATE_NORMAL, current, false, saved, nullptr),
		"restore needs an output");
}

void
TestWorkArea()
{
	KansoOzonePixels top = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 0, 1365, 20,
		B_DESKBAR_TOP, true, false, false, false, true);
	ExpectPixels(top, 0, 22, 1366, 746, "top deskbar");

	KansoOzonePixels bottom = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 740, 1365,
		767, B_DESKBAR_BOTTOM, true, false, false, false, true);
	ExpectPixels(bottom, 0, 0, 1366, 739, "bottom deskbar");

	KansoOzonePixels left = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 0, 40, 767,
		B_DESKBAR_LEFT_TOP, true, false, false, false, true);
	ExpectPixels(left, 42, 0, 1324, 768, "expanded left deskbar");

	KansoOzonePixels left_bar = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 0, 1365,
		20, B_DESKBAR_LEFT_TOP, false, false, false, false, true);
	ExpectPixels(left_bar, 0, 22, 1366, 746, "unexpanded left deskbar");

	KansoOzonePixels right = KansoOzoneWorkArea(0, 0, 1365, 767, 1320, 0, 1365,
		767, B_DESKBAR_RIGHT_TOP, true, false, false, false, true);
	ExpectPixels(right, 0, 0, 1319, 768, "expanded right deskbar");

	KansoOzonePixels right_bar = KansoOzoneWorkArea(0, 0, 1365, 767, 1320, 0,
		1365, 20, B_DESKBAR_RIGHT_TOP, false, false, false, false, true);
	ExpectPixels(right_bar, 0, 0, 1366, 768, "unexpanded right deskbar");

	KansoOzonePixels floating = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 0, 40,
		767, B_DESKBAR_LEFT_TOP, true, true, false, false, true);
	ExpectPixels(floating, 0, 0, 1366, 768, "always-on-top deskbar");

	KansoOzonePixels hidden = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 0, 1365,
		20, B_DESKBAR_TOP, true, false, false, true, true);
	ExpectPixels(hidden, 0, 0, 1366, 768, "auto-hide deskbar");

	KansoOzonePixels missing = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 0, 0, 0,
		B_DESKBAR_TOP, true, false, false, false, false);
	ExpectPixels(missing, 0, 0, 1366, 768, "no deskbar");

	KansoOzonePixels covered = KansoOzoneWorkArea(0, 0, 1365, 767, 0, 0, 1365,
		900, B_DESKBAR_TOP, true, false, false, false, true);
	ExpectPixels(covered, 0, 0, 1366, 768, "deskbar covers the screen");
}

void
TestPointerHold()
{
	Expect(!KansoOzoneDeliverPointer(B_OUTSIDE_VIEW, 0, false),
		"outside with no buttons");
	Expect(KansoOzoneDeliverPointer(B_OUTSIDE_VIEW, 0, true),
		"outside while captured");
	Expect(KansoOzoneDeliverPointer(B_OUTSIDE_VIEW, 1, false),
		"outside with a button");
	Expect(KansoOzoneDeliverPointer(B_INSIDE_VIEW, 0, false), "inside");
	Expect(KansoOzoneDeliverPointer(B_ENTERED_VIEW, 0, false), "entered");
}

void
TestDenied()
{
	Expect(kanso_ozone_read_framebuffer() == -EPERM, "read framebuffer");
	Expect(kanso_ozone_inject_input() == -EPERM, "inject input");
	Expect(kanso_ozone_clipboard_put() == -EPERM, "clipboard put");
	Expect(kanso_ozone_start_drag() == -EPERM, "start drag");
	Expect(sizeof(kanso_ozone_event) <= 512, "event fits one pipe write");
}

}  // namespace

int
main()
{
	TestFill();
	TestCopy();
	TestPolicy();
	TestPasteChord();
	TestCursors();
	TestFrames();
	TestWorkArea();
	TestPointerHold();
	TestDenied();
	if (gFails != 0) {
		std::fprintf(stderr, "%d ozone checks failed\n", gFails);
		return 1;
	}
	return 0;
}
