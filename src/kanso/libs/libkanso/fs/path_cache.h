// Bounded (dev, ino) → path cache.
// Linux cannot open by inode without CAP_DAC_READ_SEARCH. Paths are recorded
// when this process sees them, checked with lstat before use, and if the
// cached path is stale the parent directory is scanned for the same inode.
// A host path is never returned unless lstat shows that exact dev and inode.
// A document node (vfs_node_dev) has no host inode, so its cached path is
// returned as stored.
//
// Limits (also documented in docs/plan/FILESYSTEM_LAYOUT.md):
// - kPathCacheLimit entries, least-recently used eviction.
// - No whole-filesystem search. An inode this process has never seen, and
//   whose parent directory is not cached, resolves as B_ENTRY_NOT_FOUND.
//   A flattened entry_ref brings its directory path along
//   (compat_types.h: ref_directory_path / learn_ref_directory).
// - A rename done outside _kern_rename is recovered only when the old parent
//   directory still exists and still contains the inode.
#ifndef KANSO_FS_PATH_CACHE_H
#define KANSO_FS_PATH_CACHE_H

#include <sys/types.h>

#include <string>

#include <SupportDefs.h>

namespace kanso {
namespace fs {

constexpr size_t kPathCacheLimit = 4096;

std::string normalize_path(const std::string& path);
std::string fd_path(int fd);
std::string parent_path(const std::string& path);

// lstat the path and remember that node, and its parent directory.
status_t remember_path(const std::string& path);

status_t remember_node(dev_t dev, ino_t ino, const std::string& path);

// Validated path of a previously remembered node.
status_t resolve_node(dev_t dev, ino_t ino, std::string& path);

// Directory (dev, ino) plus an optional leaf. An absolute leaf is returned
// as itself. leaf NULL or "." is the directory.
status_t resolve_entry(dev_t dev, ino_t directory, const char* leaf,
	std::string& path);

// Rewrite cached paths after a successful rename of an absolute path.
void note_rename(const std::string& from, const std::string& to);

void forget_path(const std::string& path);

// The node last cached for path on dev. A removed entry no longer stats,
// and its node monitor event still names the node Tracker shows.
bool cached_node_for_path(const std::string& path, dev_t dev, ino_t* ino);

}  // namespace fs
}  // namespace kanso

#endif  // KANSO_FS_PATH_CACHE_H
