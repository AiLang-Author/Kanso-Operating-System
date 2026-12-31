/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <math.h>
#include <stdlib.h>

#include <Catalog.h>
#include <InterfaceDefs.h>
#include <InterfacePrivate.h>
#include <Screen.h>

#include "OpenProgram.h"
#include "Setting.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "DisplayPage"


static BString
size_text(int32 width, int32 height)
{
	BString text;
	text << width << " \xC3\x97 " << height;
	return text;
}


static void
add_layout(Tab& tab, const char* label, bool columns)
{
	Setting& setting = tab.Add(kText, label);
	setting.get = [columns]() {
		uint32 across = 0;
		uint32 down = 0;
		BPrivate::get_workspaces_layout(&across, &down);
		return number(columns ? across : down);
	};
	setting.set = [columns](const BString& value) -> status_t {
		char* end;
		long wanted = strtol(value.String(), &end, 10);
		uint32 across = 0;
		uint32 down = 0;
		BPrivate::get_workspaces_layout(&across, &down);
		(columns ? across : down) = wanted;
		// There are 32 workspaces at most.
		if (*end != '\0' || wanted < 1 || across * down > 32)
			return B_BAD_VALUE;
		BPrivate::set_workspaces_layout(across, down);
		return B_OK;
	};
}


Page
make_display_page()
{
	Page page;
	page.id = "display";
	page.name = B_TRANSLATE("Display");

	{
		Tab& tab = page.Add("screen", B_TRANSLATE("Screen"));
		Setting& now = tab.Note("");
		now.get = []() {
			BScreen screen;
			display_mode mode;
			BString text(B_TRANSLATE("Resolution now:"));
			if (screen.GetMode(&mode) != B_OK)
				return text << " " << B_TRANSLATE("not known");
			text << " " << size_text(mode.virtual_width,
				mode.virtual_height);
			if (mode.timing.h_total > 0 && mode.timing.v_total > 0) {
				double rate = mode.timing.pixel_clock * 1000.0
					/ ((double)mode.timing.h_total * mode.timing.v_total);
				if (rate >= 1)
					text << ", " << (int32)round(rate) << " Hz";
			}
			return text;
		};
		// A mode that shows nothing has to go back on its own. The Screen
		// panel has that countdown, so changing the mode stays there.
		add_program_button(tab, B_TRANSLATE("Resolution, refresh, colors"),
			B_TRANSLATE("Change" B_UTF8_ELLIPSIS),
			"application/x-vnd.Kanso-Screen");

		Setting& light = tab.Add(kRange, B_TRANSLATE("Brightness"));
		light.minLabel = B_TRANSLATE("Dark");
		light.maxLabel = B_TRANSLATE("Bright");
		// Never all the way: a black screen can't be set back.
		light.min = 5;
		light.get = []() {
			float value;
			BScreen screen;
			if (screen.GetBrightness(&value) != B_OK)
				return BString();
			return number((int64)roundf(value * 100));
		};
		light.set = [](const BString& value) -> status_t {
			BScreen screen;
			return screen.SetBrightness(atoi(value.String()) / 100.0f);
		};
		light.blocked = []() {
			float value;
			BScreen screen;
			return BString(screen.GetBrightness(&value) != B_OK
				? B_TRANSLATE("Set it on the screen itself") : "");
		};
	}

	{
		Tab& tab = page.Add("workspaces", B_TRANSLATE("Workspaces"));
		add_layout(tab, B_TRANSLATE("Columns"), true);
		add_layout(tab, B_TRANSLATE("Rows"), false);
		tab.Note(B_TRANSLATE("Each workspace is a Desktop of its own."))
			.flags = kSecondLine;
	}
	return page;
}
