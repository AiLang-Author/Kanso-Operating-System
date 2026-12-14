// VFS half of libkanso, ported from Kanso's Linux build libroot
// (src/haiku-upstream/src/build/libroot/fs.cpp, fs_descriptors.cpp) and the
// kernel fd syscalls. Differences a desktop runtime needs:
// - every table is locked (the build libroot is single-threaded)
// - *at calls on directory fds, pread/pwrite (pos -1 is the fd position)
// - status_t is B_FROM_POSIX_ERROR(errno), never a bare errno
// - birth time comes from statx(STATX_BTIME), else mtime
// - (dev, ino) paths go through the bounded cache in path_cache.cpp
#include "fs/descriptors.h"
#include "fs/path_cache.h"
#include "fs/posix_status.h"
#include "fs/query_scan.h"
#include "fs/vfs_session.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/sysmacros.h>

#include <string>

#include <NodeMonitor.h>
#include <syscalls.h>

namespace kanso {
namespace fs {

constexpr int kOpenNoTraverse = 0x2000;

// Internal linkage: the extern "C" syscalls below call these by name.
static int
linux_flags(int openMode, bool noTraverse)
{
	int flags = openMode & ~kOpenNoTraverse;
	if (noTraverse)
		flags |= O_NOFOLLOW;
	flags |= O_CLOEXEC;
	return flags;
}

static status_t
fill_stat(struct stat* st, const struct statx& sx)
{
	memset(st, 0, sizeof(*st));
	st->st_dev = makedev(sx.stx_dev_major, sx.stx_dev_minor);
	st->st_ino = sx.stx_ino;
	st->st_mode = sx.stx_mode;
	st->st_nlink = sx.stx_nlink;
	st->st_uid = sx.stx_uid;
	st->st_gid = sx.stx_gid;
	st->st_rdev = makedev(sx.stx_rdev_major, sx.stx_rdev_minor);
	st->st_size = sx.stx_size;
	st->st_blksize = sx.stx_blksize;
	st->st_blocks = sx.stx_blocks;
	st->st_atim.tv_sec = sx.stx_atime.tv_sec;
	st->st_atim.tv_nsec = sx.stx_atime.tv_nsec;
	st->st_mtim.tv_sec = sx.stx_mtime.tv_sec;
	st->st_mtim.tv_nsec = sx.stx_mtime.tv_nsec;
	st->st_ctim.tv_sec = sx.stx_ctime.tv_sec;
	st->st_ctim.tv_nsec = sx.stx_ctime.tv_nsec;
	// No btime on this filesystem (tmpfs, some network mounts): use mtime.
	if ((sx.stx_mask & STATX_BTIME) != 0)
		st->st_crtime = sx.stx_btime.tv_sec;
	else
		st->st_crtime = sx.stx_mtime.tv_sec;
	return B_OK;
}

static status_t
stat_at(int dirfd, const char* path, bool traverse, struct stat* st)
{
	struct statx sx;
	memset(&sx, 0, sizeof(sx));
	unsigned int mask = STATX_BASIC_STATS | STATX_BTIME;
	int flags = traverse ? 0 : AT_SYMLINK_NOFOLLOW;
	int rc;
	if (path == nullptr)
		rc = statx(dirfd, "", AT_EMPTY_PATH | AT_SYMLINK_NOFOLLOW, mask, &sx);
	else
		rc = statx(dirfd, path, flags, mask, &sx);
	if (rc != 0) {
		if (path == nullptr) {
			if (fstat(dirfd, st) != 0)
				return posix_status();
		} else if (fstatat(dirfd, path, st, flags) != 0) {
			return posix_status();
		}
		st->st_crtime = st->st_mtime;
		return B_OK;
	}
	return fill_stat(st, sx);
}

static std::string
absolute_from(int dirfd, const char* path)
{
	if (path == nullptr)
		return fd_path(dirfd);
	if (path[0] == '/')
		return normalize_path(path);
	std::string base = fd_path(dirfd);
	if (base.empty())
		return std::string();
	if (base == "/")
		return normalize_path(std::string("/") + path);
	return normalize_path(base + "/" + path);
}

static std::string
joined_path(int dirfd, const char* path, const std::string& symlinkBase)
{
	if (path == nullptr)
		return symlinkBase.empty() ? fd_path(dirfd) : symlinkBase;
	if (!symlinkBase.empty())
		return normalize_path(symlinkBase + "/" + path);
	return absolute_from(dirfd, path);
}

// A FileTree path through the links it holds (vfs_route). *document says
// whether it still names a FileTree node; *moved, that a link led it out,
// so the kernel call that follows uses *full, absolute.
static status_t
route_path(std::string* full, bool followLast, bool* document, bool* moved)
{
	*document = false;
	*moved = false;
	if (full->empty() || !vfs_document_path(*full))
		return B_OK;
	std::string routed;
	status_t error = vfs_route(*full, followLast, &routed);
	if (error != B_OK)
		return error;
	*full = routed;
	*document = vfs_document_path(routed);
	*moved = !*document;
	return B_OK;
}

static int
open_node(int dirfd, const char* path, int openMode, int perms, bool knownDir)
{
	bool noTraverse = (openMode & kOpenNoTraverse) != 0;
	std::string document = absolute_from(dirfd, path);
	bool inTree = false;
	bool moved = false;
	status_t routeError = route_path(&document, !noTraverse, &inTree, &moved);
	if (routeError != B_OK)
		return routeError;
	if (inTree)
		return vfs_open_document(document, openMode, knownDir);
	if (moved)
		return open_node(AT_FDCWD, document.c_str(), openMode, perms, knownDir);

	int flags = linux_flags(openMode, noTraverse);
	if (knownDir)
		flags |= O_DIRECTORY;

	if (path != nullptr && noTraverse) {
		struct stat st;
		if (fstatat(dirfd, path, &st, AT_SYMLINK_NOFOLLOW) == 0
			&& S_ISLNK(st.st_mode)) {
			std::string full = absolute_from(dirfd, path);
			if (full.empty())
				return B_ENTRY_NOT_FOUND;
			remember_node(st.st_dev, st.st_ino, full);
			return add_symlink(full, st.st_dev, st.st_ino);
		}
	}

	int fd;
	if (path == nullptr) {
		std::string full = fd_path(dirfd);
		if (full.empty())
			return B_ENTRY_NOT_FOUND;
		fd = open(full.c_str(), flags, perms);
	} else {
		fd = openat(dirfd, path, flags, perms);
	}
	if (fd < 0)
		return posix_status();

	struct stat st;
	status_t error = stat_at(fd, nullptr, true, &st);
	if (error != B_OK) {
		close(fd);
		return error;
	}
	if (knownDir && !S_ISDIR(st.st_mode)) {
		close(fd);
		return B_NOT_A_DIRECTORY;
	}

	std::string full = path == nullptr ? fd_path(dirfd) : absolute_from(dirfd, path);
	if (!full.empty()) {
		remember_node(st.st_dev, st.st_ino, full);
		if (S_ISDIR(st.st_mode))
			remember_path(full);
		else
			remember_path(full);
	} else {
		full = fd_path(fd);
		if (!full.empty())
			remember_path(full);
	}

	Kind kind = S_ISDIR(st.st_mode) ? Kind::Dir : Kind::File;
	return adopt_fd(kind, fd, full, st.st_dev, st.st_ino);
}

// Directory fd to use for a relative lookup. Symlink descriptors have no
// Linux fd; the caller then uses the absolute path instead.
static status_t
base_dirfd(int fd, const char* path, int* dirfd, std::string* symlinkBase)
{
	*dirfd = AT_FDCWD;
	if (path && path[0] == '/')
		return B_OK;
	if (fd < 0)
		return B_OK;
	std::shared_ptr<Descriptor> descriptor = lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;
	if (descriptor->kind == Kind::Symlink
		|| (descriptor->kind == Kind::Dir && descriptor->linux_fd < 0
			&& descriptor->vfs_file_id != 0)) {
		*symlinkBase = descriptor->path;
		return B_OK;
	}
	if (descriptor->linux_fd < 0)
		return B_FILE_ERROR;
	*dirfd = descriptor->linux_fd;
	return B_OK;
}

static status_t
copy_name(const std::string& name, char* buffer, size_t length)
{
	if (buffer == nullptr)
		return B_BAD_VALUE;
	if (name.size() >= length)
		return B_BUFFER_OVERFLOW;
	memcpy(buffer, name.c_str(), name.size() + 1);
	return B_OK;
}

struct LinuxDirent {
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	const char* name;
};

static bool
parse_linux_dirent(const char* p, const char* end, LinuxDirent* out)
{
	if (static_cast<size_t>(end - p) < 19)
		return false;
	memcpy(&out->ino, p, 8);
	memcpy(&out->off, p + 8, 8);
	memcpy(&out->reclen, p + 16, 2);
	if (out->reclen < 19 || p + out->reclen > end)
		return false;
	out->name = p + 19;
	return true;
}

static size_t
kanso_dirent_size(size_t nameLen, size_t bufferLeft, size_t* used)
{
	size_t raw = offsetof(struct dirent, d_name) + nameLen + 1;
	size_t aligned = (raw + 7) & ~size_t{7};
	if (raw > bufferLeft)
		return 0;
	*used = aligned <= bufferLeft ? aligned : raw;
	return *used;
}

static ssize_t
read_directory(Descriptor& descriptor, struct dirent* buffer, size_t bufferSize,
	uint32 maxCount)
{
	if (maxCount == 0)
		return 0;
	if (descriptor.linux_fd < 0 && descriptor.vfs_file_id != 0)
		return vfs_read_directory(descriptor, buffer, bufferSize, maxCount);

	std::lock_guard<std::mutex> guard(descriptor.pos_lock);
	char chunk[8192];
	ssize_t produced = 0;
	char* out = reinterpret_cast<char*>(buffer);
	size_t left = bufferSize;

	while (static_cast<uint32>(produced) < maxCount) {
		off_t chunkStart = lseek(descriptor.linux_fd, 0, SEEK_CUR);
		if (chunkStart < 0)
			return produced > 0 ? produced : posix_status();
		long n = syscall(SYS_getdents64, descriptor.linux_fd, chunk, sizeof(chunk));
		if (n < 0) {
			if (errno == EINTR)
				continue;
			return produced > 0 ? produced : posix_status();
		}
		if (n == 0)
			return produced;

		const char* p = chunk;
		const char* end = chunk + n;
		off_t resume = chunkStart;
		bool resumeSet = false;
		while (p < end && static_cast<uint32>(produced) < maxCount) {
			LinuxDirent ent;
			if (!parse_linux_dirent(p, end, &ent))
				break;
			if (static_cast<uint32>(produced) == maxCount)
				break;
			size_t nameLen = strlen(ent.name);
			size_t used = 0;
			if (kanso_dirent_size(nameLen, left, &used) == 0) {
				resume = resumeSet ? resume : chunkStart;
				if (lseek(descriptor.linux_fd, resume, SEEK_SET) < 0)
					return produced > 0 ? produced : posix_status();
				if (produced == 0)
					return B_BUFFER_OVERFLOW;
				return produced;
			}

			struct stat st;
			if (fstatat(descriptor.linux_fd, ent.name, &st, AT_SYMLINK_NOFOLLOW) != 0) {
				p += ent.reclen;
				resume = ent.off;
				resumeSet = true;
				continue;
			}

			auto* dirent = reinterpret_cast<struct dirent*>(out);
			memset(dirent, 0, used);
			dirent->d_dev = st.st_dev;
			dirent->d_ino = st.st_ino;
			dirent->d_pdev = descriptor.dev;
			dirent->d_pino = descriptor.ino;
			dirent->d_reclen = static_cast<unsigned short>(used);
			memcpy(dirent->d_name, ent.name, nameLen + 1);

			out += used;
			left -= used;
			produced++;
			p += ent.reclen;
			resume = ent.off;
			resumeSet = true;
		}
		if (p < end && resumeSet) {
			if (lseek(descriptor.linux_fd, resume, SEEK_SET) < 0 && produced == 0)
				return posix_status();
			break;
		}
	}
	return produced;
}

static ssize_t
read_query(Descriptor& descriptor, struct dirent* buffer, size_t bufferSize,
	uint32 maxCount)
{
	if (!descriptor.query || maxCount == 0)
		return descriptor.query ? 0 : B_FILE_ERROR;
	std::lock_guard<std::mutex> guard(descriptor.pos_lock);
	ssize_t produced = 0;
	char* out = reinterpret_cast<char*>(buffer);
	size_t left = bufferSize;
	while (static_cast<uint32>(produced) < maxCount) {
		QueryHit hit;
		if (!descriptor.query->Next(&hit))
			return produced;
		size_t used = 0;
		if (kanso_dirent_size(hit.name.size(), left, &used) == 0) {
			descriptor.query->PushBack(std::move(hit));
			if (produced == 0)
				return B_BUFFER_OVERFLOW;
			return produced;
		}
		auto* dirent = reinterpret_cast<struct dirent*>(out);
		memset(dirent, 0, used);
		dirent->d_dev = hit.dev;
		dirent->d_ino = hit.ino;
		dirent->d_pdev = hit.pdev;
		dirent->d_pino = hit.pino;
		dirent->d_reclen = static_cast<unsigned short>(used);
		memcpy(dirent->d_name, hit.name.data(), hit.name.size());
		dirent->d_name[hit.name.size()] = '\0';
		out += used;
		left -= used;
		produced++;
	}
	return produced;
}

static status_t
write_stat_fd(int fd, const struct stat* st, int statMask)
{
	if ((statMask & B_STAT_MODE) != 0) {
		if (fchmod(fd, st->st_mode & 07777) != 0)
			return posix_status();
	}
	if ((statMask & B_STAT_UID) != 0) {
		if (fchown(fd, st->st_uid, static_cast<gid_t>(-1)) != 0)
			return posix_status();
	}
	if ((statMask & B_STAT_GID) != 0) {
		if (fchown(fd, static_cast<uid_t>(-1), st->st_gid) != 0)
			return posix_status();
	}
	if ((statMask & B_STAT_SIZE) != 0) {
		if (ftruncate(fd, st->st_size) != 0)
			return posix_status();
	}
	if ((statMask & (B_STAT_ACCESS_TIME | B_STAT_MODIFICATION_TIME)) != 0) {
		struct stat oldStat;
		if (fstat(fd, &oldStat) != 0)
			return posix_status();
		struct timespec times[2];
		times[0] = (statMask & B_STAT_ACCESS_TIME) ? st->st_atim : oldStat.st_atim;
		times[1] = (statMask & B_STAT_MODIFICATION_TIME) ? st->st_mtim : oldStat.st_mtim;
		if (futimens(fd, times) != 0)
			return posix_status();
	}
	// Linux has no generic way to set birth time or ctime.
	if ((statMask & (B_STAT_CREATION_TIME | B_STAT_CHANGE_TIME)) != 0)
		return B_NOT_SUPPORTED;
	return B_OK;
}

static status_t
write_stat_at(int dirfd, const char* path, bool traverse, const struct stat* st,
	int statMask)
{
	int follow = traverse ? 0 : AT_SYMLINK_NOFOLLOW;
	if (!traverse) {
		struct stat lst;
		if (fstatat(dirfd, path, &lst, AT_SYMLINK_NOFOLLOW) != 0)
			return posix_status();
		if (S_ISLNK(lst.st_mode))
			return B_NOT_SUPPORTED;
	}
	if ((statMask & B_STAT_MODE) != 0) {
		if (fchmodat(dirfd, path, st->st_mode & 07777, 0) != 0)
			return posix_status();
	}
	if ((statMask & (B_STAT_UID | B_STAT_GID)) != 0) {
		uid_t uid = (statMask & B_STAT_UID) ? st->st_uid : static_cast<uid_t>(-1);
		gid_t gid = (statMask & B_STAT_GID) ? st->st_gid : static_cast<gid_t>(-1);
		if (fchownat(dirfd, path, uid, gid, follow) != 0)
			return posix_status();
	}
	if ((statMask & B_STAT_SIZE) != 0) {
		int fd = openat(dirfd, path, O_WRONLY | O_CLOEXEC);
		if (fd < 0)
			return posix_status();
		int rc = ftruncate(fd, st->st_size);
		int error = errno;
		close(fd);
		if (rc != 0)
			return posix_status(error);
	}
	if ((statMask & (B_STAT_ACCESS_TIME | B_STAT_MODIFICATION_TIME)) != 0) {
		struct stat oldStat;
		if (fstatat(dirfd, path, &oldStat, follow) != 0)
			return posix_status();
		struct timespec times[2];
		times[0] = (statMask & B_STAT_ACCESS_TIME) ? st->st_atim : oldStat.st_atim;
		times[1] = (statMask & B_STAT_MODIFICATION_TIME) ? st->st_mtim : oldStat.st_mtim;
		if (utimensat(dirfd, path, times, follow) != 0)
			return posix_status();
	}
	if ((statMask & (B_STAT_CREATION_TIME | B_STAT_CHANGE_TIME)) != 0)
		return B_NOT_SUPPORTED;
	return B_OK;
}

static ssize_t
positioned_io(Descriptor& descriptor, off_t pos, bool write, void* buffer,
	size_t size)
{
	if (pos < -1)
		return B_BAD_VALUE;
	if (descriptor.kind != Kind::File && descriptor.kind != Kind::Dir)
		return B_FILE_ERROR;
	if (descriptor.linux_fd < 0) {
		if (descriptor.vfs_file_id != 0)
			return vfs_positioned_io(descriptor, pos, write, buffer, size);
		return B_FILE_ERROR;
	}

	off_t at = pos;
	if (pos == -1) {
		std::lock_guard<std::mutex> guard(descriptor.pos_lock);
		at = descriptor.pos;
		ssize_t n = write
			? pwrite(descriptor.linux_fd, buffer, size, at)
			: pread(descriptor.linux_fd, buffer, size, at);
		if (n < 0)
			return posix_status();
		descriptor.pos = at + n;
		return n;
	}

	ssize_t n = write
		? pwrite(descriptor.linux_fd, buffer, size, at)
		: pread(descriptor.linux_fd, buffer, size, at);
	if (n < 0)
		return posix_status();
	return n;
}

}  // namespace fs
}  // namespace kanso

using kanso::fs::posix_status;

extern "C" int
_kern_open(int fd, const char* path, int openMode, int perms)
{
	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	if (!symlinkBase.empty()) {
		std::string full = path == nullptr
			? symlinkBase
			: kanso::fs::normalize_path(symlinkBase + "/" + path);
		return kanso::fs::open_node(AT_FDCWD, full.c_str(), openMode, perms, false);
	}
	return kanso::fs::open_node(dirfd, path, openMode, perms, false);
}

extern "C" int
_kern_open_entry_ref(dev_t device, ino_t inode, const char* name, int openMode,
	int perms)
{
	std::string path;
	status_t error = kanso::fs::resolve_entry(device, inode, name, path);
	if (error != B_OK)
		return error;
	return kanso::fs::open_node(AT_FDCWD, path.c_str(), openMode, perms, false);
}

extern "C" int
_kern_open_dir(int fd, const char* path)
{
	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	if (!symlinkBase.empty()) {
		std::string full = path == nullptr
			? symlinkBase
			: kanso::fs::normalize_path(symlinkBase + "/" + path);
		return kanso::fs::open_node(AT_FDCWD, full.c_str(), O_RDONLY, 0, true);
	}
	if (path == nullptr && fd >= 0)
		return kanso::fs::dup_descriptor(fd);
	return kanso::fs::open_node(dirfd, path, O_RDONLY, 0, true);
}

extern "C" int
_kern_open_dir_entry_ref(dev_t device, ino_t inode, const char* name)
{
	std::string path;
	status_t error = kanso::fs::resolve_entry(device, inode, name, path);
	if (error != B_OK)
		return error;
	return kanso::fs::open_node(AT_FDCWD, path.c_str(), O_RDONLY, 0, true);
}

extern "C" int
_kern_open_parent_dir(int fd, char* name, size_t nameLength)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;
	std::string self = descriptor->path.empty()
		? kanso::fs::fd_path(descriptor->linux_fd) : descriptor->path;
	if (self.empty())
		return B_ENTRY_NOT_FOUND;
	self = kanso::fs::normalize_path(self);

	if (kanso::fs::vfs_session_node(*descriptor)) {
		if (descriptor->kind != kanso::fs::Kind::Dir)
			return B_NOT_A_DIRECTORY;
		std::string parent = kanso::fs::parent_path(self);
		std::string leaf = self == "/" ? std::string(".") : self.substr(self.find_last_of('/') + 1);
		status_t error = kanso::fs::copy_name(leaf, name, nameLength);
		if (error != B_OK)
			return error;
		return kanso::fs::open_node(AT_FDCWD, parent.c_str(), O_RDONLY, 0, true);
	}

	struct stat st;
	status_t error = kanso::fs::stat_at(
		descriptor->linux_fd >= 0 ? descriptor->linux_fd : AT_FDCWD,
		descriptor->linux_fd >= 0 ? nullptr : self.c_str(), false, &st);
	if (error != B_OK)
		return error;
	if (!S_ISDIR(st.st_mode))
		return B_NOT_A_DIRECTORY;

	std::string parent = kanso::fs::parent_path(self);
	std::string leaf;
	if (self == "/") {
		leaf = ".";
	} else {
		auto slash = self.find_last_of('/');
		leaf = slash == std::string::npos ? self : self.substr(slash + 1);
	}
	error = kanso::fs::copy_name(leaf, name, nameLength);
	if (error != B_OK)
		return error;

	kanso::fs::remember_node(st.st_dev, st.st_ino, self);
	return kanso::fs::open_node(AT_FDCWD, parent.c_str(), O_RDONLY, 0, true);
}

extern "C" status_t
_kern_close(int fd)
{
	return kanso::fs::close_fd(fd);
}

extern "C" int
_kern_dup(int fd)
{
	return kanso::fs::dup_descriptor(fd);
}

extern "C" status_t
_kern_fsync(int fd, bool dataOnly)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;
	if (descriptor->linux_fd < 0) {
		if (descriptor->vfs_file_id != 0)
			return B_OK;
		return B_FILE_ERROR;
	}
	int rc = dataOnly ? fdatasync(descriptor->linux_fd) : fsync(descriptor->linux_fd);
	return rc == 0 ? B_OK : posix_status();
}

extern "C" off_t
_kern_seek(int fd, off_t pos, int seekType)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;

	if (descriptor->linux_fd < 0) {
		if (descriptor->vfs_file_id != 0)
			return kanso::fs::vfs_seek(*descriptor, pos, seekType);
		return B_FILE_ERROR;
	}
	std::lock_guard<std::mutex> guard(descriptor->pos_lock);
	off_t base = 0;
	if (seekType == SEEK_SET) {
		base = 0;
	} else if (seekType == SEEK_CUR) {
		base = descriptor->pos;
	} else if (seekType == SEEK_END) {
		struct stat st;
		if (fstat(descriptor->linux_fd, &st) != 0)
			return posix_status();
		base = st.st_size;
	} else {
		return B_BAD_VALUE;
	}
	off_t next = base + pos;
	if (next < 0)
		return B_BAD_VALUE;
	descriptor->pos = next;
	if (descriptor->kind == kanso::fs::Kind::Dir) {
		if (lseek(descriptor->linux_fd, next, SEEK_SET) < 0)
			return posix_status();
	}
	return next;
}

extern "C" ssize_t
_kern_read(int fd, off_t pos, void* buffer, size_t bufferSize)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;
	return kanso::fs::positioned_io(*descriptor, pos, false, buffer, bufferSize);
}

extern "C" ssize_t
_kern_write(int fd, off_t pos, const void* buffer, size_t bufferSize)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;
	return kanso::fs::positioned_io(*descriptor, pos, true,
		const_cast<void*>(buffer), bufferSize);
}

extern "C" ssize_t
_kern_read_dir(int fd, struct dirent* buffer, size_t bufferSize, uint32 maxCount)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;
	if (descriptor->kind == kanso::fs::Kind::AttrDir)
		return kanso::fs::read_attr_dir(*descriptor, buffer, bufferSize, maxCount);
	if (descriptor->kind == kanso::fs::Kind::Query)
		return kanso::fs::read_query(*descriptor, buffer, bufferSize, maxCount);
	if (descriptor->kind != kanso::fs::Kind::Dir)
		return B_FILE_ERROR;
	return kanso::fs::read_directory(*descriptor, buffer, bufferSize, maxCount);
}

extern "C" status_t
_kern_rewind_dir(int fd)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor)
		return B_FILE_ERROR;
	if (descriptor->kind == kanso::fs::Kind::AttrDir) {
		std::lock_guard<std::mutex> guard(descriptor->attr_lock);
		descriptor->listing_index = 0;
		descriptor->listing_valid = false;
		return B_OK;
	}
	if (descriptor->kind == kanso::fs::Kind::Query) {
		std::lock_guard<std::mutex> guard(descriptor->pos_lock);
		if (descriptor->query)
			descriptor->query->Rewind();
		return B_OK;
	}
	if (descriptor->kind != kanso::fs::Kind::Dir)
		return B_FILE_ERROR;
	if (descriptor->linux_fd < 0 && descriptor->vfs_file_id != 0) {
		std::lock_guard<std::mutex> guard(descriptor->pos_lock);
		descriptor->pos = 0;
		descriptor->listing.clear();
		descriptor->listing_valid = false;
		descriptor->listing_plain = false;
		descriptor->listing_index = 0;
		return B_OK;
	}
	std::lock_guard<std::mutex> guard(descriptor->pos_lock);
	if (lseek(descriptor->linux_fd, 0, SEEK_SET) < 0)
		return posix_status();
	descriptor->pos = 0;
	return B_OK;
}

extern "C" status_t
_kern_read_stat(int fd, const char* path, bool traverseLink, struct stat* stat,
	size_t statSize)
{
	if (stat == nullptr || statSize < sizeof(struct stat))
		return B_BAD_VALUE;
	if (path == nullptr) {
		auto descriptor = kanso::fs::lookup(fd);
		if (!descriptor)
			return B_FILE_ERROR;
		if (kanso::fs::vfs_session_node(*descriptor)
			&& !(traverseLink && descriptor->kind == kanso::fs::Kind::Symlink)) {
			return kanso::fs::vfs_stat_node(*descriptor, stat);
		}
		if (kanso::fs::vfs_session_node(*descriptor))
			return _kern_read_stat(AT_FDCWD, descriptor->path.c_str(), true, stat, statSize);
		if (descriptor->kind == kanso::fs::Kind::Symlink || descriptor->linux_fd < 0)
			return kanso::fs::stat_at(AT_FDCWD, descriptor->path.c_str(), traverseLink, stat);
		return kanso::fs::stat_at(descriptor->linux_fd, nullptr, traverseLink, stat);
	}

	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	std::string full = kanso::fs::joined_path(dirfd, path, symlinkBase);
	bool document = false;
	bool moved = false;
	error = kanso::fs::route_path(&full, traverseLink, &document, &moved);
	if (error != B_OK)
		return error;
	if (document)
		return kanso::fs::vfs_stat_path(full, stat);
	if (!symlinkBase.empty() || moved)
		return kanso::fs::stat_at(AT_FDCWD, full.c_str(), traverseLink, stat);
	error = kanso::fs::stat_at(dirfd, path, traverseLink, stat);
	if (error == B_OK) {
		std::string full = kanso::fs::absolute_from(dirfd, path);
		if (!full.empty())
			kanso::fs::remember_node(stat->st_dev, stat->st_ino, full);
	}
	return error;
}

extern "C" status_t
_kern_write_stat(int fd, const char* path, bool traverseLink, const struct stat* stat,
	size_t statSize, int statMask)
{
	if (stat == nullptr || statSize < sizeof(*stat))
		return B_BAD_VALUE;
	if (path == nullptr) {
		auto descriptor = kanso::fs::lookup(fd);
		if (!descriptor)
			return B_FILE_ERROR;
		if (kanso::fs::vfs_session_node(*descriptor))
			return kanso::fs::vfs_write_stat_node(*descriptor, stat, statMask);
		if (descriptor->linux_fd >= 0 && (traverseLink || descriptor->kind != kanso::fs::Kind::Symlink))
			return kanso::fs::write_stat_fd(descriptor->linux_fd, stat, statMask);
		if (descriptor->path.empty())
			return B_FILE_ERROR;
		return kanso::fs::write_stat_at(AT_FDCWD, descriptor->path.c_str(), traverseLink,
			stat, statMask);
	}
	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	std::string full = kanso::fs::joined_path(dirfd, path, symlinkBase);
	bool document = false;
	bool moved = false;
	error = kanso::fs::route_path(&full, traverseLink, &document, &moved);
	if (error != B_OK)
		return error;
	if (document)
		return kanso::fs::vfs_write_stat_path(full, stat, statMask);
	if (!symlinkBase.empty() || moved)
		return kanso::fs::write_stat_at(AT_FDCWD, full.c_str(), traverseLink, stat, statMask);
	return kanso::fs::write_stat_at(dirfd, path, traverseLink, stat, statMask);
}

extern "C" status_t
_kern_read_link(int fd, const char* path, char* buffer, size_t* bufferSize)
{
	if (bufferSize == nullptr)
		return B_BAD_VALUE;
	std::string full;
	if (path == nullptr) {
		auto descriptor = kanso::fs::lookup(fd);
		if (!descriptor)
			return B_FILE_ERROR;
		if (kanso::fs::vfs_session_node(*descriptor))
			return kanso::fs::vfs_read_link_node(*descriptor, buffer, bufferSize);
		if (descriptor->kind == kanso::fs::Kind::Symlink)
			full = descriptor->path;
		else if (descriptor->linux_fd >= 0)
			full = kanso::fs::fd_path(descriptor->linux_fd);
		else
			full = descriptor->path;
	} else {
		int dirfd = AT_FDCWD;
		std::string symlinkBase;
		status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
		if (error != B_OK)
			return error;
		if (!symlinkBase.empty())
			full = kanso::fs::normalize_path(symlinkBase + "/" + path);
		else
			full = kanso::fs::absolute_from(dirfd, path);
	}
	if (full.empty())
		return B_ENTRY_NOT_FOUND;
	bool document = false;
	bool moved = false;
	status_t routeError = kanso::fs::route_path(&full, false, &document, &moved);
	if (routeError != B_OK)
		return routeError;
	if (document)
		return kanso::fs::vfs_read_link(full, buffer, bufferSize);

	size_t capacity = *bufferSize;
	ssize_t n = -1;
	if (buffer != nullptr && capacity > 0)
		n = readlink(full.c_str(), buffer, capacity);
	if (n < 0 && (buffer == nullptr || capacity == 0)) {
		struct stat st;
		if (lstat(full.c_str(), &st) != 0)
			return posix_status();
		*bufferSize = static_cast<size_t>(st.st_size);
		return B_OK;
	}
	if (n < 0)
		return posix_status();
	if (static_cast<size_t>(n) < capacity) {
		buffer[n] = '\0';
		*bufferSize = static_cast<size_t>(n);
	} else {
		struct stat st;
		if (lstat(full.c_str(), &st) != 0)
			return posix_status();
		*bufferSize = static_cast<size_t>(st.st_size);
	}
	return B_OK;
}

extern "C" status_t
_kern_create_symlink(int fd, const char* path, const char* toPath, int /*mode*/)
{
	if (path == nullptr || toPath == nullptr)
		return B_BAD_VALUE;
	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	std::string full = kanso::fs::joined_path(dirfd, path, symlinkBase);
	bool document = false;
	bool moved = false;
	error = kanso::fs::route_path(&full, false, &document, &moved);
	if (error != B_OK)
		return error;
	if (document)
		return kanso::fs::vfs_create_symlink(full, toPath);
	int rc;
	if (!symlinkBase.empty() || moved)
		rc = symlink(toPath, full.c_str());
	else
		rc = symlinkat(toPath, dirfd, path);
	if (rc != 0)
		return posix_status();
	if (!full.empty())
		kanso::fs::remember_path(full);
	return B_OK;
}

extern "C" status_t
_kern_create_dir(int fd, const char* path, int perms)
{
	if (path == nullptr)
		return B_BAD_VALUE;
	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	std::string full = kanso::fs::joined_path(dirfd, path, symlinkBase);
	bool document = false;
	bool moved = false;
	error = kanso::fs::route_path(&full, false, &document, &moved);
	if (error != B_OK)
		return error;
	if (document)
		return kanso::fs::vfs_mkdir(full);
	int rc;
	if (!symlinkBase.empty() || moved)
		rc = mkdir(full.c_str(), static_cast<mode_t>(perms));
	else
		rc = mkdirat(dirfd, path, static_cast<mode_t>(perms));
	if (rc != 0)
		return posix_status();
	if (!full.empty())
		kanso::fs::remember_path(full);
	return B_OK;
}

extern "C" status_t
_kern_remove_dir(int fd, const char* path)
{
	if (path == nullptr)
		return B_BAD_VALUE;
	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	std::string full = kanso::fs::joined_path(dirfd, path, symlinkBase);
	bool document = false;
	bool moved = false;
	error = kanso::fs::route_path(&full, false, &document, &moved);
	if (error != B_OK)
		return error;
	if (document)
		return kanso::fs::vfs_unlink(full, true);
	int rc;
	if (!symlinkBase.empty() || moved)
		rc = rmdir(full.c_str());
	else
		rc = unlinkat(dirfd, path, AT_REMOVEDIR);
	if (rc != 0)
		return posix_status();
	if (!full.empty())
		kanso::fs::forget_path(full);
	return B_OK;
}

extern "C" status_t
_kern_unlink(int fd, const char* path)
{
	if (path == nullptr)
		return B_BAD_VALUE;
	int dirfd = AT_FDCWD;
	std::string symlinkBase;
	status_t error = kanso::fs::base_dirfd(fd, path, &dirfd, &symlinkBase);
	if (error != B_OK)
		return error;
	std::string full = kanso::fs::joined_path(dirfd, path, symlinkBase);
	bool document = false;
	bool moved = false;
	error = kanso::fs::route_path(&full, false, &document, &moved);
	if (error != B_OK)
		return error;
	if (document)
		return kanso::fs::vfs_unlink(full, false);
	int rc;
	if (!symlinkBase.empty() || moved)
		rc = unlink(full.c_str());
	else
		rc = unlinkat(dirfd, path, 0);
	if (rc != 0)
		return posix_status();
	if (!full.empty())
		kanso::fs::forget_path(full);
	return B_OK;
}

extern "C" status_t
_kern_rename(int oldDir, const char* oldPath, int newDir, const char* newPath)
{
	if (oldPath == nullptr || newPath == nullptr)
		return B_BAD_VALUE;
	int oldFd = AT_FDCWD;
	int newFd = AT_FDCWD;
	std::string oldBase;
	std::string newBase;
	status_t error = kanso::fs::base_dirfd(oldDir, oldPath, &oldFd, &oldBase);
	if (error != B_OK)
		return error;
	error = kanso::fs::base_dirfd(newDir, newPath, &newFd, &newBase);
	if (error != B_OK)
		return error;

	std::string from = !oldBase.empty()
		? kanso::fs::normalize_path(oldBase + "/" + oldPath)
		: kanso::fs::absolute_from(oldFd, oldPath);
	std::string to = !newBase.empty()
		? kanso::fs::normalize_path(newBase + "/" + newPath)
		: kanso::fs::absolute_from(newFd, newPath);
	bool fromDocument = false;
	bool fromMoved = false;
	bool toDocument = false;
	bool toMoved = false;
	error = kanso::fs::route_path(&from, false, &fromDocument, &fromMoved);
	if (error != B_OK)
		return error;
	error = kanso::fs::route_path(&to, false, &toDocument, &toMoved);
	if (error != B_OK)
		return error;
	if (fromDocument || toDocument)
		return kanso::fs::vfs_rename(from, to);

	int rc;
	if (!oldBase.empty() || !newBase.empty() || fromMoved || toMoved)
		rc = rename(from.c_str(), to.c_str());
	else
		rc = renameat2(oldFd, oldPath, newFd, newPath, 0);
	if (rc != 0)
		return posix_status();
	if (!from.empty() && !to.empty()) {
		kanso::fs::note_rename(from, to);
		kanso::fs::retarget_descriptor_paths(from, to);
	}
	return B_OK;
}

extern "C" status_t
_kern_lock_node(int fd)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor || descriptor->linux_fd < 0)
		return B_FILE_ERROR;
	if (flock(descriptor->linux_fd, LOCK_EX) != 0)
		return posix_status();
	return B_OK;
}

extern "C" status_t
_kern_unlock_node(int fd)
{
	auto descriptor = kanso::fs::lookup(fd);
	if (!descriptor || descriptor->linux_fd < 0)
		return B_FILE_ERROR;
	if (flock(descriptor->linux_fd, LOCK_UN) != 0)
		return posix_status();
	return B_OK;
}

extern "C" status_t
_kern_entry_ref_to_path(dev_t device, ino_t inode, const char* leaf, char* userPath,
	size_t pathLength)
{
	std::string path;
	status_t error = kanso::fs::resolve_entry(device, inode, leaf, path);
	if (error != B_OK)
		return error;
	return kanso::fs::copy_name(path, userPath, pathLength);
}
