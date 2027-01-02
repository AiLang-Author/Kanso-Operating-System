/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "ListPane.h"

#include <algorithm>
#include <math.h>

#include <Button.h>
#include <ControlLook.h>
#include <GroupLayout.h>
#include <LayoutBuilder.h>
#include <ScrollView.h>
#include <SpaceLayoutItem.h>


static const uint32 kMsgSelected = 'lpsl';


class EntryItem : public BListItem {
public:
	EntryItem(const Entry& entry, bool real)
		:
		fEntry(entry)
	{
		SetEnabled(real);
	}

	virtual void Update(BView* owner, const BFont* font)
	{
		BListItem::Update(owner, font);
		font_height height;
		font->GetHeight(&height);
		fLine = ceilf(height.ascent + height.descent + height.leading);
		fAscent = ceilf(height.ascent);
		SetHeight(fLine * (fEntry.detail.IsEmpty() ? 1 : 1.9f)
			+ fLine * 0.7f);
	}

	virtual void DrawItem(BView* owner, BRect frame, bool complete)
	{
		rgb_color low = owner->LowColor();
		rgb_color high = owner->HighColor();
		bool selected = IsSelected() && IsEnabled();
		rgb_color back = selected ? ui_color(B_LIST_SELECTED_BACKGROUND_COLOR)
			: ui_color(B_LIST_BACKGROUND_COLOR);
		rgb_color text = ui_color(selected ? B_LIST_SELECTED_ITEM_TEXT_COLOR
			: B_LIST_ITEM_TEXT_COLOR);
		if (selected || complete) {
			owner->SetLowColor(back);
			owner->FillRect(frame, B_SOLID_LOW);
		}
		owner->SetLowColor(back);

		float left = frame.left + fLine * 0.5f;
		if (fEntry.bars >= 0) {
			_DrawBars(owner, BRect(left, frame.top + fLine * 0.45f,
				left + fLine * 1.2f, frame.top + fLine * 1.45f), text, back);
			left += fLine * 1.7f;
			_DrawPadlock(owner, BRect(left, frame.top + fLine * 0.4f,
				left + fLine * 0.8f, frame.top + fLine * 1.45f), text, back);
			left += fLine * 1.4f;
		}

		BFont font;
		owner->GetFont(&font);
		float right = frame.right - fLine * 0.5f - left;
		float top = frame.top + fLine * 0.35f;
		BString title(fEntry.title);
		owner->TruncateString(&title, B_TRUNCATE_END, right);
		owner->SetHighColor(IsEnabled() ? text : mix_color(text, back, 110));
		owner->DrawString(title, BPoint(left, top + fAscent));
		if (!fEntry.detail.IsEmpty()) {
			owner->SetFontSize(font.Size() * 0.9f);
			BString detail(fEntry.detail);
			owner->TruncateString(&detail, B_TRUNCATE_END, right);
			owner->SetHighColor(mix_color(text, back, 70));
			owner->DrawString(detail, BPoint(left, top + fLine + fAscent));
			owner->SetFont(&font);
		}
		owner->SetLowColor(low);
		owner->SetHighColor(high);
	}

private:
	// Four bars, the reached ones in full ink.
	void _DrawBars(BView* owner, BRect box, rgb_color ink, rgb_color back)
	{
		float step = box.Width() / 4;
		for (int i = 0; i < 4; i++) {
			BRect bar(floorf(box.left + i * step),
				floorf(box.bottom - box.Height() * (i + 1) / 4),
				0, box.bottom);
			bar.right = bar.left + std::max(1.0f, floorf(step * 0.6f));
			owner->SetHighColor(i < fEntry.bars ? ink
				: mix_color(ink, back, 195));
			owner->FillRect(bar);
		}
	}

	// Closed for a network with a password. Open has its shackle to the
	// side and an empty body, so it differs in shape, not in color alone.
	void _DrawPadlock(BView* owner, BRect box, rgb_color ink, rgb_color back)
	{
		BRect body(box.left, floorf(box.top + box.Height() * 0.45f),
			box.right, box.bottom);
		float inset = floorf(box.Width() * 0.18f);
		BRect shackle(box.left + inset, box.top, box.right - inset,
			body.top + box.Height() * 0.35f);
		if (!fEntry.secure)
			shackle.OffsetBy(box.Width() * 0.55f, 0);
		uint32 flags = owner->Flags();
		owner->SetFlags(flags | B_SUBPIXEL_PRECISE);
		owner->SetHighColor(ink);
		owner->SetPenSize(1.5f);
		owner->StrokeArc(shackle, 0, 180);
		float middle = (shackle.top + shackle.bottom) / 2;
		owner->StrokeLine(BPoint(shackle.left, middle),
			BPoint(shackle.left, body.top));
		if (fEntry.secure) {
			owner->StrokeLine(BPoint(shackle.right, middle),
				BPoint(shackle.right, body.top));
			owner->FillRect(body);
		} else {
			owner->SetPenSize(1);
			owner->StrokeRect(body);
		}
		owner->SetPenSize(1);
		owner->SetFlags(flags);
	}

	Entry	fEntry;
	float	fLine = 16;
	float	fAscent = 12;
};


ListPane::ListPane(SettingsWindow* window)
	:
	BGroupView(B_HORIZONTAL, B_USE_DEFAULT_SPACING),
	fWindow(window),
	fFilled(false)
{
	fList = new BListView("list");
	fList->SetSelectionMessage(new BMessage(kMsgSelected));
	BScrollView* scroll = new BScrollView("list scroll", fList, 0, false,
		true, B_FANCY_BORDER);
	float em = be_plain_font->Size();
	scroll->SetExplicitMinSize(BSize(em * 24, em * 11));
	fButtonColumn = new BGroupView(B_VERTICAL, B_USE_SMALL_SPACING);
	fButtonColumn->GroupLayout()->AddItem(BSpaceLayoutItem::CreateGlue());
	fListColumn = new BGroupView(B_VERTICAL, B_USE_SMALL_SPACING);
	// A line of text under the list must not hold back its width.
	fListColumn->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNLIMITED));
	fListColumn->GroupLayout()->AddView(scroll, 1);
	GroupLayout()->AddView(fListColumn, 1);
	GroupLayout()->AddView(fButtonColumn, 0);
}


void
ListPane::AttachedToWindow()
{
	BGroupView::AttachedToWindow();
	AdoptParentColors();
	fList->SetTarget(this);
	for (BButton* button : fButtons)
		button->SetTarget(this);
	Refresh();
}


void
ListPane::MessageReceived(BMessage* message)
{
	if (message->what == kMsgSelected)
		SelectionChanged();
	else
		BGroupView::MessageReceived(message);
}


BButton*
ListPane::AddButton(const char* label, uint32 what)
{
	BButton* button = new BButton(label, label, new BMessage(what));
	button->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	fButtonColumn->GroupLayout()->AddView(fButtons.size(), button);
	fButtons.push_back(button);
	return button;
}


void
ListPane::AddBelow(BView* view)
{
	fListColumn->GroupLayout()->AddView(view, 0);
}


void
ListPane::SetEntries(const std::vector<Entry>& entries, const char* whenEmpty)
{
	if (fFilled && entries == fEntries) {
		SelectionChanged();
		return;
	}
	fFilled = true;

	BString key;
	if (const Entry* selected = Selected())
		key = selected->key;
	BPoint place = fList->Bounds().LeftTop();

	fEntries = entries;
	while (fList->CountItems() > 0)
		delete fList->RemoveItem((int32)0);
	for (const Entry& entry : fEntries)
		fList->AddItem(new EntryItem(entry, true));
	if (fEntries.empty()) {
		Entry nothing;
		nothing.title = whenEmpty;
		fList->AddItem(new EntryItem(nothing, false));
	}
	for (size_t i = 0; i < fEntries.size(); i++) {
		if (!key.IsEmpty() && fEntries[i].key == key)
			fList->Select(i);
	}
	// A new list must not lose the place somebody scrolled to.
	fList->ScrollTo(place);
	SelectionChanged();
}


const Entry*
ListPane::Selected() const
{
	int32 index = fList->CurrentSelection();
	return index >= 0 && index < (int32)fEntries.size()
		? &fEntries[index] : NULL;
}
