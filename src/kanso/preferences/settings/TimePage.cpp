/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <algorithm>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <Catalog.h>
#include <FormattingConventions.h>
#include <Language.h>
#include <Locale.h>
#include <LocaleRoster.h>
#include <Messenger.h>
#include <MutableLocaleRoster.h>
#include <TimeZone.h>

#include "ClockGate.h"
#include "NetworkTimeView.h"
#include "Setting.h"
#include "SettingsWindow.h"
#include "TimeMessages.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "TimePage"


using BPrivate::MutableLocaleRoster;

static const char* const kDeskbarSignature = "application/x-vnd.Be-TSKB";


// What Deskbar says about its clock.
struct ClockState {
	bool	read = false;
	bool	show = false;
	bool	seconds = false;
	bool	weekday = false;
	bool	zone = false;
};


static std::vector<Choice>
languages()
{
	// The list never changes while the system runs.
	static std::vector<Choice> list;
	if (!list.empty())
		return list;
	BMessage available;
	BLocaleRoster::Default()->GetAvailableLanguages(&available);
	BString id;
	for (int32 i = 0; available.FindString("language", i, &id) == B_OK; i++) {
		BLanguage language(id.String());
		if (language.IsCountrySpecific() || language.ScriptCode() != NULL)
			continue;
		Choice choice;
		choice.value = id;
		language.GetNativeName(choice.label);
		int32 count = choice.label.CountChars();
		std::vector<char> known(count);
		be_plain_font->GetHasGlyphs(choice.label, count,
			reinterpret_cast<bool*>(known.data()));
		if (std::find(known.begin(), known.end(), 0) != known.end())
			language.GetName(choice.label);
		// A menu of two hundred names needs a second level.
		BString first;
		choice.label.CopyCharsInto(first, 0, 1);
		first.Capitalize();
		BString grouped(first);
		grouped << "/" << choice.label;
		choice.label = grouped;
		list.push_back(choice);
	}
	std::sort(list.begin(), list.end(), [](const Choice& a, const Choice& b) {
		return a.label.ICompare(b.label) < 0;
	});
	return list;
}


static std::vector<Choice>
conventions()
{
	static std::vector<Choice> list;
	if (!list.empty())
		return list;
	BMessage available;
	BLocaleRoster::Default()->GetAvailableLanguages(&available);
	BString id;
	for (int32 i = 0; available.FindString("language", i, &id) == B_OK; i++) {
		BFormattingConventions one(id);
		if (!one.AreCountrySpecific())
			continue;
		BString name;
		one.GetName(name);
		BString language;
		BLanguage(one.LanguageCode()).GetName(language);
		Choice choice;
		choice.value = id;
		choice.label << language << "/" << name;
		list.push_back(choice);
	}
	std::sort(list.begin(), list.end(), [](const Choice& a, const Choice& b) {
		return a.label.ICompare(b.label) < 0;
	});
	return list;
}


static std::vector<Choice>
zones()
{
	static std::vector<Choice> list;
	if (!list.empty())
		return list;
	BMessage available;
	BLocaleRoster::Default()->GetAvailableTimeZonesWithRegionInfo(&available);
	const char* id;
	for (int32 i = 0; available.FindString("timeZone", i, &id) == B_OK; i++) {
		static const char* const kRegions[] = {"Africa/", "America/",
			"Antarctica/", "Arctic/", "Asia/", "Atlantic/", "Australia/",
			"Europe/", "Indian/", "Pacific/"};
		bool wanted = strcmp(id, "Etc/GMT") == 0;
		for (const char* region : kRegions)
			wanted = wanted || strncmp(id, region, strlen(region)) == 0;
		if (!wanted)
			continue;
		Choice choice;
		choice.value = id;
		choice.label = strcmp(id, "Etc/GMT") == 0 ? "GMT" : id;
		choice.label.ReplaceAll("_", " ");
		list.push_back(choice);
	}
	std::sort(list.begin(), list.end(), [](const Choice& a, const Choice& b) {
		return a.label.Compare(b.label) < 0;
	});
	return list;
}


static BString
local_time(const char* format)
{
	time_t now = time(NULL);
	struct tm parts;
	char text[64];
	localtime_r(&now, &parts);
	strftime(text, sizeof(text), format, &parts);
	return text;
}


/*!	Sets the clock with the date or the time of day replaced. */
static status_t
set_clock(const char* format, const BString& value)
{
	time_t now = time(NULL);
	struct tm parts;
	localtime_r(&now, &parts);
	const char* end = strptime(value.String(), format, &parts);
	if (end == NULL || *end != '\0')
		return B_BAD_VALUE;
	parts.tm_isdst = -1;
	// mktime() would quietly turn the 31st of June into the 1st of July.
	int day = parts.tm_mday;
	time_t wanted = mktime(&parts);
	if (wanted == (time_t)-1 || parts.tm_mday != day)
		return B_BAD_VALUE;
	return set_clock_through_gate(wanted);
}


static void
add_clock_box(Tab& tab, const char* label, uint32 what,
	const std::shared_ptr<ClockState>& state, bool ClockState::* field,
	bool needsClock)
{
	Setting& setting = tab.Add(kCheck, label);
	setting.get = [state, field]() {
		return state->read ? on_off((*state).*field) : BString();
	};
	setting.set = [state, field, what](const BString& value) -> status_t {
		// Deskbar only knows how to turn each one over. The window never
		// asks for the value it already has.
		status_t status = BMessenger(kDeskbarSignature).SendMessage(what);
		if (status == B_OK)
			(*state).*field = value == "on";
		return status;
	};
	if (needsClock) {
		setting.blocked = [state]() {
			return BString(state->read && !state->show
				? B_TRANSLATE("The clock is off") : "");
		};
	}
}


Page
make_time_page()
{
	Page page;
	page.id = "time";
	page.name = B_TRANSLATE("Language & Time");

	{
		Tab& tab = page.Add("language", B_TRANSLATE("Language"));
		Setting& language = tab.Add(kPick, B_TRANSLATE("Preferred language"),
			kGrouped);
		language.choices = languages;
		language.get = []() {
			BMessage preferred;
			BString id;
			BLocaleRoster::Default()->GetPreferredLanguages(&preferred);
			if (preferred.FindString("language", &id) != B_OK)
				id = "en";
			return id;
		};
		language.set = [](const BString& value) -> status_t {
			// The other languages stay behind it, for programs that are not
			// translated into the first.
			BMessage before;
			BMessage after;
			BLocaleRoster::Default()->GetPreferredLanguages(&before);
			after.AddString("language", value);
			BString id;
			for (int32 i = 0; before.FindString("language", i, &id) == B_OK;
					i++) {
				if (i > 0 && id != value)
					after.AddString("language", id);
			}
			return MutableLocaleRoster::Default()->SetPreferredLanguages(
				&after);
		};
		tab.Note(B_TRANSLATE("Programs use it from the next time they start."))
			.flags = kSecondLine;

		Setting& format = tab.Add(kPick, B_TRANSLATE("Formatting"), kGrouped);
		format.choices = conventions;
		format.get = []() {
			BFormattingConventions now;
			BLocale::Default()->GetFormattingConventions(&now);
			return BString(now.ID());
		};
		format.set = [](const BString& value) -> status_t {
			return MutableLocaleRoster::Default()
				->SetDefaultFormattingConventions(
					BFormattingConventions(value));
		};
		tab.Note(B_TRANSLATE("How dates, times and numbers are written."))
			.flags = kSecondLine;
	}

	{
		Tab& tab = page.Add("clock", B_TRANSLATE("Date and time"));
		tab.refresh = 1000000;
		tab.load = []() { return std::function<void()>(); };

		Setting& date = tab.Add(kText, B_TRANSLATE("Date (year-month-day)"),
			kAdmin | kSelector);
		date.get = []() { return local_time("%Y-%m-%d"); };
		date.set = [](const BString& value) {
			return set_clock("%Y-%m-%d", value);
		};
		// Not a change to revert: the clock has moved on since.
		Setting& clock = tab.Add(kText, B_TRANSLATE("Time (hours:minutes)"),
			kAdmin | kSelector);
		clock.get = []() { return local_time("%H:%M"); };
		clock.set = [](const BString& value) {
			return set_clock("%H:%M", value);
		};

		Setting& boot = tab.Add(kCheck,
			B_TRANSLATE("Synchronize at boot"),
			kAdmin);
		std::shared_ptr<Settings> stored = std::make_shared<Settings>();
		boot.get = [stored]() {
			return on_off(stored->GetSynchronizeAtBoot());
		};
		boot.set = [stored](const BString& value) -> status_t {
			stored->SetSynchronizeAtBoot(value == "on");
			return stored->Save();
		};

		Setting& now = tab.Add(kButton, B_TRANSLATE("Network time"), kAdmin);
		now.action = B_TRANSLATE("Set the clock now");
		now.press = [](SettingsWindow* window) -> status_t {
			window->SetStatus(B_TRANSLATE("Asking for the time"
				B_UTF8_ELLIPSIS));
			window->RunAside([window]() -> Worker::Done {
				Settings settings;
				const char* error = NULL;
				int32 code = 0;
				status_t status = update_time(settings, &error, &code);
				BString text(B_TRANSLATE("The clock is set."));
				if (status != B_OK) {
					text = B_TRANSLATE("The clock was not set:");
					text << " " << (error != NULL ? error : strerror(status));
				}
				return [window, text]() { window->SetStatus(text); };
			});
			return B_OK;
		};

		Setting& hardware = tab.Add(kPick,
			B_TRANSLATE("Hardware clock set to"), kAdvanced | kAdmin);
		hardware.standard = "gmt";
		hardware.choices = []() {
			return choices_of({"gmt", B_TRANSLATE("GMT (UNIX compatible)"),
				"local", B_TRANSLATE("Local time (Windows compatible)")});
		};
		hardware.get = []() { return BString("gmt"); };
		hardware.blocked = []() {
			return BString(B_TRANSLATE("Not available yet"));
		};
	}

	{
		Tab& tab = page.Add("zone", B_TRANSLATE("Time zone"));
		Setting& zone = tab.Add(kPick, B_TRANSLATE("Time zone"),
			kGrouped);
		zone.choices = zones;
		zone.get = []() {
			BTimeZone now;
			BLocaleRoster::Default()->GetDefaultTimeZone(&now);
			return BString(now.ID());
		};
		zone.set = [](const BString& value) -> status_t {
			// The administrator sets the zone of the system. The helper
			// refuses it to anybody else, whose choice is their own.
			set_zone_through_gate(value);
			return MutableLocaleRoster::Default()->SetDefaultTimeZone(
				BTimeZone(value));
		};
		tab.Note("").get = []() {
			BString text(B_TRANSLATE("The time there is"));
			text << " " << local_time("%H:%M") << ".";
			return text;
		};
	}

	{
		Tab& tab = page.Add("deskbar", B_TRANSLATE("Clock"));
		std::shared_ptr<ClockState> state = std::make_shared<ClockState>();
		tab.refresh = 3000000;
		tab.load = [state]() -> std::function<void()> {
			BMessage reply;
			BMessage ask(kGetClockSettings);
			ClockState now;
			if (BMessenger(kDeskbarSignature).SendMessage(&ask, &reply,
					2000000, 2000000) == B_OK
				&& reply.FindBool("showClock", &now.show) == B_OK) {
				now.read = true;
				now.seconds = reply.GetBool("showSeconds", false);
				now.weekday = reply.GetBool("showDayOfWeek", false);
				now.zone = reply.GetBool("showTimeZone", false);
			}
			return [state, now]() { *state = now; };
		};
		add_clock_box(tab, B_TRANSLATE("Show clock in Deskbar"),
			kShowHideTime, state, &ClockState::show, false);
		add_clock_box(tab, B_TRANSLATE("Display time with seconds"),
			kShowSeconds, state, &ClockState::seconds, true);
		add_clock_box(tab, B_TRANSLATE("Show day of week"), kShowDayOfWeek,
			state, &ClockState::weekday, true);
		add_clock_box(tab, B_TRANSLATE("Show time zone"), kShowTimeZone,
			state, &ClockState::zone, true);
	}
	return page;
}
