#include "VolumeMount.h"

#include <sys/mount.h>
#include <sys/stat.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <pwd.h>
#include <unistd.h>

#include <algorithm>

namespace {

std::string
ReadText(const char* path)
{
	FILE* file = fopen(path, "r");
	if (file == nullptr)
		return std::string();
	std::string out;
	char buf[256];
	size_t n = 0;
	while ((n = fread(buf, 1, sizeof(buf), file)) > 0)
		out.append(buf, n);
	fclose(file);
	return out;
}

std::string
Sanitize(const std::string& in)
{
	std::string out;
	out.reserve(in.size());
	for (char c : in) {
		if (c == '/' || c == '\\')
			out.push_back('_');
		else
			out.push_back(c);
	}
	size_t begin = 0;
	while (begin < out.size() && (out[begin] == ' ' || out[begin] == '.'))
		begin++;
	size_t end = out.size();
	while (end > begin && (out[end - 1] == ' ' || out[end - 1] == '.'))
		end--;
	out = out.substr(begin, end - begin);
	if (out.empty() || out == "." || out == "..")
		return std::string();
	return out;
}

std::string
PointUnder(const std::string& parent, const std::string& leaf)
{
	if (parent.empty())
		return "/" + leaf;
	if (parent.back() == '/')
		return parent + leaf;
	return parent + "/" + leaf;
}

std::string
VolumeName(const std::string& label)
{
	if (label.empty())
		return "The volume";
	return label;
}

bool
AccountGid(uid_t uid, gid_t* gid)
{
	char buf[4096];
	struct passwd entry;
	struct passwd* found = nullptr;
	if (getpwuid_r(uid, &entry, buf, sizeof(buf), &found) != 0 || found == nullptr)
		return false;
	*gid = found->pw_gid;
	return true;
}

bool
MakeOwnedDir(const std::string& path, mode_t mode, uid_t uid, gid_t gid)
{
	if (mkdir(path.c_str(), mode) != 0 && errno != EEXIST)
		return false;
	struct stat st;
	if (lstat(path.c_str(), &st) != 0 || !S_ISDIR(st.st_mode))
		return false;
	if (chmod(path.c_str(), mode) != 0)
		return false;
	if (chown(path.c_str(), uid, gid) != 0)
		return false;
	return true;
}

}  // namespace

std::string
MountPointFor(const std::string& parent, const std::string& label,
	const std::string& devName, const std::vector<std::string>& taken)
{
	auto busy = [&taken](const std::string& point) {
		return std::find(taken.begin(), taken.end(), point) != taken.end();
	};
	std::string leaf = Sanitize(label);
	if (leaf.empty())
		leaf = Sanitize(devName);
	if (leaf.empty())
		leaf = "disk";
	std::string point = PointUnder(parent, leaf);
	if (!busy(point))
		return point;
	std::string dev = Sanitize(devName);
	if (dev.empty())
		dev = "disk";
	point = PointUnder(parent, leaf + "-" + dev);
	if (!busy(point))
		return point;
	for (int n = 2; n < 1000; n++) {
		std::string alt = point + "-" + std::to_string(n);
		if (!busy(alt))
			return alt;
	}
	return point + "-x";
}

std::string
MountDataFor(const std::string& fsType, uid_t uid, gid_t gid)
{
	std::string id = "uid=" + std::to_string(uid) + ",gid=" + std::to_string(gid);
	if (fsType == "vfat")
		return id + ",fmask=0077,dmask=0077,iocharset=utf8,shortname=mixed";
	if (fsType == "exfat")
		return id + ",fmask=0077,dmask=0077,iocharset=utf8";
	if (fsType == "ntfs3")
		return id + ",umask=077";
	return std::string();
}

unsigned long
MountFlagsFor(bool readOnly, const std::string& fsType)
{
	unsigned long flags = MS_NOSUID | MS_NODEV | MS_NOEXEC;
	if (readOnly || fsType == "iso9660" || fsType == "udf")
		flags |= MS_RDONLY;
	return flags;
}

bool
MountRetriesReadOnly(const std::string& fsType)
{
	return fsType == "ntfs3" || fsType == "exfat";
}

std::string
DirtyWindowsText(const std::string& label)
{
	return VolumeName(label)
		+ " was not shut down cleanly in Windows; it is read-only.";
}

std::string
RemovedEarlyText(const std::string& label)
{
	return VolumeName(label) + " was removed before it was ejected.";
}

bool
ReadUidFile(const std::string& path, uid_t* uid)
{
	std::string text = ReadText(path.c_str());
	size_t end = text.find_first_of("\r\n");
	if (end != std::string::npos)
		text.resize(end);
	if (text.empty())
		return false;
	for (char c : text) {
		if (c < '0' || c > '9')
			return false;
	}
	errno = 0;
	char* stop = nullptr;
	unsigned long value = strtoul(text.c_str(), &stop, 10);
	if (errno != 0 || stop == nullptr || *stop != '\0' || value == 0)
		return false;
	if (value > static_cast<unsigned long>(static_cast<uid_t>(-1)))
		return false;
	*uid = static_cast<uid_t>(value);
	return true;
}

bool
ReadActiveAccount(uid_t* uid, gid_t* gid)
{
	if (!ReadUidFile("/run/kanso/active-uid", uid))
		return false;
	if (!AccountGid(*uid, gid))
		*gid = *uid;
	return true;
}

bool
EnsureVolumeHome(uid_t uid, gid_t gid, std::string* home)
{
	if (mkdir("/run/kanso", 0755) != 0 && errno != EEXIST)
		return false;
	if (!MakeOwnedDir("/run/kanso/volumes", 0755, 0, 0))
		return false;
	*home = "/run/kanso/volumes/" + std::to_string(uid);
	return MakeOwnedDir(*home, 0700, uid, gid);
}

bool
IsVolumeLeaf(const std::string& path)
{
	static const char prefix[] = "/run/kanso/volumes/";
	const size_t prefixLen = sizeof(prefix) - 1;
	if (path.size() <= prefixLen)
		return false;
	if (path.compare(0, prefixLen, prefix) != 0)
		return false;
	size_t slash = path.find('/', prefixLen);
	if (slash == std::string::npos || slash == prefixLen)
		return false;
	if (slash + 1 >= path.size())
		return false;
	if (path.find('/', slash + 1) != std::string::npos)
		return false;
	return true;
}
