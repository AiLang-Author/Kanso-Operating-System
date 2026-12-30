// Which mounts are desktop disks, and the dev_t list node monitoring diffs.
// classify_desktop_volumes is pure: tests feed it rows and do not mount
// anything. Tracker asks through kanso_volume_on_desktop (kanso_volume.h).
#ifndef KANSO_FS_DESKTOP_VOLUME_H
#define KANSO_FS_DESKTOP_VOLUME_H

#include <sys/types.h>

#include <string>
#include <vector>

namespace kanso {
namespace fs {

struct DesktopMountRow {
	dev_t dev = 0;
	std::string point;
	std::string fsroot;
	std::string fstype;
	std::string label;
};

struct DesktopDisk {
	dev_t dev = 0;
	std::string name;
	bool shared = false;
	bool persistent = false;
};

struct ListedVolume {
	dev_t dev = 0;
	ino_t ino = 0;
	std::string point;
	std::string fsroot;
};

void classify_desktop_volumes(const std::vector<DesktopMountRow>& rows,
	std::vector<DesktopDisk>* disks);

// One row per dev_t. The row is the mount at "/", else a filesystem-root
// mount, else the first mountinfo line. Locks the mount table. Always reads
// the current mounts.
bool list_unique_volumes(std::vector<ListedVolume>* out);

// Same list, no mount-table lock. The node-monitor thread calls this while
// it already holds its own lock.
bool list_unique_volumes_for_monitor(std::vector<ListedVolume>* out);

}  // namespace fs
}  // namespace kanso

#endif  // KANSO_FS_DESKTOP_VOLUME_H
