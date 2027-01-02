// The Deskbar menu's program sections from FileTree's APPS answer.
// The rules are in AppListMenu.h.
#include "AppListMenu.h"

#include <Bitmap.h>
#include <Entry.h>
#include <Menu.h>
#include <Message.h>
#include <MimeType.h>

#include <algorithm>
#include <map>
#include <string>
#include <vector>

#include <string.h>
#include <strings.h>

#include "MenuButton.h"
#include "app_list.h"
#include "icons.h"


namespace {

const struct {
	const char* section;
	int32 icon;
} kGroupIcons[] = {
	{"Demos", R_MenuDemosIcon},
	{"Desktop applets", R_MenuAppletsIcon},
	{"Development", R_MenuDevelopmentIcon},
	{"Games", R_MenuGamesIcon},
	{"Graphics & Media", R_MenuMediaIcon},
	{"Internet & Networking", R_MenuInternetIcon},
	{"Productivity", R_MenuProductivityIcon},
	{"System", R_MenuSystemIcon},
	{"Utilities", R_MenuUtilitiesIcon},
};


typedef std::vector<const kanso::fs::AppListEntry*> Group;


// A new group from a store app shows the picture of its first program.
MenuButton*
GroupItem(BMenu* submenu, const Group& group)
{
	for (const auto& known : kGroupIcons) {
		if (strcmp(submenu->Name(), known.section) == 0)
			return new MenuButton(submenu, NULL, known.icon);
	}
	const std::vector<uint8_t>& icon = group.front()->icon;
	return new MenuButton(submenu, NULL,
		MenuButton::MakeIcon(icon.data(), icon.size()));
}


// One program: a click sends B_REFS_RECEIVED with its ref to target, as
// the folder menu's items do. The icon is the entry's vector icon; without
// one, the icon of its signature's type, else the generic program icon.
BMenuItem*
ProgramItem(const kanso::fs::AppListEntry& entry, const BMessenger& target)
{
	entry_ref ref;
	if (get_ref_for_path(entry.path.c_str(), &ref) != B_OK)
		return NULL;
	BMessage* message = new BMessage(B_REFS_RECEIVED);
	message->AddRef("refs", &ref);

	BBitmap* icon = MenuButton::MakeIcon(entry.icon.data(),
		entry.icon.size());
	if (icon == NULL && !entry.signature.empty()) {
		uint8* data = NULL;
		size_t size = 0;
		if (BMimeType(entry.signature.c_str()).GetIcon(&data, &size) == B_OK) {
			icon = MenuButton::MakeIcon(data, size);
			delete[] data;
		}
	}
	BMenuItem* item = icon != NULL
		? new MenuButton(entry.name.c_str(), message, icon)
		: new MenuButton(entry.name.c_str(), message,
			(int32)R_MenuRecentProgramsIcon);
	item->SetTarget(target);
	return item;
}

}	// namespace


bool
AddAppListSections(BMenu* menu, const BMessenger& target)
{
	std::vector<kanso::fs::AppListEntry> entries;
	if (kanso::fs::app_list(&entries) != B_OK || entries.empty())
		return false;

	// Settings is one entry of the menu, not a group. A store app that was
	// made for the old Preferences group is with the utilities.
	std::map<std::string, Group> groups;
	for (const kanso::fs::AppListEntry& entry : entries) {
		groups[entry.section == "Preferences" ? "Utilities" : entry.section]
			.push_back(&entry);
	}
	for (auto& group : groups) {
		std::stable_sort(group.second.begin(), group.second.end(),
			[](const kanso::fs::AppListEntry* a,
					const kanso::fs::AppListEntry* b) {
				return strcasecmp(a->name.c_str(), b->name.c_str()) < 0;
			});
		BMenu* submenu = new ButtonMenu(group.first.c_str());
		for (const kanso::fs::AppListEntry* entry : group.second) {
			BMenuItem* item = ProgramItem(*entry, target);
			if (item != NULL)
				submenu->AddItem(item);
		}
		menu->AddItem(GroupItem(submenu, group.second));
	}
	return true;
}
