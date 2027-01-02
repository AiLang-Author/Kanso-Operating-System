/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_SETTINGS_SETTING_H
#define KANSO_SETTINGS_SETTING_H


#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <String.h>
#include <SupportDefs.h>


class BView;
class SettingsWindow;


enum SettingKind {
	kPick,		// one of several choices
	kCheck,		// "on" or "off"
	kRange,		// a slider, the value is a whole number
	kText,		// one line of text
	kButton,	// opens or does something, has no value
	kNote,		// a line of text
	kView		// a view of its own, a list for example
};


enum {
	kAdvanced = 0x01,	// only with "Show advanced settings"
	kAdmin = 0x02,		// only the administrator may change it
	kSelector = 0x04,	// picks what the tab shows, changes nothing
	kGrouped = 0x08,	// values are "Group/Name": a menu per group
	kSlow = 0x10,		// the service may take long: set it off the window
	kSecondLine = 0x20,	// a note in small type under the row before it
	kWhenThere = 0x40	// a search finds it only while it is visible
};


struct Choice {
	BString	value;
	BString	label;
};


// One setting. A page is a list of these. The window builds the control,
// greys it, finds it in a search and reverts it from this description.
struct Setting {
	SettingKind	kind = kNote;
	BString		label;
	uint32		flags = 0;

	std::function<std::vector<Choice>()>			choices;
	int32		min = 0;
	int32		max = 100;
	// A slider with a unit shows its value, such as "125%".
	int32		step = 1;
	BString		unit;
	BString		minLabel;
	BString		maxLabel;

	// The value now. An empty string is "not known", except for text.
	std::function<BString()>						get;
	std::function<status_t(const BString&)>			set;
	// Rows that belong to another choice return false when it is not made.
	std::function<bool()>							visible;
	// Why it can't be used now, or an empty string.
	std::function<BString()>						blocked;

	BString		action;
	std::function<status_t(SettingsWindow*)>		press;
	std::function<BView*(SettingsWindow*)>			make;
	// What Words() says, for a value that is not for reading.
	std::function<BString(const BString&)>			words;

	// The value a new account has. A changed advanced setting stays visible.
	BString		standard;

	// Kept by the window.
	bool		changed = false;
	BString		original;

	bool HasValue() const
		{ return kind == kPick || kind == kCheck || kind == kRange
			|| kind == kText || (kind == kView && set); }
	bool IsChange() const;
	bool IsShown(bool advanced) const;
	// The value in words, for the list of changes.
	BString Words(const BString& value) const;
};

typedef std::shared_ptr<Setting> SettingRef;


struct Tab {
	// The id names the tab to other programs: "devices/all".
	BString						id;
	BString						name;
	std::vector<SettingRef>		settings;
	// Runs off the window before the tab is shown and every
	// `refresh` microseconds after that. The function it returns runs in
	// the window and stores what was read.
	std::function<std::function<void()>()>	load;
	bigtime_t					refresh = 0;
	bool						loaded = false;

	Setting& Add(SettingKind kind, const char* label, uint32 flags = 0);
	Setting& Note(const char* text);
	bool HasShown(bool advanced) const;
};


struct Page {
	BString				id;
	BString				name;
	std::vector<Tab>	tabs;

	Tab& Add(const char* id, const char* name);
};


// What every page may ask about the person at the screen.
struct Person {
	BString	name;
	bool	admin = false;
};


std::vector<Choice> choices_of(std::initializer_list<const char*> values);
BString on_off(bool on);
BString number(int64 value);

// The pages, one file each.
Page make_personalization_page();
Page make_display_page();
Page make_devices_page();
Page make_sound_page();
Page make_network_page();
Page make_power_page();
Page make_users_page(const Person& person);
Page make_time_page();
Page make_update_page(const Person& person);


#endif	// KANSO_SETTINGS_SETTING_H
