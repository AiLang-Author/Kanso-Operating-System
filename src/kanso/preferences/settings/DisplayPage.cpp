/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include <Catalog.h>
#include <InterfaceDefs.h>
#include <InterfacePrivate.h>
#include <Screen.h>

#include "LayoutView.h"
#include "ListPane.h"
#include "OpenProgram.h"
#include "SettingsWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "DisplayPage"


static BString
size_text(int32 width, int32 height)
{
	BString text;
	text << width << " \xC3\x97 " << height;
	return text;
}


// #pragma mark - Monitors


typedef std::vector<MonitorInfo> Monitors;
typedef std::shared_ptr<Monitors> MonitorsRef;


// "0,0;1280,0": where each one stands.
static BString
places_of(const Monitors& monitors)
{
	BString places;
	for (const MonitorInfo& one : monitors) {
		if (!places.IsEmpty())
			places << ";";
		places << (int32)one.frame.left << "," << (int32)one.frame.top;
	}
	return places;
}


static status_t
change_monitors(const MonitorsRef& monitors, const Monitors& wanted)
{
	status_t status = set_monitors(wanted);
	*monitors = get_monitors();
	return status;
}


// The monitors as they stand. Dragging one is a change like any other, so
// the window can revert it.
class MonitorPicture : public LayoutView, public LiveView {
public:
	MonitorPicture(SettingsWindow* window, const SettingRef& setting)
		:
		LayoutView("monitors", false),
		fWindow(window),
		fSetting(setting)
	{
		SetToolTip(B_TRANSLATE("Drag a monitor to where it stands"));
	}

	virtual void Refresh()
	{
		if (!IsDragging())
			Update();
	}

protected:
	virtual void Apply(const Monitors& monitors)
	{
		fWindow->Change(fSetting, places_of(monitors));
	}

private:
	SettingsWindow*	fWindow;
	SettingRef		fSetting;
};


static MonitorsRef
add_monitors(Tab& tab)
{
	static const size_t kMost = 8;
	MonitorsRef monitors = std::make_shared<Monitors>(get_monitors());

	// One may be plugged in or pulled while the page is open.
	tab.refresh = 2000000;
	tab.load = [monitors]() -> std::function<void()> {
		Monitors now = get_monitors();
		return [monitors, now]() { *monitors = now; };
	};

	Setting& places = tab.Add(kView, B_TRANSLATE("Places of the monitors"),
		kWhenThere);
	places.visible = [monitors]() { return monitors->size() > 1; };
	places.get = [monitors]() { return places_of(*monitors); };
	places.set = [monitors](const BString& value) -> status_t {
		Monitors wanted = *monitors;
		const char* text = value.String();
		for (MonitorInfo& one : wanted) {
			int x;
			int y;
			int length = 0;
			if (sscanf(text, "%d,%d%n", &x, &y, &length) != 2)
				return B_BAD_VALUE;
			one.frame.OffsetTo(x, y);
			text += length;
			if (*text == ';')
				text++;
		}
		return change_monitors(monitors, wanted);
	};
	places.words = [](const BString& value) {
		BString text;
		const char* rest = value.String();
		int x;
		int y;
		int length = 0;
		for (int32 i = 1; sscanf(rest, "%d,%d%n", &x, &y, &length) == 2; i++) {
			BString one(B_TRANSLATE("%number% at %x%, %y%"));
			one.ReplaceFirst("%number%", number(i));
			one.ReplaceFirst("%x%", number(x));
			one.ReplaceFirst("%y%", number(y));
			text << (i > 1 ? "; " : "") << one;
			rest += length;
			if (*rest == ';')
				rest++;
		}
		return text;
	};
	std::weak_ptr<Setting> self = tab.settings.back();
	places.make = [self](SettingsWindow* window) -> BView* {
		return new MonitorPicture(window, self.lock());
	};

	for (size_t i = 0; i < kMost; i++) {
		BString label(B_TRANSLATE("Zoom on monitor %number%"));
		label.ReplaceFirst("%number%", number(i + 1));
		Setting& zoom = tab.Add(kRange, label, kWhenThere);
		zoom.min = 50;
		zoom.max = 200;
		zoom.step = 5;
		zoom.unit = "%";
		zoom.minLabel = "50%";
		zoom.maxLabel = "200%";
		// app_server does not zoom a single monitor.
		zoom.visible = [monitors, i]() {
			return monitors->size() > 1 && i < monitors->size();
		};
		zoom.get = [monitors, i]() {
			return i < monitors->size()
				? number((int64)roundf((*monitors)[i].zoom * 100)) : BString();
		};
		zoom.set = [monitors, i](const BString& value) -> status_t {
			int percent = atoi(value.String());
			if (i >= monitors->size() || percent < 50 || percent > 200)
				return B_BAD_VALUE;
			Monitors wanted = *monitors;
			wanted[i].zoom = percent / 100.0f;
			return change_monitors(monitors, wanted);
		};
	}
	return monitors;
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
		MonitorsRef monitors = add_monitors(tab);

		// The picture of several monitors says this for each of them.
		Setting& now = tab.Note("");
		now.visible = [monitors]() { return monitors->size() < 2; };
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
