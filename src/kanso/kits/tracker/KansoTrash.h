#ifndef KANSO_TRASH_H
#define KANSO_TRASH_H

#include <string>
#include <sys/types.h>
#include <vector>

// Freedesktop trash (https://specifications.freedesktop.org/trash-spec/).
// Not Kanso's per-volume Trash directory and not a BQuery.
//
// Home trash is $XDG_DATA_HOME/Trash, or $HOME/.local/share/Trash when
// XDG_DATA_HOME is unset. Each trash directory has files/ and info/.
// A file on another mount goes to $topdir/.Trash/$uid when .Trash is a
// sticky directory, otherwise $topdir/.Trash-$uid.

struct KansoTrashLayout {
	std::string root;
	std::string files;
	std::string info;
};

KansoTrashLayout KansoHomeTrash(const char* home, const char* xdgDataHome);

KansoTrashLayout KansoMountTrash(const char* mountPoint, uid_t uid,
	bool stickyTrashDir);

// sameFilesystemAsHome selects the home trash. Otherwise mountPoint is the
// top of the file's filesystem (from mountinfo), and stickyTrashDir is
// whether $mountPoint/.Trash exists and has the sticky bit.
KansoTrashLayout KansoSelectTrash(const char* home, const char* xdgDataHome,
	bool sameFilesystemAsHome, const char* mountPoint, uid_t uid,
	bool stickyTrashDir);

// Percent-encode an absolute path for the trashinfo Path key. Slashes stay.
std::string KansoTrashEncodePath(const char* absolutePath);

// "[Trash Info]\nPath=...\nDeletionDate=YYYY-MM-DDThh:mm:ss\n"
std::string KansoTrashInfoBody(const char* absolutePath,
	const char* deletionDate);

// The directory itself is a trash files/ directory (home or per-mount).
bool KansoIsTrashFilesDirectory(const char* path, const char* home,
	const char* xdgDataHome, uid_t uid);

// path is the trash files directory or something inside it.
bool KansoPathIsInsideTrash(const char* path, const char* home,
	const char* xdgDataHome, uid_t uid);

// mkdir the trash root, files/, and info/ (0700). Returns 0 or -errno.
int KansoEnsureTrashDirs(const KansoTrashLayout& layout);

// Write info/<leaf>.trashinfo. deletion date is local time, now.
// Returns 0 or -errno.
int KansoWriteTrashInfo(const KansoTrashLayout& layout, const char* trashedLeaf,
	const char* originalPath);

// Home trash, or the per-mount trash for path's filesystem.
KansoTrashLayout KansoTrashForPath(const char* path);

// Home trash files/ plus any per-mount files/ directories that already exist.
void KansoListTrashFilesDirs(std::vector<std::string>* dirs);

// Remove info/<name>.trashinfo for every <name> no longer in filesDir, the
// files/ folder of one trash. Empty Trash calls it after deleting.
void KansoPruneTrashInfo(const std::string& filesDir);

#endif
