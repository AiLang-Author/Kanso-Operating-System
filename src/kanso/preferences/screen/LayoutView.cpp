/*
 * The monitors as they stand next to each other. Drag one to move it, click
 * one to select it.
 */


#include "LayoutView.h"

#include <math.h>
#include <string.h>

#include <algorithm>

#include <Catalog.h>
#include <ControlLook.h>
#include <Font.h>
#include <LayoutUtils.h>
#include <Window.h>

#include <AppServerLink.h>
#include <ServerProtocol.h>

#include "Constants.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Screen"


LayoutView::LayoutView(const char* name)
	:
	BView(name, B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
	fCount(0),
	fHasOriginal(false),
	fSelected(0),
	fDragged(-1)
{
	for (int32 i = 0; i < kMaxCount; i++)
		fSizes[i] = 1;
	SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
	Update();
}


void
LayoutView::Update()
{
	fDragged = -1;
	fCount = 0;

	BPrivate::AppServerLink link;
	link.StartMessage(AS_GET_MONITOR_LAYOUT);
	status_t status;
	int32 count;
	BString ids;
	if (link.FlushWithReply(status) != B_OK || status != B_OK
		|| link.Read<int32>(&count) != B_OK || count > kMaxCount)
		return;

	for (int32 i = 0; i < count; i++) {
		BRect frame;
		if (link.ReadString(fIds[i]) != B_OK
			|| link.ReadString(fLabels[i]) != B_OK
			|| link.Read<BRect>(&frame) != B_OK
			|| link.Read<int32>(&fPixels[i][0]) != B_OK
			|| link.Read<int32>(&fPixels[i][1]) != B_OK
			|| link.Read<float>(&fSizes[i]) != B_OK)
			return;
		fRects[i].x = (int32)frame.left;
		fRects[i].y = (int32)frame.top;
		fRects[i].width = frame.IntegerWidth() + 1;
		fRects[i].height = frame.IntegerHeight() + 1;
	}
	fCount = count;
	for (int32 i = 0; i < count; i++)
		ids << fIds[i] << "\n";
	if (ids != fOriginalIds) {
		// other monitors than before: nothing to go back to
		fOriginalIds = ids;
		fHasOriginal = false;
	}
	if (fSelected >= fCount)
		fSelected = 0;

	if (!fHasOriginal) {
		memcpy(fOriginal, fRects, sizeof(fOriginal));
		memcpy(fOriginalSizes, fSizes, sizeof(fOriginalSizes));
		fHasOriginal = true;
	}
	Invalidate();
}


bool
LayoutView::IsChanged() const
{
	for (int32 i = 0; i < fCount; i++) {
		if (fRects[i].x != fOriginal[i].x || fRects[i].y != fOriginal[i].y
			|| fSizes[i] != fOriginalSizes[i])
			return true;
	}
	return false;
}


void
LayoutView::Revert()
{
	if (!IsChanged())
		return;
	for (int32 i = 0; i < fCount; i++) {
		fRects[i].x = fOriginal[i].x;
		fRects[i].y = fOriginal[i].y;
		fSizes[i] = fOriginalSizes[i];
	}
	_Apply();
	// The places were for the old sizes, and app_server made room.
	for (int32 i = 0; i < fCount; i++) {
		fRects[i].x = fOriginal[i].x;
		fRects[i].y = fOriginal[i].y;
	}
	if (IsChanged())
		_Apply();
}


void
LayoutView::SetSelectedSize(float size)
{
	if (fCount == 0 || fSizes[fSelected] == size)
		return;
	fSizes[fSelected] = size;
	_Apply();
}


void
LayoutView::_Apply()
{
	BPrivate::AppServerLink link;
	link.StartMessage(AS_SET_MONITOR_LAYOUT);
	link.Attach<int32>(fCount);
	for (int32 i = 0; i < fCount; i++) {
		link.AttachString(fIds[i].String());
		link.Attach<BPoint>(BPoint(fRects[i].x, fRects[i].y));
		link.Attach<float>(fSizes[i]);
	}
	status_t status;
	link.FlushWithReply(status);

	// show what it is now, whether that worked or not
	Update();
}


/*!	The layout before the drag decides the scale, so that nothing jumps under
	the pointer. There is room for a monitor on every side.
*/
float
LayoutView::_Scale(BPoint& offset) const
{
	const MonitorRect* rects = fDragged >= 0 ? fBeforeDrag : fRects;
	float width = 1;
	float height = 1;
	float widest = 0;
	float highest = 0;
	for (int32 i = 0; i < fCount; i++) {
		width = std::max(width, (float)rects[i].x + rects[i].width);
		height = std::max(height, (float)rects[i].y + rects[i].height);
		widest = std::max(widest, (float)rects[i].width);
		highest = std::max(highest, (float)rects[i].height);
	}
	BRect bounds(Bounds());
	float scale = std::min((bounds.Width() - 4) / (width + widest),
		(bounds.Height() - 4) / (height + highest));
	offset.x = (bounds.Width() - width * scale) / 2;
	offset.y = (bounds.Height() - height * scale) / 2;
	return scale;
}


BRect
LayoutView::_FrameFor(int32 index) const
{
	BPoint offset;
	float scale = _Scale(offset);
	const MonitorRect& rect = fRects[index];
	return BRect(roundf(offset.x + rect.x * scale),
		roundf(offset.y + rect.y * scale),
		roundf(offset.x + (rect.x + rect.width) * scale) - 1,
		roundf(offset.y + (rect.y + rect.height) * scale) - 1);
}


void
LayoutView::Draw(BRect updateRect)
{
	font_height fontHeight;
	GetFontHeight(&fontHeight);
	float line = ceilf(fontHeight.ascent + fontHeight.descent
		+ fontHeight.leading);

	// the dragged one is on top
	for (int32 step = 0; step <= fCount; step++) {
		int32 i = step < fCount ? step : fDragged;
		if (i < 0 || (step < fCount && i == fDragged))
			continue;

		BRect frame = _FrameFor(i);
		rgb_color color = ui_color(i == fDragged
			? B_CONTROL_HIGHLIGHT_COLOR : B_DESKTOP_COLOR);
		SetHighColor(color);
		FillRect(frame);
		SetHighColor(tint_color(color, B_DARKEN_4_TINT));
		StrokeRect(frame);
		if (i == fSelected) {
			SetHighColor(ui_color(B_KEYBOARD_NAVIGATION_COLOR));
			StrokeRect(frame);
			StrokeRect(frame.InsetByCopy(1, 1));
		}

		BString texts[2];
		texts[0].SetToFormat("%d: %s", (int)i + 1, fLabels[i].String());
		texts[1].SetToFormat("%d \xc3\x97 %d", (int)fPixels[i][0],
			(int)fPixels[i][1]);
		SetLowColor(color);
		SetHighColor(color.IsDark() ? make_color(255, 255, 255)
			: make_color(0, 0, 0));
		float y = frame.top + (frame.Height() - 2 * line) / 2
			+ fontHeight.ascent;
		for (int32 t = 0; t < 2; t++) {
			TruncateString(&texts[t], B_TRUNCATE_END, frame.Width() - 6);
			DrawString(texts[t], BPoint(frame.left
				+ (frame.Width() - StringWidth(texts[t])) / 2, y));
			y += line;
		}
	}
}


void
LayoutView::MouseDown(BPoint where)
{
	int32 buttons = 0;
	if (Window()->CurrentMessage() != NULL)
		Window()->CurrentMessage()->FindInt32("buttons", &buttons);
	if (fCount < 2 || fDragged >= 0 || (buttons & B_PRIMARY_MOUSE_BUTTON) == 0)
		return;

	for (int32 i = 0; i < fCount; i++) {
		if (!_FrameFor(i).Contains(where))
			continue;
		memcpy(fBeforeDrag, fRects, sizeof(fBeforeDrag));
		fDragged = i;
		fDragStart = where;
		if (fSelected != i) {
			fSelected = i;
			Window()->PostMessage(kMsgMonitorSelected);
		}
		SetMouseEventMask(B_POINTER_EVENTS, B_LOCK_WINDOW_FOCUS);
		Invalidate();
		return;
	}
}


void
LayoutView::MouseMoved(BPoint where, uint32 transit,
	const BMessage* dragMessage)
{
	if (fDragged < 0)
		return;
	BPoint offset;
	float scale = _Scale(offset);
	fRects[fDragged].x = fBeforeDrag[fDragged].x
		+ (int32)roundf((where.x - fDragStart.x) / scale);
	fRects[fDragged].y = fBeforeDrag[fDragged].y
		+ (int32)roundf((where.y - fDragStart.y) / scale);
	Invalidate();
}


void
LayoutView::MouseUp(BPoint where)
{
	if (fDragged < 0)
		return;

	// Ends within a few pixels of each other are meant to be even.
	BPoint offset;
	int32 align = (int32)(8 / _Scale(offset));
	int32 dragged = fDragged;
	fDragged = -1;
	if (where != fDragStart) {
		BPrivate::arrange_monitors(fRects, fCount, dragged, align);
		_Apply();
		Window()->PostMessage(kMsgMonitorLayoutChanged);
	}
	Invalidate();
}


BSize
LayoutView::MinSize()
{
	float unit = be_plain_font->Size() / 12;
	return BLayoutUtils::ComposeSize(ExplicitMinSize(),
		BSize(300 * unit, 170 * unit));
}


BSize
LayoutView::MaxSize()
{
	return BLayoutUtils::ComposeSize(ExplicitMaxSize(),
		BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
}


BSize
LayoutView::PreferredSize()
{
	return BLayoutUtils::ComposeSize(ExplicitPreferredSize(), MinSize());
}
