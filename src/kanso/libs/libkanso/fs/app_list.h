// The Deskbar menus' entries, as AOS Init keeps them in PG's applications
// table (init/AppList.ailang): one FileTree request, APPS, answers all of
// them, signatures and vector icons included. The answer is kept like
// FileTree's other read-only answers, until FileTree's change counter
// moves. Kanso-specific: Deskbar uses it instead of reading its menu
// folders entry by entry.
#ifndef KANSO_FS_APP_LIST_H
#define KANSO_FS_APP_LIST_H

#include <stdint.h>

#include <string>
#include <vector>

#include <SupportDefs.h>

namespace kanso {
namespace fs {

struct AppListEntry {
	// The menu: "Applications", "Preferences", "Demos", "Desktop applets".
	std::string section;
	// The name the menu shows.
	std::string name;
	// The program.
	std::string path;
	// Its application signature; empty when it has none.
	std::string signature;
	// Its vector icon (HVIF); empty when it has none.
	std::vector<uint8_t> icon;
};

// Sections in byte order, then names. B_OK with the entries, or an error
// (FileTree down, refused, or a malformed answer) and no entries.
status_t app_list(std::vector<AppListEntry>* entries);

}  // namespace fs
}  // namespace kanso

#endif
