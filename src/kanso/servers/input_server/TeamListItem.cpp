/*
 * Copyright 2004-2008, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Jérôme Duval
 */

#include "TeamListItem.h"

#include <string.h>

#include <ControlLook.h>
#include <FindDirectory.h>
#include <LocaleRoster.h>
#include <Node.h>
#include <NodeInfo.h>
#include <View.h>

#include <tracker_private.h>


bool gLocalizedNamePreferred;


static BRect
icon_rect(icon_size which)
{
	BSize size(16, 16);
	if (which == B_LARGE_ICON)
		size = BSize(32, 32);
	if (be_control_look != NULL)
		size = be_control_look->ComposeIconSize(which);
	return BRect(BPoint(0, 0), size);
}


TeamListItem::TeamListItem(const app_info& info)
	:
	fTeam(info.team),
	fAppInfo(info),
	fMiniIcon(icon_rect(B_MINI_ICON), B_RGBA32),
	fLargeIcon(icon_rect(B_LARGE_ICON), B_RGBA32),
	fFound(false),
	fRefusingToQuit(false),
	fIsApplication(true)
{
	fPath.SetTo(&info.ref);

	BNode node(fPath.Path());
	if (node.InitCheck() == B_OK) {
		BNodeInfo nodeInfo(&node);
		nodeInfo.GetTrackerIcon(&fMiniIcon, B_MINI_ICON);
		nodeInfo.GetTrackerIcon(&fLargeIcon, B_LARGE_ICON);
	}

	CacheLocalizedName();
}


TeamListItem::~TeamListItem()
{
}


void
TeamListItem::CacheLocalizedName()
{
	if (BLocaleRoster::Default()->GetLocalizedFileName(fLocalizedName,
			fAppInfo.ref, true) != B_OK)
		fLocalizedName = fPath.Leaf();
}


static void
draw_icon(BView* owner, const BBitmap& icon, BRect frame)
{
	if (icon.Bits() == NULL || icon.InitCheck() != B_OK)
		return;

	BRect iconFrame(frame);
	iconFrame.Set(iconFrame.left, iconFrame.top + 1,
		iconFrame.left + icon.Bounds().Width(),
		iconFrame.top + icon.Bounds().Height() + 1);
	owner->SetDrawingMode(B_OP_ALPHA);
	owner->SetBlendingMode(B_PIXEL_ALPHA, B_ALPHA_OVERLAY);
	owner->DrawBitmap(&icon, iconFrame);
	owner->SetDrawingMode(B_OP_COPY);
}


void
TeamListItem::DrawItem(BView* owner, BRect frame, bool complete)
{
	rgb_color highlight = ui_color(B_LIST_SELECTED_BACKGROUND_COLOR);
	rgb_color highlightText = ui_color(B_LIST_SELECTED_ITEM_TEXT_COLOR);
	rgb_color text = ui_color(B_LIST_ITEM_TEXT_COLOR);

	rgb_color idealRed = { 255, 0, 0, 0 };
	rgb_color idealBlue = { 0, 0, 255, 0 };
	rgb_color red = mix_color(idealRed, text, 191);
	rgb_color blue = mix_color(idealBlue, text, 191);
	rgb_color highlightRed = mix_color(idealRed, highlightText, 191);
	rgb_color highlightBlue = mix_color(idealBlue, highlightText, 191);

	BRect row(frame);
	if (IsSelected() || complete) {
		owner->SetHighColor(highlight);
		owner->SetLowColor(highlight);
		owner->FillRect(row);
	}

	frame.left += 4;
	draw_icon(owner, fMiniIcon, frame);

	frame.left += fMiniIcon.Bounds().Width();
	if (fRefusingToQuit)
		owner->SetHighColor(IsSelected() ? highlightRed : red);
	else if (IsSystemServer())
		owner->SetHighColor(IsSelected() ? highlightBlue : blue);
	else
		owner->SetHighColor(IsSelected() ? highlightText : text);

	BFont font = be_plain_font;
	font_height finfo;
	font.GetHeight(&finfo);
	owner->SetFont(&font);
	float textHeight = finfo.ascent + finfo.descent + finfo.leading;
	owner->MovePenTo(frame.left + (fMiniIcon.Bounds().Width() / 2),
		frame.top + ((frame.Height() - textHeight) / 2) + finfo.ascent);

	if (gLocalizedNamePreferred)
		owner->DrawString(fLocalizedName.String());
	else
		owner->DrawString(fPath.Leaf());
}


int32
TeamListItem::MinimalHeight()
{
	float spacing = 4;
	if (be_control_look != NULL)
		spacing = be_control_look->DefaultLabelSpacing() / 3.0f;
	return fMiniIcon.Bounds().IntegerHeight() + (int32)spacing;
}


void
TeamListItem::Update(BView* owner, const BFont* font)
{
	BListItem::Update(owner, font);
	if (Height() < MinimalHeight())
		SetHeight(MinimalHeight());
}


bool
TeamListItem::IsSystemServer()
{
	static bool firstCall = true;
	static BPath systemServersPath;
	static BPath trackerPath;
	static BPath deskbarPath;

	if (firstCall) {
		find_directory(B_SYSTEM_SERVERS_DIRECTORY, &systemServersPath);
		find_directory(B_SYSTEM_DIRECTORY, &trackerPath);
		trackerPath.Append("FileManager");
		find_directory(B_SYSTEM_DIRECTORY, &deskbarPath);
		deskbarPath.Append("Deskbar");
		firstCall = false;
	}

	if (strcmp(fAppInfo.signature, kTrackerSignature) == 0)
		return true;
	if (strcmp(fAppInfo.signature, kDeskbarSignature) == 0)
		return true;

	const char* args = fPath.Path();
	if (args == NULL)
		return false;
	if (systemServersPath.Path() != NULL
		&& strncmp(systemServersPath.Path(), args,
			strlen(systemServersPath.Path())) == 0)
		return true;
	if (trackerPath.Path() != NULL
		&& strncmp(trackerPath.Path(), args, strlen(trackerPath.Path())) == 0)
		return true;
	if (deskbarPath.Path() != NULL
		&& strncmp(deskbarPath.Path(), args, strlen(deskbarPath.Path())) == 0)
		return true;
	return false;
}


void
TeamListItem::SetRefusingToQuit(bool refusing)
{
	fRefusingToQuit = refusing;
}


bool
TeamListItem::IsRefusingToQuit()
{
	return fRefusingToQuit;
}
