/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <algorithm>
#include <mutex>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include <Catalog.h>
#include <DateFormat.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <FormattingConventions.h>
#include <Language.h>
#include <Locale.h>
#include <LocaleRoster.h>
#include <Messenger.h>
#include <MutableLocaleRoster.h>
#include <NumberFormat.h>
#include <Path.h>
#include <TimeFormat.h>
#include <TimeZone.h>

#include "Accounts.h"
#include "ClockGate.h"
#include "Setting.h"
#include "SettingsWindow.h"
#include "TimeMessages.h"

#include <NetServer.h>
#include "linux/NetServerClient.h"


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


// What net_server says about the clock and the network.
struct NetworkClock {
	std::mutex	lock;
	bool		known = false;
	bool		sync = false;
	bool		imported = false;
	// With commas between them. Empty: the ones that come with Kanso.
	BString		servers;
};


static status_t
ask_net_server(BMessage& message, BMessage& reply)
{
	status_t status = kanso::SendToNetServer(message, &reply);
	if (status == B_OK && reply.FindInt32("status", &status) != B_OK)
		status = B_ERROR;
	return status;
}


/*!	Time servers of an older Kanso are in a file of the account. They move
	to the PC's settings once. An account that may not change those keeps its
	file, and it does nothing.
*/
static void
import_time_servers(const BMessage& now)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK
		|| path.Append("networktime settings") != B_OK)
		return;
	BFile file(path.Path(), B_READ_ONLY);
	BMessage old;
	if (file.InitCheck() != B_OK || old.Unflatten(&file) != B_OK
		|| !old.HasString("server") || now.HasString("server"))
		return;
	BMessage message(kMsgSetNetworkTime);
	const char* server = NULL;
	for (int32 i = 0; old.FindString("server", i, &server) == B_OK; i++)
		message.AddString("server", server);
	BMessage reply;
	BMessage check;
	BMessage get(kMsgGetNetworkTime);
	if (ask_net_server(message, reply) != B_OK
		|| ask_net_server(get, check) != B_OK)
		return;
	for (int32 i = 0; old.FindString("server", i, &server) == B_OK; i++) {
		if (BString(check.GetString("server", i, "")) != server)
			return;
	}
	BEntry(path.Path()).Remove();
}


static void
read_network_time(NetworkClock& clock)
{
	BMessage message(kMsgGetNetworkTime);
	BMessage reply;
	bool known = ask_net_server(message, reply) == B_OK
		&& reply.GetBool("known", false);
	bool import = false;
	{
		std::lock_guard<std::mutex> guard(clock.lock);
		clock.known = known;
		clock.sync = reply.GetBool("sync", false);
		clock.servers = "";
		const char* server = NULL;
		for (int32 i = 0; reply.FindString("server", i, &server) == B_OK;
				i++) {
			clock.servers << (i > 0 ? ", " : "") << server;
		}
		import = known && !clock.imported;
		if (known)
			clock.imported = true;
	}
	if (import)
		import_time_servers(reply);
}


static status_t
store_time_servers(const BString& value)
{
	BMessage message(kMsgSetNetworkTime);
	int32 count = 0;
	std::string text(value.String());
	for (size_t at = 0; at < text.size();) {
		size_t start = text.find_first_not_of(", \t", at);
		if (start == std::string::npos)
			break;
		at = text.find_first_of(", \t", start);
		if (at == std::string::npos)
			at = text.size();
		message.AddString("server", text.substr(start, at - start).c_str());
		count++;
	}
	// One empty name takes the list away.
	if (count == 0)
		message.AddString("server", "");
	BMessage reply;
	return ask_net_server(message, reply);
}


/*!	Has net_server set the clock, and waits until it is done. */
static status_t
ask_for_time(BString& error)
{
	BMessage message(kMsgAskNetworkTime);
	BMessage reply;
	status_t status = ask_net_server(message, reply);
	for (int32 i = 0; status == B_OK && i < 300; i++) {
		snooze(100000);
		BMessage get(kMsgGetNetworkTime);
		BMessage state;
		status = ask_net_server(get, state);
		if (status == B_OK && !state.GetBool("running", false)) {
			error = state.GetString("error", "");
			return error.IsEmpty() ? B_OK : B_ERROR;
		}
	}
	return status == B_OK ? B_TIMED_OUT : status;
}


/*!	The languages in the order programs try them. */
static std::vector<BString>
preferred_languages()
{
	std::vector<BString> list;
	BMessage preferred;
	BString id;
	BLocaleRoster::Default()->GetPreferredLanguages(&preferred);
	for (int32 i = 0; preferred.FindString("language", i, &id) == B_OK; i++)
		list.push_back(id);
	return list;
}


/*!	Changes one thing about how dates and times are written. */
static status_t
change_format(const std::function<void(BFormattingConventions&)>& edit)
{
	BFormattingConventions now;
	status_t status = BLocale::Default()->GetFormattingConventions(&now);
	if (status != B_OK)
		return status;
	edit(now);
	return MutableLocaleRoster::Default()->SetDefaultFormattingConventions(
		now);
}


/*!	This moment and a number, the way programs write them now. */
static BString
format_example()
{
	// New ones every time: they keep the format they were made with.
	BDateFormat date;
	BTimeFormat clock;
	BNumberFormat numbers;
	time_t now = time(NULL);
	BString text(B_TRANSLATE("Example: %long%, %short%, %time%, %number%"));
	BString part;
	date.Format(part, now, B_LONG_DATE_FORMAT);
	text.ReplaceFirst("%long%", part);
	part = "";
	date.Format(part, now, B_SHORT_DATE_FORMAT);
	text.ReplaceFirst("%short%", part);
	part = "";
	clock.Format(part, now, B_SHORT_TIME_FORMAT);
	text.ReplaceFirst("%time%", part);
	part = "";
	numbers.Format(part, 1234.56);
	text.ReplaceFirst("%number%", part);
	return text;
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

		Setting& second = tab.Add(kPick, B_TRANSLATE("Second language"),
			kGrouped | kAdvanced);
		second.choices = []() {
			std::vector<Choice> list = languages();
			Choice none;
			none.value = "none";
			none.label = B_TRANSLATE("None");
			list.insert(list.begin(), none);
			return list;
		};
		second.standard = "none";
		second.get = []() {
			std::vector<BString> list = preferred_languages();
			return list.size() > 1 ? list[1] : BString("none");
		};
		second.set = [](const BString& value) -> status_t {
			std::vector<BString> before = preferred_languages();
			BString first(before.empty() ? BString("en") : before[0]);
			if (value == first)
				return B_BAD_VALUE;
			BMessage after;
			after.AddString("language", first);
			if (value != "none") {
				after.AddString("language", value);
				// What came behind the second one stays behind it.
				for (size_t i = 2; i < before.size(); i++) {
					if (before[i] != value)
						after.AddString("language", before[i]);
				}
			}
			return MutableLocaleRoster::Default()->SetPreferredLanguages(
				&after);
		};
		tab.Note(B_TRANSLATE("For programs that are not translated into the "
			"preferred language.")).flags = kSecondLine | kAdvanced;

		Setting& names = tab.Add(kCheck,
			B_TRANSLATE("Translate application and folder names"));
		names.get = []() {
			return on_off(BLocaleRoster::Default()
				->IsFilesystemTranslationPreferred());
		};
		names.set = [](const BString& value) {
			return MutableLocaleRoster::Default()
				->SetFilesystemTranslationPreferred(value == "on");
		};
		tab.Note(B_TRANSLATE("The desktop uses it from the next time you "
			"sign in.")).flags = kSecondLine;

		Setting& format = tab.Add(kPick, B_TRANSLATE("Formatting"), kGrouped);
		format.choices = conventions;
		format.get = []() {
			BFormattingConventions now;
			BLocale::Default()->GetFormattingConventions(&now);
			return BString(now.ID());
		};
		format.set = [](const BString& value) -> status_t {
			// The clock is the country's own again. The language of the
			// names is not about the country.
			BFormattingConventions before;
			BLocale::Default()->GetFormattingConventions(&before);
			BFormattingConventions after(value);
			after.SetUseStringsFromPreferredLanguage(
				before.UseStringsFromPreferredLanguage());
			return MutableLocaleRoster::Default()
				->SetDefaultFormattingConventions(after);
		};
		Setting& example = tab.Note("");
		example.flags = kSecondLine;
		example.get = format_example;

		Setting& hours = tab.Add(kCheck, B_TRANSLATE("24-hour clock"));
		hours.get = []() {
			BFormattingConventions now;
			BLocale::Default()->GetFormattingConventions(&now);
			return on_off(now.Use24HourClock());
		};
		hours.set = [](const BString& value) {
			return change_format([&](BFormattingConventions& now) {
				now.SetExplicitUse24HourClock(value == "on");
			});
		};

		Setting& words = tab.Add(kCheck, B_TRANSLATE(
			"Month and day names in the preferred language"));
		words.get = []() {
			BFormattingConventions now;
			BLocale::Default()->GetFormattingConventions(&now);
			return on_off(now.UseStringsFromPreferredLanguage());
		};
		words.set = [](const BString& value) {
			return change_format([&](BFormattingConventions& now) {
				now.SetUseStringsFromPreferredLanguage(value == "on");
			});
		};
	}

	{
		Tab& tab = page.Add("clock", B_TRANSLATE("Date and time"));
		tab.refresh = 1000000;
		std::shared_ptr<NetworkClock> network
			= std::make_shared<NetworkClock>();
		tab.load = [network]() {
			read_network_time(*network);
			return std::function<void()>();
		};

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
			B_TRANSLATE("Synchronize when the network connects"),
			kAdmin);
		boot.flags |= kSlow;
		boot.get = [network]() {
			std::lock_guard<std::mutex> guard(network->lock);
			return network->known ? on_off(network->sync) : BString();
		};
		boot.set = [network](const BString& value) -> status_t {
			BMessage message(kMsgSetNetworkTime);
			message.AddBool("sync", value == "on");
			BMessage reply;
			status_t status = ask_net_server(message, reply);
			if (status == B_OK) {
				std::lock_guard<std::mutex> guard(network->lock);
				network->sync = value == "on";
			}
			return status;
		};
		boot.standard = "on";

		Setting& servers = tab.Add(kText, B_TRANSLATE("Time servers"),
			kAdmin | kSlow | kAdvanced);
		servers.get = [network]() {
			std::lock_guard<std::mutex> guard(network->lock);
			return network->servers;
		};
		servers.blocked = [network]() {
			std::lock_guard<std::mutex> guard(network->lock);
			return BString(network->known ? ""
				: B_TRANSLATE("The network service does not answer"));
		};
		servers.set = [network](const BString& value) -> status_t {
			status_t status = store_time_servers(value);
			// What was saved, not what was typed.
			if (status == B_OK)
				read_network_time(*network);
			return status;
		};
		tab.Note(B_TRANSLATE("Up to ten, with commas between them. Empty: the "
			"ones that come with Kanso.")).flags = kSecondLine | kAdvanced;

		Setting& now = tab.Add(kButton, B_TRANSLATE("Network time"), kAdmin);
		now.action = B_TRANSLATE("Set the clock now");
		now.press = [](SettingsWindow* window) -> status_t {
			window->SetStatus(B_TRANSLATE("Asking for the time"
				B_UTF8_ELLIPSIS));
			window->RunAside([window]() -> Worker::Done {
				BString error;
				status_t status = ask_for_time(error);
				BString text(B_TRANSLATE("The clock is set."));
				if (status != B_OK) {
					text = B_TRANSLATE("The clock was not set:");
					text << " " << (error.IsEmpty() ? strerror(status)
						: error.String());
				}
				return [window, text]() { window->SetStatus(text); };
			});
			return B_OK;
		};

		// The hardware clock is not in this window. net-once has landed,
		// so L4 can decide whether local time in that clock, corrected
		// once at boot, belongs in V6. Until that decision the control
		// stays out of the window rather than grey.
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
			status_t status = set_zone_through_gate(value);
			if (status != B_OK && Accounts::Status().admin)
				return status;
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
