#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "JailCopy.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/openat2.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <vector>

namespace kanso {
namespace filepicker {

namespace {

// Haiku's dirent.h has the name elsewhere, and readdir() here is glibc's.
static_assert(offsetof(struct dirent, d_name) == 19, "not glibc's dirent.h");

const char kPrefix[] = "picked-";
const size_t kBlock = 1024 * 1024;
// Left free for the rest of the system.
const unsigned long long kReserve = 256ULL * 1024 * 1024;

bool
all_digits(const std::string& text)
{
	return !text.empty()
		&& text.find_first_not_of("0123456789") == std::string::npos;
}

bool
plain_id(const std::string& id)
{
	return !id.empty() && id.size() <= 64 && id[0] != '.'
		&& id.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
			"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == std::string::npos;
}

// Removes one of our folders. It holds files only; anything else the jailed
// program put there stays, and then so does the folder.
void
remove_folder(int tmpFd, const char* name)
{
	int fd = openat(tmpFd, name,
		O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return;
	DIR* dir = fdopendir(fd);
	if (dir == nullptr) {
		close(fd);
		return;
	}
	while (struct dirent* entry = readdir(dir)) {
		if (strcmp(entry->d_name, ".") != 0 && strcmp(entry->d_name, "..") != 0)
			unlinkat(dirfd(dir), entry->d_name, 0);
	}
	closedir(dir);
	unlinkat(tmpFd, name, AT_REMOVEDIR);
}

bool
write_all(int fd, const char* data, size_t size)
{
	while (size > 0) {
		ssize_t n = write(fd, data, size);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return false;
		data += n;
		size -= static_cast<size_t>(n);
	}
	return true;
}

// The jailed program may write to Downloads. A link there, or a folder
// swapped for one after the pick, must not lead to another file.
// O_NONBLOCK: a pipe must not hang the service before the type check.
int
open_without_links(const char* path)
{
	struct open_how how;
	memset(&how, 0, sizeof(how));
	how.flags = O_RDONLY | O_NONBLOCK | O_CLOEXEC;
	how.resolve = RESOLVE_NO_SYMLINKS;
	return static_cast<int>(syscall(SYS_openat2, AT_FDCWD, path, &how,
		sizeof(how)));
}

const char*
copy_bytes(int in, int out, const std::function<bool()>& cancelled)
{
	std::vector<char> block(kBlock);
	for (;;) {
		if (cancelled && cancelled())
			return "cancelled";
		ssize_t n = read(in, block.data(), block.size());
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0)
			return "read";
		if (n == 0)
			return nullptr;
		if (!write_all(out, block.data(), static_cast<size_t>(n)))
			return errno == ENOSPC || errno == EDQUOT ? "space" : "write";
	}
}

}  // namespace

bool
parse_jail_cgroup(const std::string& text, uid_t uid, Jail* jail)
{
	std::string line = text;
	if (!line.empty() && line.back() == '\n')
		line.pop_back();
	const std::string start = "0::/kanso/session-" + std::to_string(uid)
		+ "/jail-";
	if (line.compare(0, start.size(), start) != 0)
		return false;
	std::string rest = line.substr(start.size());
	size_t dash = rest.rfind('-');
	if (dash == std::string::npos)
		return false;
	std::string id = rest.substr(0, dash);
	std::string instance = rest.substr(dash + 1);
	if (!plain_id(id) || !all_digits(instance))
		return false;
	jail->id = id;
	jail->instance = instance;
	jail->uid = uid;
	return true;
}

bool
resolve_pick(const std::string& path, const std::string& shared,
	std::string* source)
{
	size_t slash = path.rfind('/');
	if (slash == std::string::npos || slash + 1 == path.size())
		return false;
	char* folder = realpath(path.substr(0, slash + 1).c_str(), nullptr);
	if (folder == nullptr)
		return false;
	std::string real = folder;
	free(folder);
	bool isShared = real == shared
		|| real.compare(0, shared.size() + 1, shared + "/") == 0;
	real += "/" + path.substr(slash + 1);
	struct stat st;
	if (lstat(real.c_str(), &st) != 0)
		return false;
	if (S_ISLNK(st.st_mode)) {
		if (isShared)
			return false;
		char* target = realpath(real.c_str(), nullptr);
		if (target == nullptr)
			return false;
		real = target;
		free(target);
	}
	*source = real;
	return true;
}

int
open_jail_tmp(const Jail& jail)
{
	std::string path = "/data/sandboxes/" + jail.id + "/users/"
		+ std::to_string(jail.uid) + "/tmp";
	return open(path.c_str(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
}

bool
copy_into_jail(int tmpFd, const Jail& jail, const std::string& source,
	const std::string& name, const std::function<bool()>& cancelled,
	std::string* jailPath, std::string* why)
{
	jailPath->clear();
	if (name.empty() || name == "." || name == ".."
		|| name.find('/') != std::string::npos) {
		*why = "name";
		return false;
	}
	int in = open_without_links(source.c_str());
	struct stat st;
	if (in < 0 || fstat(in, &st) != 0 || !S_ISREG(st.st_mode)) {
		if (in >= 0)
			close(in);
		*why = "read";
		return false;
	}
	struct statvfs space;
	if (fstatvfs(tmpFd, &space) != 0
		|| static_cast<unsigned long long>(space.f_bavail) * space.f_frsize
			< static_cast<unsigned long long>(st.st_size) + kReserve) {
		close(in);
		*why = "space";
		return false;
	}
	unsigned long long random = 0;
	if (getrandom(&random, sizeof(random), 0) != sizeof(random)) {
		close(in);
		*why = "write";
		return false;
	}
	char suffix[24];
	snprintf(suffix, sizeof(suffix), "-%016llx", random);
	const std::string folder = kPrefix + jail.instance + suffix;

	int dir = -1;
	int out = -1;
	bool made = mkdirat(tmpFd, folder.c_str(), 0700) == 0;
	if (made)
		dir = openat(tmpFd, folder.c_str(),
			O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
	if (dir >= 0)
		out = openat(dir, name.c_str(),
			O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	const char* failed = out < 0 ? "write" : copy_bytes(in, out, cancelled);
	if (failed == nullptr) {
		// Sites are told the file's date. The copy keeps it.
		struct timespec times[2] = {st.st_atim, st.st_mtim};
		futimens(out, times);
	}
	if (out >= 0 && close(out) != 0 && failed == nullptr)
		failed = "write";
	if (failed != nullptr && out >= 0)
		unlinkat(dir, name.c_str(), 0);
	if (dir >= 0)
		close(dir);
	close(in);
	if (failed != nullptr) {
		if (made)
			unlinkat(tmpFd, folder.c_str(), AT_REMOVEDIR);
		*why = failed;
		return false;
	}
	*jailPath = "/tmp/" + folder + "/" + name;
	return true;
}

void
discard_copy(int tmpFd, const std::string& jailPath)
{
	const size_t start = sizeof("/tmp/") - 1;
	size_t slash = jailPath.find('/', start);
	if (jailPath.compare(0, start, "/tmp/") == 0 && slash != std::string::npos)
		remove_folder(tmpFd, jailPath.substr(start, slash - start).c_str());
}

void
purge_ended_runs(int tmpFd,
	const std::function<bool(const std::string&)>& isRunning)
{
	int fd = openat(tmpFd, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	DIR* dir = fd >= 0 ? fdopendir(fd) : nullptr;
	if (dir == nullptr) {
		if (fd >= 0)
			close(fd);
		return;
	}
	std::vector<std::string> ended;
	while (struct dirent* entry = readdir(dir)) {
		std::string name = entry->d_name;
		if (name.compare(0, sizeof(kPrefix) - 1, kPrefix) != 0)
			continue;
		std::string rest = name.substr(sizeof(kPrefix) - 1);
		std::string instance = rest.substr(0, rest.find('-'));
		if (all_digits(instance) && !isRunning(instance))
			ended.push_back(name);
	}
	closedir(dir);
	for (const std::string& name : ended)
		remove_folder(tmpFd, name.c_str());
}

}  // namespace filepicker
}  // namespace kanso
