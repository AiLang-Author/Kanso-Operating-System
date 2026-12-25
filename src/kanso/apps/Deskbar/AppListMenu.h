// The Deskbar menu's program sections (Internet & Networking, Graphics &
// Media, Productivity, Development, Games, Utilities, System, Preferences,
// Desktop applets, Demos) from
// one FileTree answer: PG's applications table,
// which AOS Init loads at boot (init/AppList.ailang). Each entry comes
// with its signature and vector icon, so showing the menus reads no menu
// folder, link, MIME file or icon file.
#ifndef APP_LIST_MENU_H
#define APP_LIST_MENU_H


#include <Messenger.h>


class BMenu;


// Adds one submenu per section to menu, items aimed at target. false when
// FileTree gives no list; the caller reads the menu folders then.
bool AddAppListSections(BMenu* menu, const BMessenger& target);


#endif	// APP_LIST_MENU_H
