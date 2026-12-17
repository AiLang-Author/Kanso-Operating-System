#include "fs/path_cache.h"

#include "fs/compat_types.h"
#include "fs/posix_status.h"
#include "fs/vfs_session.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/syscall.h>

#include <list>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace kanso {
namespace fs {

namespace {

struct Key {
	dev_t dev;
	ino_t ino;
	bool operator<(const Key& other) const
	{
		if (dev < other.dev)
			return true;
		if (dev > other.dev)
			return false;
		return ino < other.ino;
	}
};

std::mutex gLock;
std::map<Key, std::string> gPaths;
std::list<Key> gLru;
std::map<Key, std::list<Key>::iterator> gLruPos;

void
touch_locked(const Key& key)
{
	auto pos = gLruPos.find(key);
	if (pos != gLruPos.end())
		gLru.erase(pos->second);
	gLru.push_front(key);
	gLruPos[key] = gLru.begin();
}

void
erase_locked(const Key& key)
{
	gPaths.erase(key);
	auto pos = gLruPos.find(key);
	if (pos != gLruPos.end()) {
		gLru.erase(pos->second);
		gLruPos.erase(pos);
	}
}

void
insert_locked(const Key& key, const std::string& path)
{
	if (gPaths.find(key) == gPaths.end()) {
		while (gPaths.size() >= kPathCacheLimit && !gLru.empty()) {
			Key old = gLru.back();
			erase_locked(old);
		}
	}
	gPaths[key] = path;
	touch_locked(key);
}

struct RawDir {
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	const char* name;
};

bool
parse_dirent(const char* p, const char* end, RawDir* out)
{
	if (p + 19 > end)
		return false;
	uint64_t ino;
	int64_t off;
	uint16_t reclen;
	memcpy(&ino, p, 8);
	memcpy(&off, p + 8, 8);
	memcpy(&reclen, p + 16, 2);
	if (reclen < 19 || p + reclen > end)
		return false;
	out->ino = ino;
	out->off = off;
	out->reclen = reclen;
	out->name = p + 19;
	return true;
}

// Scan parent for an entry whose lstat identity is (dev, ino).
bool
scan_parent(const std::string& parent, dev_t dev, ino_t ino, std::string& out)
{
	int fd = open(parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return false;

	std::vector<char> buf(8192);
	for (;;) {
		long n = syscall(SYS_getdents64, fd, buf.data(), buf.size());
		if (n < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return false;
		}
		if (n == 0)
			break;
		const char* p = buf.data();
		const char* end = p + n;
		while (p < end) {
			RawDir ent;
			if (!parse_dirent(p, end, &ent))
				break;
			p += ent.reclen;
			if (ent.name[0] == '\0')
				continue;
			struct stat st;
			if (fstatat(fd, ent.name, &st, AT_SYMLINK_NOFOLLOW) != 0)
				continue;
			if (st.st_dev == dev && st.st_ino == ino) {
				if (parent == "/")
					out = std::string("/") + ent.name;
				else
					out = parent + "/" + ent.name;
				close(fd);
				return true;
			}
		}
	}
	close(fd);
	return false;
}

}  // namespace

std::string
parent_path(const std::string& path)
{
	if (path.empty() || path == "/")
		return "/";
	std::string::size_type pos = path.find_last_of('/');
	if (pos == std::string::npos)
		return ".";
	if (pos == 0)
		return "/";
	return path.substr(0, pos);
}

std::string
normalize_path(const std::string& path)
{
	std::string out;
	if (path.empty() || path[0] != '/') {
		char cwd[PATH_MAX];
		if (getcwd(cwd, sizeof(cwd)) == nullptr)
			out = ".";
		else
			out = cwd;
	}

	const char* begin = path.c_str();
	const char* end = begin + path.size();
	for (const char* ptr = begin; ptr < end;) {
		const char* slash = static_cast<const char*>(memchr(ptr, '/', end - ptr));
		const char* next = slash ? slash : end;
		size_t len = static_cast<size_t>(next - ptr);
		if (len == 2 && ptr[0] == '.' && ptr[1] == '.') {
			std::string::size_type pos = out.find_last_of('/');
			if (pos == std::string::npos)
				out.clear();
			else if (pos == 0)
				out.resize(1);
			else
				out.resize(pos);
		} else if (len == 0 || (len == 1 && ptr[0] == '.')) {
			// skip
		} else {
			if (out.empty() || out.back() != '/')
				out += '/';
			if (!(out == "/" && len == 0))
				out.append(ptr, len);
		}
		if (!slash)
			break;
		ptr = slash + 1;
	}
	if (out.empty())
		out = "/";
	return out;
}

std::string
fd_path(int fd)
{
	if (fd == AT_FDCWD || fd < 0) {
		char cwd[PATH_MAX];
		if (getcwd(cwd, sizeof(cwd)) == nullptr)
			return std::string();
		return cwd;
	}
	char link[64];
	snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
	char buf[PATH_MAX];
	ssize_t n = readlink(link, buf, sizeof(buf) - 1);
	if (n < 0)
		return std::string();
	buf[n] = '\0';
	return buf;
}

status_t
remember_node(dev_t dev, ino_t ino, const std::string& path)
{
	if (path.empty())
		return B_BAD_VALUE;
	std::lock_guard<std::mutex> guard(gLock);
	insert_locked(Key{dev, ino}, path);
	return B_OK;
}

status_t
remember_path(const std::string& path)
{
	if (path.empty())
		return B_BAD_VALUE;
	std::string normal = normalize_path(path);
	struct stat st;
	if (lstat(normal.c_str(), &st) != 0)
		return posix_status();
	status_t error = remember_node(st.st_dev, st.st_ino, normal);
	if (error != B_OK)
		return error;
	if (normal != "/") {
		std::string parent = parent_path(normal);
		struct stat pst;
		if (lstat(parent.c_str(), &pst) == 0)
			remember_node(pst.st_dev, pst.st_ino, parent);
	}
	return B_OK;
}

status_t
resolve_node(dev_t dev, ino_t ino, std::string& path)
{
	std::string cached;
	{
		std::lock_guard<std::mutex> guard(gLock);
		auto it = gPaths.find(Key{dev, ino});
		if (it == gPaths.end())
			return B_ENTRY_NOT_FOUND;
		cached = it->second;
		touch_locked(Key{dev, ino});
	}

	// A document node has no host inode. lstat would drop the cache entry.
	if (dev == vfs_node_dev()) {
		path = cached;
		return B_OK;
	}

	struct stat st;
	if (lstat(cached.c_str(), &st) == 0 && st.st_dev == dev && st.st_ino == ino) {
		path = cached;
		return B_OK;
	}

	std::string found;
	if (!scan_parent(parent_path(cached), dev, ino, found)
		|| lstat(found.c_str(), &st) != 0
		|| st.st_dev != dev || st.st_ino != ino) {
		std::lock_guard<std::mutex> guard(gLock);
		auto it = gPaths.find(Key{dev, ino});
		if (it != gPaths.end() && it->second == cached)
			erase_locked(Key{dev, ino});
		return B_ENTRY_NOT_FOUND;
	}

	remember_node(dev, ino, found);
	path = found;
	return B_OK;
}

bool
ref_directory_path(dev_t dev, ino_t dir, std::string& path)
{
	return resolve_node(dev, dir, path) == B_OK;
}

void
learn_ref_directory(dev_t dev, ino_t dir, const char* path)
{
	if (path == nullptr || path[0] != '/')
		return;
	std::string normal = normalize_path(path);
	struct stat st;
	// A document folder's ref names the FileTree id. lstat would answer
	// with the FUSE mount's inode, which never matches it.
	status_t found = vfs_document_path(normal)
		? vfs_stat_path(normal, &st)
		: (lstat(normal.c_str(), &st) == 0 ? B_OK : B_ENTRY_NOT_FOUND);
	if (found != B_OK || !S_ISDIR(st.st_mode)
		|| st.st_dev != dev || st.st_ino != dir) {
		return;
	}
	remember_node(dev, dir, normal);
}

status_t
resolve_entry(dev_t dev, ino_t directory, const char* leaf, std::string& path)
{
	if (leaf && leaf[0] == '/') {
		path = normalize_path(leaf);
		return B_OK;
	}

	std::string dir;
	status_t error = resolve_node(dev, directory, dir);
	if (error != B_OK)
		return error;

	if (leaf == nullptr || leaf[0] == '\0' || strcmp(leaf, ".") == 0) {
		path = dir;
		return B_OK;
	}

	if (dir == "/")
		path = std::string("/") + leaf;
	else
		path = dir + "/" + leaf;
	return B_OK;
}

void
note_rename(const std::string& from, const std::string& to)
{
	if (from.empty() || to.empty() || from == "/")
		return;
	std::string fromN = normalize_path(from);
	std::string toN = normalize_path(to);
	{
		std::lock_guard<std::mutex> guard(gLock);
		std::vector<std::pair<Key, std::string>> updates;
		for (const auto& item : gPaths) {
			const std::string& cached = item.second;
			if (cached == fromN) {
				updates.emplace_back(item.first, toN);
			} else if (cached.size() > fromN.size()
				&& cached.compare(0, fromN.size(), fromN) == 0
				&& cached[fromN.size()] == '/') {
				updates.emplace_back(item.first, toN + cached.substr(fromN.size()));
			}
		}
		for (const auto& update : updates)
			gPaths[update.first] = update.second;
	}
	remember_path(toN);
}

void
forget_path(const std::string& path)
{
	std::string normal = normalize_path(path);
	struct stat st;
	bool live = lstat(normal.c_str(), &st) == 0;
	std::lock_guard<std::mutex> guard(gLock);
	if (live) {
		auto it = gPaths.find(Key{st.st_dev, st.st_ino});
		if (it != gPaths.end() && it->second == normal)
			erase_locked(Key{st.st_dev, st.st_ino});
		return;
	}
	for (auto it = gPaths.begin(); it != gPaths.end();) {
		if (it->second == normal) {
			Key key = it->first;
			++it;
			erase_locked(key);
		} else {
			++it;
		}
	}
}

bool
cached_node_for_path(const std::string& path, dev_t dev, ino_t* ino)
{
	if (ino == nullptr)
		return false;
	std::string normal = normalize_path(path);
	std::lock_guard<std::mutex> guard(gLock);
	for (const auto& item : gPaths) {
		if (item.first.dev == dev && item.second == normal) {
			*ino = item.first.ino;
			return true;
		}
	}
	return false;
}

}  // namespace fs
}  // namespace kanso
