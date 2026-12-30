// Volumes from /proc/self/mountinfo + statvfs.
// dev_t is the mount point's st_dev (glibc's encoding), not the raw
// major:minor field, when the two differ. next_dev / dev_for_path return
// (dev_t)-1 on failure and set errno, because dev_t is unsigned.
#include "fs/desktop_volume.h"
#include "fs/path_cache.h"
#include "fs/posix_status.h"
#include "fs/vfs_session.h"
#include "fs/vfs_volume.h"

#include <kanso_volume.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <linux/fs.h>  // FS_IOC_GETFSLABEL, FSLABEL_MAX

#include <algorithm>
#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include <OS.h>
#include <StorageDefs.h>
#include <fs_info.h>
#include <syscalls.h>

namespace kanso {
namespace fs {

static std::mutex gMountLock;

// FileTree's namespace. Not read from mountinfo. dev is stored before the
// flag so a reader that sees the flag also sees the device id.
static std::atomic<bool> gVfsRegistered{false};
static std::atomic<dev_t> gVfsDev{0};

// Every absolute path is in the namespace. /shared and /users are the
// seeded trees; they share no prefix shorter than "/".
constexpr const char* kVfsMountPoint = "/";

struct Mount {
	dev_t dev = 0;
	ino_t root = 0;
	unsigned major = 0;
	unsigned minor = 0;
	std::string point;
	std::string fsroot;
	std::string source;
	std::string fstype;
	std::string options;
	bool synthetic = false;
};

static bool
has_token(const std::string& csv, const char* token)
{
	size_t start = 0;
	while (start <= csv.size()) {
		size_t comma = csv.find(',', start);
		size_t end = comma == std::string::npos ? csv.size() : comma;
		if (csv.compare(start, end - start, token) == 0)
			return true;
		if (comma == std::string::npos)
			break;
		start = comma + 1;
	}
	return false;
}

// Split on spaces and decode mountinfo's octal escapes (\040).
static std::vector<std::string>
split_fields(const std::string& text)
{
	std::vector<std::string> fields;
	std::string current;
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i] == '\\' && i + 3 < text.size()
			&& text[i + 1] >= '0' && text[i + 1] <= '7'
			&& text[i + 2] >= '0' && text[i + 2] <= '7'
			&& text[i + 3] >= '0' && text[i + 3] <= '7') {
			int value = (text[i + 1] - '0') * 64
				+ (text[i + 2] - '0') * 8
				+ (text[i + 3] - '0');
			current.push_back(static_cast<char>(value));
			i += 3;
		} else if (text[i] == ' ') {
			if (!current.empty()) {
				fields.push_back(current);
				current.clear();
			}
		} else {
			current.push_back(text[i]);
		}
	}
	if (!current.empty())
		fields.push_back(current);
	return fields;
}

static bool
is_one_of(const std::string& fstype, const char* const* names)
{
	for (int i = 0; names[i] != nullptr; i++) {
		if (fstype == names[i])
			return true;
	}
	return false;
}

static bool
is_nonpersistent(const std::string& fstype)
{
	static const char* names[] = {
		"tmpfs", "devtmpfs", "ramfs", "hugetlbfs", "proc", "sysfs",
		"cgroup", "cgroup2", "debugfs", "tracefs", "securityfs", "pstore",
		"bpf", "fusectl", "configfs", "devpts", "autofs", "binfmt_misc",
		"nsfs", "mqueue", "functionfs", "selinuxfs", "efivarfs", nullptr
	};
	return is_one_of(fstype, names);
}

static bool
supports_node_monitor(const std::string& fstype)
{
	// proc/sysfs and friends do not produce useful inotify events.
	// tmpfs and the disk/network filesystems do (network delivery is lossy;
	// the flag still means the local kernel accepts a watch).
	static const char* names[] = {
		"proc", "sysfs", "cgroup", "cgroup2", "debugfs", "tracefs",
		"securityfs", "pstore", "bpf", "fusectl", "configfs", "devpts",
		"autofs", "binfmt_misc", "nsfs", "mqueue", "functionfs",
		"selinuxfs", "efivarfs", nullptr
	};
	return !is_one_of(fstype, names);
}

static bool
has_user_xattr(const std::string& fstype)
{
	static const char* names[] = {
		"ext2", "ext3", "ext4", "btrfs", "xfs", "tmpfs", "zfs",
		"bcachefs", "f2fs", "jfs", "reiserfs", "overlay", nullptr
	};
	return is_one_of(fstype, names);
}

static void
copy_field(char* dest, size_t size, const std::string& src)
{
	if (size == 0)
		return;
	size_t length = src.size();
	if (length >= size)
		length = size - 1;
	memcpy(dest, src.data(), length);
	dest[length] = '\0';
}

static std::string
normalize_mount_path(const std::string& path)
{
	if (path.empty())
		return path;
	std::string trimmed = path;
	while (trimmed.size() > 1 && trimmed.back() == '/')
		trimmed.pop_back();
	return trimmed;
}

static bool
is_mount_root(const std::string& path)
{
	return normalize_mount_path(path) == "/";
}

static bool
path_is_under(const std::string& path, const char* root)
{
	std::string normal = normalize_mount_path(path);
	size_t length = strlen(root);
	if (normal.compare(0, length, root) != 0)
		return false;
	return normal.size() == length || normal[length] == '/';
}

// Pseudo filesystems never shown as disks. The only copy of this list.
static bool
is_desktop_pseudo(const std::string& fstype)
{
	static const char* names[] = {
		"proc", "sysfs", "devtmpfs", "devpts", "cgroup", "cgroup2",
		"pstore", "bpf", "tracefs", "debugfs", "securityfs", "configfs",
		"fusectl", "mqueue", "hugetlbfs", "ramfs", "autofs", "binfmt_misc",
		"efivarfs", "nsfs", "rpc_pipefs", "nfsd", "selinuxfs", "tmpfs",
		nullptr
	};
	return is_one_of(fstype, names);
}

static bool
is_shared_fstype(const std::string& fstype)
{
	static const char* names[] = {
		"nfs", "nfs4", "cifs", "smb3", "smbfs", nullptr
	};
	return is_one_of(fstype, names);
}

static bool
better_representative(const std::string& candPoint, const std::string& candRoot,
	const std::string& curPoint, const std::string& curRoot)
{
	bool candAtRoot = is_mount_root(candPoint);
	bool curAtRoot = is_mount_root(curPoint);
	if (candAtRoot != curAtRoot)
		return candAtRoot;
	bool candFsRoot = is_mount_root(candRoot);
	bool curFsRoot = is_mount_root(curRoot);
	if (candFsRoot != curFsRoot)
		return candFsRoot;
	return false;
}

static std::string
read_label_uncached(const std::string& point)
{
	int fd = open(point.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return std::string();
	char label[FSLABEL_MAX];
	memset(label, 0, sizeof(label));
	if (ioctl(fd, FS_IOC_GETFSLABEL, label) != 0) {
		close(fd);
		return std::string();
	}
	close(fd);
	label[FSLABEL_MAX - 1] = '\0';
	size_t length = strlen(label);
	while (length > 0 && (label[length - 1] == ' ' || label[length - 1] == '\n'
		|| label[length - 1] == '\r' || label[length - 1] == '\t')) {
		length--;
	}
	label[length] = '\0';
	return std::string(label);
}

// fs_stat_dev runs for every BVolume query, so the label is read once per
// mount (device + mount point), not per call. Network filesystems are never
// opened for it: they have no label ioctl and the open can block.
std::mutex gLabelLock;
std::map<std::pair<dev_t, std::string>, std::string> gLabels;

static std::string
read_label(const Mount& mount)
{
	if (is_shared_fstype(mount.fstype))
		return std::string();
	std::pair<dev_t, std::string> key(mount.dev, mount.point);
	{
		std::lock_guard<std::mutex> guard(gLabelLock);
		auto it = gLabels.find(key);
		if (it != gLabels.end())
			return it->second;
	}
	std::string label = read_label_uncached(mount.point);
	std::lock_guard<std::mutex> guard(gLabelLock);
	gLabels[key] = label;
	return label;
}

// Drop labels of mounts that are gone, so a reused loop device with a new
// image is read again.
static void
prune_labels(const std::vector<Mount>& mounts)
{
	std::lock_guard<std::mutex> guard(gLabelLock);
	for (auto it = gLabels.begin(); it != gLabels.end();) {
		bool live = false;
		for (const Mount& mount : mounts) {
			if (mount.dev == it->first.first && mount.point == it->first.second) {
				live = true;
				break;
			}
		}
		it = live ? std::next(it) : gLabels.erase(it);
	}
}

// A real label is kept, including a volume that is genuinely named "Root".
// An empty label on "/" is Kanso. Any other empty label is the last path
// component. Never the hardcoded names Root or Haiku.
static std::string
desktop_volume_name(const std::string& point, const std::string& label)
{
	if (!label.empty())
		return label;
	std::string trimmed = normalize_mount_path(point);
	if (trimmed.empty() || trimmed == "/")
		return "Kanso";
	size_t slash = trimmed.rfind('/');
	if (slash == std::string::npos)
		return trimmed;
	std::string leaf = trimmed.substr(slash + 1);
	if (leaf.empty())
		return "Kanso";
	return leaf;
}

static bool
read_mounts(std::vector<Mount>* mounts, int* errorOut)
{
	FILE* file = fopen("/proc/self/mountinfo", "r");
	if (file == nullptr) {
		*errorOut = errno;
		return false;
	}
	char* line = nullptr;
	size_t cap = 0;
	while (getline(&line, &cap, file) != -1) {
		std::string text(line);
		size_t sep = text.find(" - ");
		if (sep == std::string::npos)
			continue;
		std::vector<std::string> left = split_fields(text.substr(0, sep));
		std::vector<std::string> right = split_fields(text.substr(sep + 3));
		if (left.size() < 6 || right.size() < 2)
			continue;
		Mount mount;
		mount.fsroot = left[3];
		mount.point = left[4];
		mount.options = left[5];
		if (sscanf(left[2].c_str(), "%u:%u", &mount.major, &mount.minor) != 2)
			continue;
		mount.fstype = right[0];
		mount.source = right[1];

		struct stat st;
		if (stat(mount.point.c_str(), &st) == 0) {
			mount.dev = st.st_dev;
			mount.root = st.st_ino;
			// Remember filesystem-root mounts only. A bind of /usr onto
			// /mnt/usr has the same inode as /usr; caching that path would
			// hide the real directory.
			if (is_mount_root(mount.fsroot) || is_mount_root(mount.point))
				remember_node(mount.dev, mount.root, normalize_mount_path(mount.point));
		} else {
			mount.dev = makedev(mount.major, mount.minor);
			mount.root = 0;
		}
		mounts->push_back(mount);
	}
	free(line);
	fclose(file);
	if (gVfsRegistered.load(std::memory_order_acquire)) {
		dev_t dev = gVfsDev.load(std::memory_order_relaxed);
		bool collide = false;
		for (const Mount& mount : *mounts) {
			if (mount.dev == dev) {
				collide = true;
				break;
			}
		}
		if (!collide) {
			Mount mount;
			mount.synthetic = true;
			mount.dev = dev;
			mount.root = 1;
			mount.major = major(dev);
			mount.minor = minor(dev);
			mount.point = kVfsMountPoint;
			mount.fsroot = "/";
			mount.source = "filetree";
			mount.fstype = "filetree";
			mount.options = "rw";
			mounts->push_back(std::move(mount));
		}
	}
	prune_labels(*mounts);
	return true;
}

// Volume lookups come in bursts, so they share one parsed list for 500 ms.
// Both are guarded by gMountLock.
static std::vector<Mount> gCachedMounts;
static struct timespec gCacheTime = {0, 0};

// Reads the list and keeps it. The node monitor comes here when the kernel
// reports a mount: an old list would show it no change, and the event would
// be lost. The lookups that follow the event then see the new list too.
static bool
read_mounts_fresh(std::vector<Mount>* mounts, int* errorOut)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	if (!read_mounts(mounts, errorOut))
		return false;
	gCachedMounts = *mounts;
	gCacheTime = now;
	return true;
}

static bool
read_mounts_cached(std::vector<Mount>* mounts, int* errorOut)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	int64_t elapsed_ms = (now.tv_sec - gCacheTime.tv_sec) * 1000
		+ (now.tv_nsec - gCacheTime.tv_nsec) / 1000000;
	if (elapsed_ms < 500 && !gCachedMounts.empty()) {
		*mounts = gCachedMounts;
		return true;
	}
	return read_mounts_fresh(mounts, errorOut);
}

// True when path is under the registered filetree mount. Relative paths
// stay on the host device that stat reports.
static bool
vfs_dev_for_path(const char* path, dev_t* devOut)
{
	if (!gVfsRegistered.load(std::memory_order_acquire))
		return false;
	if (path == nullptr || path[0] == '\0')
		return false;
	std::string normal = normalize_mount_path(path);
	std::string root = normalize_mount_path(kVfsMountPoint);
	if (normal.empty() || root.empty())
		return false;
	if (root == "/") {
		if (normal[0] != '/')
			return false;
	} else if (normal.compare(0, root.size(), root) != 0
		|| (normal.size() != root.size() && normal[root.size()] != '/')) {
		return false;
	}
	if (devOut != nullptr)
		*devOut = gVfsDev.load(std::memory_order_relaxed);
	return true;
}

static bool
removable(unsigned major, unsigned minor)
{
	char path[64];
	snprintf(path, sizeof(path), "/sys/dev/block/%u:%u/removable", major, minor);
	FILE* file = fopen(path, "r");
	if (file == nullptr)
		return false;
	int value = 0;
	int got = fscanf(file, "%d", &value);
	fclose(file);
	return got == 1 && value != 0;
}

static int
fill_vfs_info(const Mount& mount, struct fs_info* info)
{
	memset(info, 0, sizeof(*info));
	info->dev = mount.dev;
	info->root = mount.root;
	info->block_size = 4096;
	info->io_size = 4096;
	// Attributes, indexes, and BEOS:TYPE live in PostgreSQL. LISTEN/NOTIFY
	// is the node monitor. Not read-only, not removable, not shared.
	info->flags = B_FS_IS_PERSISTENT | B_FS_HAS_MIME | B_FS_HAS_ATTR
		| B_FS_HAS_QUERY | B_FS_SUPPORTS_NODE_MONITORING;
	copy_field(info->device_name, B_DEV_NAME_LENGTH, mount.source);
	copy_field(info->volume_name, B_FILE_NAME_LENGTH,
		desktop_volume_name(mount.point, std::string()));
	copy_field(info->fsh_name, B_OS_NAME_LENGTH, mount.fstype);
	return 0;
}

static int
fill_info(const Mount& mount, struct fs_info* info)
{
	if (mount.synthetic)
		return fill_vfs_info(mount, info);
	struct statvfs vfs;
	if (statvfs(mount.point.c_str(), &vfs) != 0)
		return -1;
	memset(info, 0, sizeof(*info));
	info->dev = mount.dev;
	info->root = mount.root;
	info->block_size = vfs.f_frsize != 0 ? static_cast<off_t>(vfs.f_frsize)
		: static_cast<off_t>(vfs.f_bsize);
	info->io_size = static_cast<off_t>(vfs.f_bsize);
	info->total_blocks = static_cast<off_t>(vfs.f_blocks);
	info->free_blocks = static_cast<off_t>(vfs.f_bfree);
	info->total_nodes = static_cast<off_t>(vfs.f_files);
	info->free_nodes = static_cast<off_t>(vfs.f_ffree);
	uint32 flags = 0;
	if (has_token(mount.options, "ro"))
		flags |= B_FS_IS_READONLY;
	if (!is_nonpersistent(mount.fstype))
		flags |= B_FS_IS_PERSISTENT;
	if (is_shared_fstype(mount.fstype))
		flags |= B_FS_IS_SHARED;
	if (has_user_xattr(mount.fstype)) {
		flags |= B_FS_HAS_ATTR;
		// Queries scan typed xattrs. There is no BFS index; fs_create_index
		// stays B_UNSUPPORTED. KnowsQuery() is what Mail and Tracker check
		// before they call _kern_open_query.
		flags |= B_FS_HAS_QUERY;
	}
	if (supports_node_monitor(mount.fstype))
		flags |= B_FS_SUPPORTS_NODE_MONITORING;
	if (removable(mount.major, mount.minor))
		flags |= B_FS_IS_REMOVABLE;
	info->flags = flags;
	copy_field(info->device_name, B_DEV_NAME_LENGTH, mount.source);
	copy_field(info->volume_name, B_FILE_NAME_LENGTH,
		desktop_volume_name(mount.point, read_label(mount)));
	copy_field(info->fsh_name, B_OS_NAME_LENGTH, mount.fstype);
	return 0;
}

// The device that document refs (/users, /shared) carry. It is not a host
// mount and not in next_dev's list; fs_stat_dev answers for it so that
// BVolume::KnowsAttr is true and the registrar writes BEOS:TYPE there.
static int
fill_document_info(struct fs_info* info)
{
	Mount mount;
	mount.synthetic = true;
	mount.dev = vfs_node_dev();
	mount.root = 1;
	mount.major = major(mount.dev);
	mount.minor = minor(mount.dev);
	mount.point = "/users";
	mount.fsroot = "/";
	mount.source = "filetree";
	mount.fstype = "filetree";
	mount.options = "rw";
	return fill_vfs_info(mount, info);
}

static const Mount*
representative_of(const std::vector<Mount>& mounts, dev_t device)
{
	const Mount* best = nullptr;
	for (const Mount& mount : mounts) {
		if (mount.dev != device)
			continue;
		if (best == nullptr || better_representative(mount.point, mount.fsroot,
			best->point, best->fsroot)) {
			best = &mount;
		}
	}
	return best;
}

void
classify_desktop_volumes(const std::vector<DesktopMountRow>& rows,
	std::vector<DesktopDisk>* disks)
{
	disks->clear();
	std::vector<dev_t> seen;
	for (size_t i = 0; i < rows.size(); i++) {
		if (std::find(seen.begin(), seen.end(), rows[i].dev) != seen.end())
			continue;
		seen.push_back(rows[i].dev);
		const DesktopMountRow* rep = &rows[i];
		for (size_t j = i + 1; j < rows.size(); j++) {
			if (rows[j].dev != rows[i].dev)
				continue;
			if (better_representative(rows[j].point, rows[j].fsroot,
				rep->point, rep->fsroot)) {
				rep = &rows[j];
			}
		}
		// A second mount of this dev_t is not its own disk. A bind or a
		// subtree (mountinfo root is not "/") is not a disk either. Do not
		// hide a mount only because its mount-point directory lives on /.
		if (rep->fstype.empty() || is_desktop_pseudo(rep->fstype))
			continue;
		// /proc, /sys, /dev, and /run are not desktop disks. A stick
		// mounted under /run/kanso/volumes is the exception.
		if (path_is_under(rep->point, "/proc") || path_is_under(rep->point, "/sys")
			|| path_is_under(rep->point, "/dev")) {
			continue;
		}
		if (path_is_under(rep->point, "/run")
			&& !path_is_under(rep->point, "/run/kanso/volumes")) {
			continue;
		}
		if (!is_mount_root(rep->point) && !is_mount_root(rep->fsroot))
			continue;
		DesktopDisk disk;
		disk.dev = rep->dev;
		disk.name = desktop_volume_name(rep->point, rep->label);
		disk.shared = is_shared_fstype(rep->fstype);
		disk.persistent = !is_nonpersistent(rep->fstype);
		disks->push_back(disk);
	}
}

static void
unique_volumes(const std::vector<Mount>& mounts, std::vector<ListedVolume>* out)
{
	out->clear();
	std::vector<dev_t> seen;
	for (const Mount& mount : mounts) {
		if (std::find(seen.begin(), seen.end(), mount.dev) != seen.end())
			continue;
		seen.push_back(mount.dev);
		const Mount* rep = representative_of(mounts, mount.dev);
		if (rep == nullptr)
			continue;
		ListedVolume item;
		item.dev = rep->dev;
		item.ino = rep->root;
		item.point = rep->point;
		item.fsroot = rep->fsroot;
		out->push_back(item);
	}
}

bool
list_unique_volumes(std::vector<ListedVolume>* out)
{
	std::lock_guard<std::mutex> guard(gMountLock);
	std::vector<Mount> mounts;
	int error = 0;
	if (!read_mounts_fresh(&mounts, &error))
		return false;
	unique_volumes(mounts, out);
	return true;
}

// Called while the node-monitor lock is held. Does not take gMountLock,
// so that lock cannot be acquired in the opposite order. For the same
// reason it leaves the kept list alone.
bool
list_unique_volumes_for_monitor(std::vector<ListedVolume>* out)
{
	std::vector<Mount> mounts;
	int error = 0;
	if (!read_mounts(&mounts, &error))
		return false;
	unique_volumes(mounts, out);
	return true;
}

// The filetree volume is part of the kept list.
static void
forget_kept_mounts()
{
	std::lock_guard<std::mutex> guard(gMountLock);
	gCachedMounts.clear();
}

void
register_vfs_volume(dev_t dev)
{
	if (dev == static_cast<dev_t>(-1))
		return;
	gVfsDev.store(dev, std::memory_order_relaxed);
	gVfsRegistered.store(true, std::memory_order_release);
	forget_kept_mounts();
}

void
unregister_vfs_volume()
{
	gVfsRegistered.store(false, std::memory_order_release);
	forget_kept_mounts();
}

}  // namespace fs
}  // namespace kanso

extern "C" dev_t
dev_for_path(const char* path)
{
	if (path == nullptr) {
		errno = EINVAL;
		return static_cast<dev_t>(-1);
	}
	dev_t vfsDev = 0;
	if (kanso::fs::vfs_dev_for_path(path, &vfsDev))
		return vfsDev;
	struct stat st;
	if (stat(path, &st) != 0)
		return static_cast<dev_t>(-1);
	return st.st_dev;
}

extern "C" dev_t
next_dev(int32* cookie)
{
	if (cookie == nullptr || *cookie < 0) {
		errno = EINVAL;
		return static_cast<dev_t>(-1);
	}
	std::lock_guard<std::mutex> guard(kanso::fs::gMountLock);
	std::vector<kanso::fs::Mount> mounts;
	int error = 0;
	if (!kanso::fs::read_mounts_cached(&mounts, &error)) {
		errno = error;
		return static_cast<dev_t>(-1);
	}
	std::vector<dev_t> unique;
	for (const kanso::fs::Mount& mount : mounts) {
		if (std::find(unique.begin(), unique.end(), mount.dev) == unique.end())
			unique.push_back(mount.dev);
	}
	if (static_cast<size_t>(*cookie) >= unique.size()) {
		errno = EINVAL;
		return static_cast<dev_t>(-1);
	}
	dev_t device = unique[static_cast<size_t>(*cookie)];
	*cookie += 1;
	return device;
}

extern "C" int
fs_stat_dev(dev_t device, struct fs_info* info)
{
	if (info == nullptr) {
		errno = EINVAL;
		return -1;
	}
	std::lock_guard<std::mutex> guard(kanso::fs::gMountLock);
	std::vector<kanso::fs::Mount> mounts;
	int error = 0;
	if (!kanso::fs::read_mounts_cached(&mounts, &error)) {
		errno = error;
		return -1;
	}
	const kanso::fs::Mount* mount = kanso::fs::representative_of(mounts, device);
	if (mount == nullptr && device == kanso::fs::vfs_node_dev())
		return kanso::fs::fill_document_info(info);
	if (mount == nullptr) {
		errno = ENOENT;
		return -1;
	}
	return kanso::fs::fill_info(*mount, info);
}

extern "C" status_t
_kern_write_fs_info(dev_t /*device*/, const struct fs_info* /*info*/, int /*mask*/)
{
	// Linux has no generic volume rename. FS_WRITE_FSINFO_NAME cannot be honored.
	return B_NOT_SUPPORTED;
}

extern "C" bool
kanso_volume_on_desktop(dev_t device)
{
	std::lock_guard<std::mutex> guard(kanso::fs::gMountLock);
	std::vector<kanso::fs::Mount> mounts;
	int error = 0;
	if (!kanso::fs::read_mounts_cached(&mounts, &error))
		return false;
	std::vector<kanso::fs::DesktopMountRow> rows;
	rows.reserve(mounts.size());
	for (const kanso::fs::Mount& mount : mounts) {
		kanso::fs::DesktopMountRow row;
		row.dev = mount.dev;
		row.point = mount.point;
		row.fsroot = mount.fsroot;
		row.fstype = mount.fstype;
		rows.push_back(row);
	}
	std::vector<kanso::fs::DesktopDisk> disks;
	kanso::fs::classify_desktop_volumes(rows, &disks);
	for (const kanso::fs::DesktopDisk& disk : disks) {
		if (disk.dev == device)
			return true;
	}
	return false;
}
