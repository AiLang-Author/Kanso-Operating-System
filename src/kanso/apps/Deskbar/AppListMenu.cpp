// The Deskbar menu's program sections from FileTree's APPS answer.
// The rules are in AppListMenu.h.
#include "AppListMenu.h"

#include <Bitmap.h>
#include <ControlLook.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <IconUtils.h>
#include <Menu.h>
#include <Message.h>
#include <MimeType.h>
#include <Node.h>
#include <NodeInfo.h>
#include <Path.h>

#include <memory>
#include <string>
#include <vector>

#include "IconMenuItem.h"
#include "app_list.h"


namespace {

// The icon of a program with neither its own icon nor a signature.
const char* kProgramType = "application/x-vnd.Be-elfexecutable";
const char* kFolderType = "application/x-vnd.Be-directory";


BRect
MenuIconFrame()
{
	return BRect(BPoint(0, 0), be_control_look->ComposeIconSize(B_MINI_ICON));
}


// The section folder's own icon, the one Deskbar's directory attributes
// give it (data/directory_attrs), or NULL.
BBitmap*
SectionIcon(const std::string& section)
{
	BPath path;
	if (find_directory(B_SYSTEM_DATA_DIRECTORY, &path) != B_OK
		|| path.Append("deskbar/menu") != B_OK
		|| path.Append(section.c_str()) != B_OK) {
		return NULL;
	}
	BNode node(path.Path());
	BNodeInfo info(&node);
	if (node.InitCheck() != B_OK || info.InitCheck() != B_OK)
		return NULL;
	BBitmap* icon = new BBitmap(MenuIconFrame(), B_RGBA32);
	if (info.GetTrackerIcon(icon, B_MINI_ICON) != B_OK) {
		delete icon;
		return NULL;
	}
	return icon;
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

	IconMenuItem* item = NULL;
	if (!entry.icon.empty()) {
		BBitmap icon(MenuIconFrame(), B_RGBA32);
		if (BIconUtils::GetVectorIcon(entry.icon.data(), entry.icon.size(),
				&icon) == B_OK) {
			item = new IconMenuItem(entry.name.c_str(), message, &icon);
		}
	}
	if (item == NULL) {
		// The signature's type often has no icon of its own (Iceweasel,
		// the media servers): then the generic program icon, as the
		// folder menu shows, not the type's supertype.
		const char* type = kProgramType;
		if (!entry.signature.empty()) {
			BMimeType mime(entry.signature.c_str());
			BBitmap probe(MenuIconFrame(), B_RGBA32);
			if (mime.GetIcon(&probe, B_MINI_ICON) == B_OK)
				type = entry.signature.c_str();
		}
		item = new IconMenuItem(entry.name.c_str(), message, type);
	}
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

	// Entries come grouped by section.
	size_t at = 0;
	while (at < entries.size()) {
		const std::string section = entries[at].section;
		BMenu* submenu = new BMenu(section.c_str());
		for (; at < entries.size() && entries[at].section == section; at++) {
			BMenuItem* item = ProgramItem(entries[at], target);
			if (item != NULL)
				submenu->AddItem(item);
		}
		std::unique_ptr<BBitmap> icon(SectionIcon(section));
		if (icon)
			menu->AddItem(new IconMenuItem(submenu, NULL, icon.get()));
		else
			menu->AddItem(new IconMenuItem(submenu, NULL, kFolderType));
	}
	return true;
}
