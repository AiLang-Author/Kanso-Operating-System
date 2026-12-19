/*
 * Copyright 2000, Georges-Edouard Berenger. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "Utilities.h"
#include "PCWorld.h"
#include "ProcessController.h"
#include "icons.h"

#include <AppMisc.h>
#include <Alert.h>
#include <Bitmap.h>
#include <ControlLook.h>
#include <Deskbar.h>
#include <FindDirectory.h>
#include <NodeInfo.h>
#include <Path.h>
#include <Roster.h>
#include <Screen.h>
#include <Window.h>

#include <stdio.h>
#include <string.h>

#include <InterfaceDefs.h>


bool
get_team_name_and_icon(info_pack& infoPack, bool icon)
{
	BPath systemPath;
	find_directory(B_BEOS_SYSTEM_DIRECTORY, &systemPath);

	bool nameFromArgs = false;
	bool tryTrackerIcon = true;

	for (int len = strlen(infoPack.team_info.args) - 1;
			len >= 0 && infoPack.team_info.args[len] == ' '; len--) {
		infoPack.team_info.args[len] = 0;
	}

	app_info info;
	status_t status = be_roster->GetRunningAppInfo(infoPack.team_info.team, &info);
	if (status != B_OK) {
		if (infoPack.team_info.team == B_SYSTEM_TEAM) {
			// Get icon and name from kernel image
			system_info	systemInfo;
			get_system_info(&systemInfo);

			BPath kernelPath(systemPath);
			kernelPath.Append(systemInfo.kernel_name);
			get_ref_for_path(kernelPath.Path(), &info.ref);
			nameFromArgs = true;
		} else {
			status = BPrivate::get_app_ref(infoPack.team_info.team, &info.ref);
			nameFromArgs = true;
			tryTrackerIcon = (status == B_OK);
		}
	}

	strncpy(infoPack.team_name, nameFromArgs ? infoPack.team_info.args : info.ref.name,
		B_PATH_NAME_LENGTH - 1);

	if (icon) {
		infoPack.team_icon = new BBitmap(BRect(BPoint(0, 0),
			be_control_look->ComposeIconSize(B_MINI_ICON)), B_RGBA32);
		if (!tryTrackerIcon
			|| BNodeInfo::GetTrackerIcon(&info.ref, infoPack.team_icon,
				(icon_size)-1) != B_OK) {
			BMimeType genericAppType(B_APP_MIME_TYPE);
			status = genericAppType.GetIcon(infoPack.team_icon,
				(icon_size)(infoPack.team_icon->Bounds().IntegerWidth() + 1));
			// failed to get icon
			if (status != B_OK) {
				delete infoPack.team_icon;
				infoPack.team_icon = NULL;
				return false;
			}
		}
	} else
		infoPack.team_icon = NULL;

	return true;
}


static bool
suffix_is(const char* name, const char* suffix)
{
	size_t nameLen = strlen(name);
	size_t suffixLen = strlen(suffix);
	return nameLen >= suffixLen
		&& strcmp(name + nameLen - suffixLen, suffix) == 0;
}


static void
team_base_name(const char* path, char* out, size_t outSize)
{
	if (path == NULL)
		path = "";
	const char* slash = strrchr(path, '/');
	const char* base = slash != NULL ? slash + 1 : path;
	size_t i = 0;
	while (base[i] != '\0' && base[i] != ' ' && i + 1 < outSize) {
		out[i] = base[i];
		i++;
	}
	out[i] = '\0';
}


static bool
name_is_system(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	if (strcmp(name, "registrar") == 0 || strcmp(name, "init") == 0
		|| strcmp(name, "sshd") == 0 || strcmp(name, "login") == 0
		|| strcmp(name, "dropbear") == 0 || strcmp(name, "getty") == 0
		|| strcmp(name, "kanso-svc") == 0 || strcmp(name, "kanso-jaild") == 0
		|| strcmp(name, "kanso-boot.sh") == 0
		|| strcmp(name, "kpac-activate") == 0
		|| strcmp(name, "media_presenter") == 0)
		return true;
	if (strncmp(name, "postgres", 8) == 0)
		return true;
	if (suffix_is(name, "_server") || suffix_is(name, "_daemon"))
		return true;
	return false;
}


bool
team_is_system(const team_info& info)
{
	if (info.team == B_SYSTEM_TEAM)
		return true;
	// Installer --helper and the same pattern stay off the quit list.
	if (strstr(info.args, "--helper") != NULL)
		return true;
	char base[B_OS_NAME_LENGTH];
	team_base_name(info.args[0] != '\0' ? info.args : info.name, base,
		sizeof(base));
	if (name_is_system(base) || name_is_system(info.name))
		return true;
	return false;
}


static BRect sDeskbarFrame;
static bool sHaveDeskbar = false;


void
remember_deskbar_frame()
{
	sHaveDeskbar = false;
	BRect frame;
	if (get_deskbar_frame(&frame) != B_OK)
		return;
	if (frame.Width() < 1 || frame.Height() < 1)
		return;
	sDeskbarFrame = frame;
	sHaveDeskbar = true;
}


static void
inset_work_area(BRect& work, BRect bar)
{
	if (bar.Width() < 1 || bar.Height() < 1)
		return;

	const float wide = work.Width() * 0.5f;
	const float tall = work.Height() * 0.5f;
	if (bar.Width() >= wide && bar.bottom >= work.bottom - 2)
		work.bottom = bar.top - 1;
	else if (bar.Width() >= wide && bar.top <= work.top + 2)
		work.top = bar.bottom + 1;
	else if (bar.Height() >= tall && bar.right >= work.right - 2)
		work.right = bar.left - 1;
	else if (bar.Height() >= tall && bar.left <= work.left + 2)
		work.left = bar.right + 1;
}


BRect
deskbar_work_area()
{
	BScreen screen;
	BRect work = screen.Frame();
	if (work.Width() < 1 || work.Height() < 1)
		work.Set(0, 0, 1279, 799);

	// The replicant lives in the deskbar window. Frame() does not lock.
	// A scripting GetProperty from this team deadlocks or comes back empty,
	// which is why the old popup pin never cleared the bottom bar.
	if (gPCView != NULL && gPCView->Window() != NULL)
		inset_work_area(work, gPCView->Window()->Frame());
	else if (sHaveDeskbar)
		inset_work_area(work, sDeskbarFrame);
	return work;
}


static BRect
menu_work_area(BWindow* window)
{
	(void)window;
	return deskbar_work_area();
}


BPoint
pin_menu_on_screen(BPoint where, float width, float height, BWindow* window,
	bool pinX)
{
	BRect work = menu_work_area(window);
	if (work.Width() < 1 || work.Height() < 1)
		return where;
	if (where.y + height > work.bottom)
		where.y = work.bottom - height;
	if (where.y < work.top)
		where.y = work.top;
	if (pinX) {
		if (where.x + width > work.right)
			where.x = work.right - width;
		if (where.x < work.left)
			where.x = work.left;
	}
	return where;
}


bool
launch(const char* signature, const char* path)
{
	status_t status = be_roster->Launch(signature);
	if (status != B_OK && path) {
		entry_ref ref;
		if (get_ref_for_path(path, &ref) == B_OK)
			status = be_roster->Launch(&ref);
	}
	return status == B_OK;
}


void
mix_colors(rgb_color &target, rgb_color & first, rgb_color & second, float mix)
{
	target.red = (uint8)(second.red * mix + (1. - mix) * first.red);
	target.green = (uint8)(second.green * mix + (1. - mix) * first.green);
	target.blue = (uint8)(second.blue * mix + (1. - mix) * first.blue);
	target.alpha = (uint8)(second.alpha * mix + (1. - mix) * first.alpha);
}


void
find_self(entry_ref& ref)
{
	int32 cookie = 0;
	image_info info;
	while (get_next_image_info (0, &cookie, &info) == B_OK) {
		if (((addr_t)info.text <= (addr_t)move_to_deskbar
			&& (addr_t)info.text + (size_t)info.text_size > (addr_t)move_to_deskbar)
			|| ((addr_t)info.data <= (addr_t)move_to_deskbar
			&& (addr_t)info.data + (size_t)info.data_size > (addr_t)move_to_deskbar)) {
			if (get_ref_for_path (info.name, &ref) == B_OK)
				return;
		}
	}

	// This works, but not always... :(
	app_info appInfo;
	be_roster->GetAppInfo(kSignature, &appInfo);
	ref = appInfo.ref;
}


void
move_to_deskbar(BDeskbar& deskbar)
{
	entry_ref ref;
	find_self(ref);

	deskbar.AddItem(&ref);
}


void
make_window_visible(BWindow* window, bool mayResize)
{
	uint32 flags = window->Flags();
	BRect screen = BScreen(window).Frame();
	BRect frame = window->Frame();
	screen.InsetBy(4, 8);
	screen.OffsetBy(0, 8);

	if (mayResize) {
		float width = frame.Width();
		float height = frame.Height();
		if (screen.Width() < width && !(flags & B_NOT_H_RESIZABLE))
			width = screen.Width();
		if (screen.Height() < height && !(flags & B_NOT_V_RESIZABLE))
			height = screen.Height();
		if (width != frame.Width() || height != frame.Height()) {
			window->ResizeTo(width, height);
			frame.right = frame.left + width;
			frame.bottom = frame.top + height;
		}
	}
	if (frame.right > screen.right)
		window->MoveBy(screen.right-frame.right, 0);
	if (frame.bottom > screen.bottom)
		window->MoveBy(0, screen.bottom-frame.bottom);
	if (frame.left < screen.left)
		window->MoveTo(screen.left, frame.top);
	if (frame.top < screen.top)
		window->MoveBy(0, screen.top-frame.top);
}


BRect
bar_rect(BRect& frame, BFont* font)
{
	BRect rect(frame);
	font_height metrics;
	font->GetHeight(&metrics);
	float barHeight = metrics.ascent;
	rect.top = frame.top + (frame.Height() - barHeight) / 2;
	rect.bottom = frame.top + (frame.Height() + barHeight) / 2;

	rect.left = frame.right - font->Size() - kBarWidth;
	rect.right = frame.right - font->Size();

	return rect;
}

