/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "Setting.h"

#include <stdlib.h>

#include <Catalog.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "Setting"


bool
Setting::IsChange() const
{
	return changed && HasValue() && (flags & kSelector) == 0 && get
		&& get() != original;
}


bool
Setting::IsShown(bool advanced) const
{
	if (visible && !visible())
		return false;
	if ((flags & kAdvanced) == 0 || advanced || IsChange())
		return true;
	if (!HasValue() || !get || standard.IsEmpty())
		return false;
	BString now = get();
	return !now.IsEmpty() && now != standard;
}


BString
Setting::Words(const BString& value) const
{
	if (words)
		return words(value);
	if (kind == kCheck)
		return value == "on" ? B_TRANSLATE("On") : B_TRANSLATE("Off");
	if (value.IsEmpty())
		return B_TRANSLATE("empty");
	if (kind == kPick && choices) {
		for (const Choice& choice : choices()) {
			if (choice.value == value)
				return choice.label;
		}
	}
	if (kind == kRange && !unit.IsEmpty())
		return BString(value) << unit;
	if (kind == kRange && max > min) {
		// The slider's own numbers mean nothing to a reader.
		int64 percent = ((int64)atoi(value.String()) - min) * 100
			/ (max - min);
		BString text;
		text << percent << "%";
		return text;
	}
	return value;
}


Setting&
Tab::Add(SettingKind kind, const char* label, uint32 flags)
{
	SettingRef setting = std::make_shared<Setting>();
	setting->kind = kind;
	setting->label = label;
	setting->flags = flags;
	settings.push_back(setting);
	return *setting;
}


Setting&
Tab::Note(const char* text)
{
	return Add(kNote, text);
}


bool
Tab::HasShown(bool advanced) const
{
	for (const SettingRef& setting : settings) {
		if (setting->kind != kNote && setting->IsShown(advanced))
			return true;
	}
	return false;
}


Tab&
Page::Add(const char* tabID, const char* tabName)
{
	tabs.emplace_back();
	tabs.back().id = tabID;
	tabs.back().name = tabName;
	return tabs.back();
}


std::vector<Choice>
choices_of(std::initializer_list<const char*> values)
{
	// Value and label in turn.
	std::vector<Choice> list;
	for (auto it = values.begin(); it != values.end(); ++it) {
		Choice choice;
		choice.value = *it;
		if (++it == values.end())
			break;
		choice.label = *it;
		list.push_back(choice);
	}
	return list;
}


BString
on_off(bool on)
{
	return on ? "on" : "off";
}


BString
number(int64 value)
{
	BString text;
	text << value;
	return text;
}
