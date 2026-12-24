/*
 * Copyright 2026 Sean Collins, 2 Paws Machine and Engineering.
 * All rights reserved. SCSL.
 */
#include "UserView.h"

#include <math.h>
#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <Application.h>
#include <Bitmap.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <Roster.h>
#include <Window.h>

#include "BarApp.h"


static const float kHMargin = 4.0;
static const uint32 kOpenUsers = 'OpUs';


TUserView::TUserView(float height)
	:
	BView(BRect(-100, -100, -90, -90), "_deskbar_user_",
		B_FOLLOW_LEFT | B_FOLLOW_TOP, B_WILL_DRAW),
	fHeight(height)
{
	ReadName();
}


// Deskbar runs as the signed-in account, so its own uid names it.
void
TUserView::ReadName()
{
	struct passwd* entry = getpwuid(geteuid());
	if (entry != NULL && entry->pw_name != NULL)
		snprintf(fName, sizeof(fName), "%s", entry->pw_name);
	else
		snprintf(fName, sizeof(fName), "%u", (unsigned)geteuid());
}


void
TUserView::AttachedToWindow()
{
	BView::AttachedToWindow();
	SetFont(be_bold_font);
	if (Parent() != NULL)
		AdoptParentColors();
	else
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	// Same as the clock: a replicant drag presents the server's pre-Draw clear.
	SetViewColor(B_TRANSPARENT_COLOR);
	ResizeToPreferred();
}


void
TUserView::GetPreferredSize(float* width, float* height)
{
	*width = ceilf(StringWidth(fName)) + 2 * kHMargin;
	font_height fh;
	GetFontHeight(&fh);
	float text = ceilf(fh.ascent + fh.descent);
	*height = fHeight > text ? fHeight : text;
}


void
TUserView::Draw(BRect /*updateRect*/)
{
	rgb_color bg = Parent() != NULL
		? Parent()->ViewColor() : ui_color(B_PANEL_BACKGROUND_COLOR);
	BRect bounds(Bounds());
	BRect bitmapFrame(0, 0, bounds.IntegerWidth(), bounds.IntegerHeight());
	static BBitmap* bits = NULL;
	if (bits == NULL || bits->Bounds() != bitmapFrame) {
		delete bits;
		bits = new(std::nothrow) BBitmap(bitmapFrame, B_RGB32, true);
		if (bits != NULL && bits->Lock()) {
			bits->AddChild(new BView(bitmapFrame, "user-off", B_FOLLOW_NONE, 0));
			bits->Unlock();
		}
	}
	if (bits == NULL || !bits->Lock())
		return;

	BView* off = bits->ChildAt(0);
	if (off == NULL) {
		bits->Unlock();
		return;
	}

	BFont font;
	GetFont(&font);
	off->SetFont(&font);
	off->SetHighColor(bg);
	off->SetLowColor(bg);
	off->FillRect(off->Bounds());
	off->SetHighUIColor(B_MENU_ITEM_TEXT_COLOR);

	font_height fh;
	off->GetFontHeight(&fh);
	float baseline = floorf((bounds.Height() + 1 - (fh.ascent + fh.descent))
		/ 2 + fh.ascent);
	off->DrawString(fName, BPoint(kHMargin, baseline));
	off->Sync();
	DrawBitmap(bits, bounds);
	bits->Unlock();
}


void
TUserView::MouseDown(BPoint where)
{
	BPopUpMenu* menu = new BPopUpMenu("user", false, false);
	menu->SetFont(be_plain_font);

	char signedIn[96];
	snprintf(signedIn, sizeof(signedIn), "Signed in as %s", fName);
	BMenuItem* item = new BMenuItem(signedIn, NULL);
	item->SetEnabled(false);
	menu->AddItem(item);
	menu->AddSeparatorItem();

	item = new BMenuItem("Switch user", new BMessage(kSwitchUser));
	item->SetTarget(be_app);
	menu->AddItem(item);

	item = new BMenuItem("Sign out", new BMessage(kSignOut));
	item->SetTarget(be_app);
	menu->AddItem(item);

	menu->AddItem(new BMenuItem("Users" B_UTF8_ELLIPSIS,
		new BMessage(kOpenUsers)));

	BPoint at = ConvertToScreen(BPoint(0, Bounds().bottom + 1));
	BMenuItem* chosen = menu->Go(at, false, true);
	if (chosen != NULL && chosen->Message() != NULL) {
		if (chosen->Message()->what == kOpenUsers)
			be_roster->Launch("application/x-vnd.Kanso-Users");
		else
			be_app->PostMessage(chosen->Message());
	}
	delete menu;
}
