#include "KansoTrash.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <cstddef>
#include <cstdint>

#include <sys/stat.h>
#include <sys/syscall.h>


namespace {

bool
HasPrefixDir(const char* path, const char* dir)
{
	if (path == NULL || dir == NULL || dir[0] == '\0')
		return false;
	size_t length = strlen(dir);
	if (strncmp(path, dir, length) != 0)
		return false;
	return path[length] == '\0' || path[length] == '/';
}


bool
EndsWith(const char* path, const char* suffix)
{
	size_t pathLength = strlen(path);
	size_t suffixLength = strlen(suffix);
	if (suffixLength > pathLength)
		return false;
	return memcmp(path + pathLength - suffixLength, suffix, suffixLength) == 0;
}


std::string
Join(const std::string& root, const char* leaf)
{
	if (!root.empty() && root.back() == '/')
		return root + leaf;
	return root + "/" + leaf;
}


KansoTrashLayout
FromRoot(const std::string& root)
{
	KansoTrashLayout layout;
	layout.root = root;
	layout.files = Join(root, "files");
	layout.info = Join(root, "info");
	return layout;
}


bool
MountTrashSuffix(const char* path, uid_t uid, const char* middle)
{
	char suffix[80];
	snprintf(suffix, sizeof(suffix), "%s%u/files", middle,
		static_cast<unsigned>(uid));
	if (EndsWith(path, suffix))
		return true;
	// Also the directory itself is matched by EndsWith. A file inside it
	// has the suffix followed by '/' which EndsWith does not see. Callers
	// that need "inside" use a contains check.
	return false;
}

} // namespace


KansoTrashLayout
KansoHomeTrash(const char* home, const char* xdgDataHome)
{
	std::string root;
	if (xdgDataHome != NULL && xdgDataHome[0] != '\0')
		root = Join(xdgDataHome, "Trash");
	else if (home != NULL && home[0] != '\0')
		root = Join(std::string(home) + "/.local/share", "Trash");
	else
		root = "/tmp/kanso-trash";
	return FromRoot(root);
}


KansoTrashLayout
KansoMountTrash(const char* mountPoint, uid_t uid, bool stickyTrashDir)
{
	std::string top = mountPoint != NULL ? mountPoint : "/";
	if (top.size() > 1 && top.back() == '/')
		top.pop_back();
	char leaf[64];
	if (stickyTrashDir) {
		snprintf(leaf, sizeof(leaf), ".Trash/%u", static_cast<unsigned>(uid));
	} else {
		snprintf(leaf, sizeof(leaf), ".Trash-%u", static_cast<unsigned>(uid));
	}
	return FromRoot(Join(top, leaf));
}


KansoTrashLayout
KansoSelectTrash(const char* home, const char* xdgDataHome,
	bool sameFilesystemAsHome, const char* mountPoint, uid_t uid,
	bool stickyTrashDir)
{
	if (sameFilesystemAsHome || mountPoint == NULL || mountPoint[0] == '\0')
		return KansoHomeTrash(home, xdgDataHome);
	return KansoMountTrash(mountPoint, uid, stickyTrashDir);
}


std::string
KansoTrashEncodePath(const char* absolutePath)
{
	static const char kHex[] = "0123456789ABCDEF";
	std::string out;
	if (absolutePath == NULL)
		return out;
	for (const unsigned char* p
			= reinterpret_cast<const unsigned char*>(absolutePath);
		*p != '\0'; ++p) {
		unsigned char c = *p;
		bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '-' || c == '_' || c == '.'
			|| c == '~' || c == '/';
		if (plain) {
			out.push_back(static_cast<char>(c));
		} else {
			out.push_back('%');
			out.push_back(kHex[c >> 4]);
			out.push_back(kHex[c & 0xf]);
		}
	}
	return out;
}


std::string
KansoTrashInfoBody(const char* absolutePath, const char* deletionDate)
{
	std::string body = "[Trash Info]\nPath=";
	body += KansoTrashEncodePath(absolutePath);
	body += "\nDeletionDate=";
	body += deletionDate != NULL ? deletionDate : "";
	body += "\n";
	return body;
}


bool
KansoIsTrashFilesDirectory(const char* path, const char* home,
	const char* xdgDataHome, uid_t uid)
{
	if (path == NULL || path[0] == '\0')
		return false;
	std::string files = KansoHomeTrash(home, xdgDataHome).files;
	if (path == files)
		return true;
	char sticky[64];
	char plain[64];
	snprintf(sticky, sizeof(sticky), "/.Trash/%u/files",
		static_cast<unsigned>(uid));
	snprintf(plain, sizeof(plain), "/.Trash-%u/files",
		static_cast<unsigned>(uid));
	return EndsWith(path, sticky) || EndsWith(path, plain);
}


bool
KansoPathIsInsideTrash(const char* path, const char* home,
	const char* xdgDataHome, uid_t uid)
{
	if (path == NULL)
		return false;
	if (KansoIsTrashFilesDirectory(path, home, xdgDataHome, uid))
		return true;
	std::string files = KansoHomeTrash(home, xdgDataHome).files;
	if (HasPrefixDir(path, files.c_str()))
		return true;
	char sticky[80];
	char plain[80];
	snprintf(sticky, sizeof(sticky), "/.Trash/%u/files/",
		static_cast<unsigned>(uid));
	snprintf(plain, sizeof(plain), "/.Trash-%u/files/",
		static_cast<unsigned>(uid));
	return strstr(path, sticky) != NULL || strstr(path, plain) != NULL;
}


namespace {

int
MakeDir(const std::string& path)
{
	if (path.empty())
		return -EINVAL;
	if (mkdir(path.c_str(), 0700) == 0 || errno == EEXIST)
		return 0;
	return -errno;
}


std::string
UnescapeMount(const char* text)
{
	std::string out;
	for (const char* p = text; *p != '\0'; ++p) {
		if (p[0] == '\\' && p[1] >= '0' && p[1] <= '7'
			&& p[2] >= '0' && p[2] <= '7' && p[3] >= '0' && p[3] <= '7') {
			int value = (p[1] - '0') * 64 + (p[2] - '0') * 8 + (p[3] - '0');
			out.push_back(static_cast<char>(value));
			p += 3;
		} else {
			out.push_back(*p);
		}
	}
	return out;
}


std::string
LongestMountPoint(const char* path)
{
	std::string best = "/";
	FILE* file = fopen("/proc/self/mountinfo", "r");
	if (file == NULL)
		return best;
	char line[4096];
	while (fgets(line, sizeof(line), file) != NULL) {
		int field = 0;
		char* start = line;
		char* mount = NULL;
		for (char* cursor = line; ; ++cursor) {
			if (*cursor == ' ' || *cursor == '\0' || *cursor == '\n') {
				char saved = *cursor;
				if (field == 4) {
					*cursor = '\0';
					mount = start;
					break;
				}
				field++;
				if (saved == '\0' || saved == '\n')
					break;
				start = cursor + 1;
			}
		}
		if (mount == NULL)
			continue;
		std::string decoded = UnescapeMount(mount);
		if (HasPrefixDir(path, decoded.c_str()) && decoded.size() >= best.size())
			best = decoded;
	}
	fclose(file);
	return best;
}


bool
DirectoryExists(const std::string& path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISDIR(st.st_mode);
}

} // namespace


int
KansoEnsureTrashDirs(const KansoTrashLayout& layout)
{
	int result = MakeDir(layout.root);
	if (result != 0)
		return result;
	result = MakeDir(layout.files);
	if (result != 0)
		return result;
	return MakeDir(layout.info);
}


int
KansoWriteTrashInfo(const KansoTrashLayout& layout, const char* trashedLeaf,
	const char* originalPath)
{
	if (trashedLeaf == NULL || trashedLeaf[0] == '\0' || originalPath == NULL)
		return -EINVAL;
	int result = KansoEnsureTrashDirs(layout);
	if (result != 0)
		return result;

	time_t now = time(NULL);
	struct tm local;
	localtime_r(&now, &local);
	char date[32];
	if (strftime(date, sizeof(date), "%Y-%m-%dT%H:%M:%S", &local) == 0)
		return -EINVAL;

	std::string infoPath = layout.info + "/" + trashedLeaf + ".trashinfo";
	std::string body = KansoTrashInfoBody(originalPath, date);
	int fd = open(infoPath.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0600);
	if (fd < 0)
		return -errno;
	const char* data = body.data();
	size_t left = body.size();
	while (left > 0) {
		ssize_t wrote = write(fd, data, left);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			int error = errno;
			close(fd);
			return -error;
		}
		data += wrote;
		left -= static_cast<size_t>(wrote);
	}
	if (close(fd) != 0)
		return -errno;
	return 0;
}


KansoTrashLayout
KansoTrashForPath(const char* path)
{
	const char* home = getenv("HOME");
	const char* xdg = getenv("XDG_DATA_HOME");
	uid_t uid = getuid();
	bool same = false;
	struct stat fileStat;
	struct stat homeStat;
	if (path != NULL && stat(path, &fileStat) == 0 && home != NULL
		&& stat(home, &homeStat) == 0) {
		same = fileStat.st_dev == homeStat.st_dev;
	}
	if (same || path == NULL || path[0] == '\0')
		return KansoHomeTrash(home, xdg);

	std::string mount = LongestMountPoint(path);
	struct stat trashStat;
	std::string stickyDir = mount == "/" ? "/.Trash" : mount + "/.Trash";
	bool sticky = stat(stickyDir.c_str(), &trashStat) == 0
		&& S_ISDIR(trashStat.st_mode) && (trashStat.st_mode & S_ISVTX) != 0;
	return KansoSelectTrash(home, xdg, false, mount.c_str(), uid, sticky);
}


void
KansoListTrashFilesDirs(std::vector<std::string>* dirs)
{
	if (dirs == NULL)
		return;
	const char* home = getenv("HOME");
	const char* xdg = getenv("XDG_DATA_HOME");
	uid_t uid = getuid();
	KansoTrashLayout homeTrash = KansoHomeTrash(home, xdg);
	KansoEnsureTrashDirs(homeTrash);
	dirs->push_back(homeTrash.files);

	FILE* file = fopen("/proc/self/mountinfo", "r");
	if (file == NULL)
		return;
	char line[4096];
	while (fgets(line, sizeof(line), file) != NULL) {
		int field = 0;
		char* start = line;
		char* mount = NULL;
		for (char* cursor = line; ; ++cursor) {
			if (*cursor == ' ' || *cursor == '\0' || *cursor == '\n') {
				char saved = *cursor;
				if (field == 4) {
					*cursor = '\0';
					mount = start;
					break;
				}
				field++;
				if (saved == '\0' || saved == '\n')
					break;
				start = cursor + 1;
			}
		}
		if (mount == NULL)
			continue;
		std::string decoded = UnescapeMount(mount);
		if (decoded.empty())
			continue;
		KansoTrashLayout sticky = KansoMountTrash(decoded.c_str(), uid, true);
		KansoTrashLayout plain = KansoMountTrash(decoded.c_str(), uid, false);
		if (DirectoryExists(sticky.files) && sticky.files != homeTrash.files)
			dirs->push_back(sticky.files);
		if (DirectoryExists(plain.files) && plain.files != homeTrash.files)
			dirs->push_back(plain.files);
	}
	fclose(file);
}


namespace {

// glibc readdir writes a glibc dirent. This file is compiled against
// Kanso's dirent, and d_name there starts 15 bytes later, so the name
// comes back as the tail of the real one. Read the Linux record instead.
struct LinuxDirent64 {
	uint64_t ino;
	int64_t off;
	unsigned short reclen;
	unsigned char type;
	char name[];
};

static_assert(offsetof(LinuxDirent64, name) == 19, "linux_dirent64 name");

std::vector<std::string>
DirectoryNames(const std::string& path)
{
	std::vector<std::string> names;
	int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return names;
	alignas(LinuxDirent64) char buf[8192];
	for (;;) {
		long count = syscall(SYS_getdents64, fd, buf, sizeof(buf));
		if (count <= 0)
			break;
		for (long pos = 0; pos < count;) {
			auto* entry = reinterpret_cast<LinuxDirent64*>(buf + pos);
			if (entry->reclen == 0)
				break;
			if (entry->name[0] != '\0')
				names.emplace_back(entry->name);
			pos += entry->reclen;
		}
	}
	close(fd);
	return names;
}

} // namespace


void
KansoPruneTrashInfo(const std::string& filesDir)
{
	size_t slash = filesDir.find_last_of('/');
	if (slash == std::string::npos || slash == 0)
		return;
	std::string infoDir = filesDir.substr(0, slash) + "/info";
	static const char kSuffix[] = ".trashinfo";
	const size_t suffixLength = sizeof(kSuffix) - 1;
	std::vector<std::string> stale;
	for (const std::string& name : DirectoryNames(infoDir)) {
		if (name.size() <= suffixLength
			|| name.compare(name.size() - suffixLength, suffixLength,
				kSuffix) != 0)
			continue;
		std::string trashed = filesDir + "/"
			+ name.substr(0, name.size() - suffixLength);
		struct stat st;
		if (lstat(trashed.c_str(), &st) != 0 && errno == ENOENT)
			stale.push_back(infoDir + "/" + name);
	}
	for (const std::string& path : stale)
		unlink(path.c_str());
}
