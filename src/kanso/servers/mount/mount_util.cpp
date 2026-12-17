#include "mount_util.h"

#include <blkid/blkid.h>

#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <climits>
#include <cstdlib>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <algorithm>

namespace {

std::string
ReadFile(const std::string& path)
{
	FILE* file = fopen(path.c_str(), "r");
	if (file == nullptr)
		return std::string();
	std::string out;
	char buf[4096];
	size_t n = 0;
	while ((n = fread(buf, 1, sizeof(buf), file)) > 0)
		out.append(buf, n);
	fclose(file);
	return out;
}

std::string
FirstLine(const std::string& text)
{
	size_t end = text.find('\n');
	std::string line = text.substr(0, end);
	if (!line.empty() && line.back() == '\r')
		line.pop_back();
	return line;
}

bool
Exists(const std::string& path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0;
}

// base is /sys/class/block/<name>, a link into the device tree. A
// partition's real directory sits inside its disk's directory.
std::string
DiskName(const std::string& base, const std::string& name, bool partition)
{
	if (!partition)
		return name;
	char real[PATH_MAX];
	if (realpath(base.c_str(), real) == nullptr)
		return std::string();
	std::string path(real);
	size_t slash = path.find_last_of('/');
	if (slash == std::string::npos || slash == 0)
		return std::string();
	std::string parent = path.substr(0, slash);
	size_t before = parent.find_last_of('/');
	return before == std::string::npos ? parent : parent.substr(before + 1);
}

bool
SkippedName(const std::string& name)
{
	static const char* prefixes[] = {
		"loop", "ram", "dm-", "zram", "nbd", "fd", nullptr
	};
	for (int i = 0; prefixes[i] != nullptr; i++) {
		size_t n = strlen(prefixes[i]);
		if (name.compare(0, n, prefixes[i]) == 0)
			return true;
	}
	return false;
}

bool
IsChildName(const std::string& parent, const std::string& name)
{
	if (name.size() <= parent.size())
		return false;
	if (name.compare(0, parent.size(), parent) != 0)
		return false;
	char next = name[parent.size()];
	if (next >= '0' && next <= '9')
		return true;
	return next == 'p' && name.size() > parent.size() + 1
		&& name[parent.size() + 1] >= '0' && name[parent.size() + 1] <= '9';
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

bool
FindBool(const BMessage& message, const char* name, bool fallback)
{
	bool value = fallback;
	if (message.FindBool(name, &value) != B_OK)
		return fallback;
	return value;
}

}  // namespace

MountSettings
DefaultMountSettings()
{
	return MountSettings();
}

MountSettings
EffectiveSettings(const MountSettings& in)
{
	MountSettings s = in;
	// Upstream picks BFS before "restore" and before "nothing". There is
	// no BFS volume, so that choice mounts nothing.
	if (s.autoMountAllBfs && !s.autoMountAll)
		s.suspended = true;
	s.autoMountAllBfs = false;
	if (s.initialMountAllBfs && !s.initialMountAll)
		s.initialMountRestore = false;
	s.initialMountAllBfs = false;
	return s;
}

void
UpdateSettings(MountSettings* settings, const BMessage& message, bool replaceMounted)
{
	settings->autoMountAll = FindBool(message, "autoMountAll", true);
	settings->autoMountAllBfs = FindBool(message, "autoMountAllBFS", false);
	settings->suspended = FindBool(message, "suspended", false);
	settings->initialMountAll = FindBool(message, "initialMountAll", false);
	settings->initialMountAllBfs = FindBool(message, "initialMountAllBFS", false);
	settings->initialMountRestore = FindBool(message, "initialMountRestore", true);
	settings->ejectWhenUnmounting = FindBool(message, "ejectWhenUnmounting",
		settings->ejectWhenUnmounting);
	if (!replaceMounted)
		return;
	settings->mounted.clear();
	const char* id = nullptr;
	for (int32 i = 0; message.FindString("mounted", i, &id) == B_OK; i++) {
		if (id != nullptr && id[0] != '\0')
			settings->mounted.push_back(id);
	}
}

void
WriteSettings(const MountSettings& settings, BMessage* message)
{
	MountSettings shown = EffectiveSettings(settings);
	message->MakeEmpty();
	message->AddBool("autoMountAll", shown.autoMountAll);
	message->AddBool("autoMountAllBFS", false);
	message->AddBool("suspended", shown.suspended);
	message->AddBool("initialMountAll", shown.initialMountAll);
	message->AddBool("initialMountAllBFS", false);
	message->AddBool("initialMountRestore", shown.initialMountRestore);
	message->AddBool("ejectWhenUnmounting", shown.ejectWhenUnmounting);
	for (const std::string& id : settings.mounted)
		message->AddString("mounted", id.c_str());
}

bool
LoadSettings(const std::string& path, MountSettings* settings)
{
	std::string bytes = ReadFile(path);
	if (bytes.empty())
		return false;
	BMessage message;
	if (message.Unflatten(bytes.data(), bytes.size()) != B_OK)
		return false;
	MountSettings loaded = DefaultMountSettings();
	UpdateSettings(&loaded, message, true);
	*settings = EffectiveSettings(loaded);
	return true;
}

bool
SaveSettings(const std::string& path, const MountSettings& settings)
{
	BMessage message('stng');
	WriteSettings(settings, &message);
	ssize_t size = message.FlattenedSize();
	if (size <= 0)
		return false;
	std::string bytes(static_cast<size_t>(size), '\0');
	if (message.Flatten(&bytes[0], size) != B_OK)
		return false;
	std::string tmp = path + ".tmp";
	FILE* file = fopen(tmp.c_str(), "w");
	if (file == nullptr)
		return false;
	size_t wrote = fwrite(bytes.data(), 1, bytes.size(), file);
	if (fchmod(fileno(file), 0600) != 0 || fclose(file) != 0 || wrote != bytes.size()) {
		unlink(tmp.c_str());
		return false;
	}
	if (rename(tmp.c_str(), path.c_str()) != 0) {
		unlink(tmp.c_str());
		return false;
	}
	return true;
}

bool
WantHotplug(const MountSettings& settings, bool safeMode)
{
	if (safeMode)
		return false;
	MountSettings s = EffectiveSettings(settings);
	return s.autoMountAll && !s.suspended;
}

bool
WantInitialAll(const MountSettings& settings, bool safeMode)
{
	if (safeMode)
		return false;
	return EffectiveSettings(settings).initialMountAll;
}

bool
WantInitialRestore(const MountSettings& settings, bool safeMode)
{
	if (safeMode)
		return false;
	MountSettings s = EffectiveSettings(settings);
	return s.initialMountRestore && !s.initialMountAll;
}

std::vector<std::string>
ListDir(const std::string& path)
{
	std::vector<std::string> names;
	int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return names;
	// Kernel linux_dirent64. Not glibc's struct dirent, and not Kanso's.
	struct Ent {
		uint64_t ino;
		int64_t off;
		unsigned short reclen;
		unsigned char type;
		char name[];
	};
	static_assert(offsetof(Ent, name) == 19, "linux_dirent64 name offset");
	alignas(8) char buf[8192];
	for (;;) {
		long n = syscall(SYS_getdents64, fd, buf, sizeof(buf));
		if (n <= 0)
			break;
		for (long at = 0; at < n;) {
			Ent* ent = reinterpret_cast<Ent*>(buf + at);
			if (ent->reclen == 0)
				break;
			if (ent->name[0] != '\0' && ent->name[0] != '.')
				names.emplace_back(ent->name);
			at += ent->reclen;
		}
	}
	close(fd);
	std::sort(names.begin(), names.end());
	return names;
}

std::vector<BlockPart>
ReadBlockSysfs(const std::string& sysClassBlock)
{
	std::vector<BlockPart> parts;
	std::vector<std::string> names = ListDir(sysClassBlock);

	for (const std::string& name : names) {
		if (SkippedName(name))
			continue;
		bool parent = false;
		for (const std::string& other : names) {
			std::string child = sysClassBlock + "/" + other + "/partition";
			if (IsChildName(name, other) && Exists(child)) {
				parent = true;
				break;
			}
		}
		if (parent)
			continue;

		std::string base = sysClassBlock + "/" + name;
		BlockPart part;
		part.name = name;
		part.devPath = "/dev/" + name;
		part.partition = Exists(base + "/partition");
		part.disk = DiskName(base, name, part.partition);
		std::string size = FirstLine(ReadFile(base + "/size"));
		if (!size.empty())
			part.sizeBytes = static_cast<int64_t>(strtoll(size.c_str(), nullptr, 10)) * 512;
		part.readOnly = FirstLine(ReadFile(base + "/ro")) == "1";
		part.removable = FirstLine(ReadFile(base + "/removable")) == "1";
		// device/ is the sysfs device link. Type 5 is a CD-ROM.
		std::string type = FirstLine(ReadFile(base + "/device/type"));
		part.optical = type == "5" || name.compare(0, 2, "sr") == 0;
		if (part.optical)
			part.readOnly = true;
		if (part.sizeBytes <= 0 && !part.optical)
			continue;
		parts.push_back(part);
	}
	return parts;
}

std::string
BootDisk(const std::string& sysDevBlock)
{
	struct stat root;
	if (stat("/", &root) != 0)
		return std::string();
	char link[128];
	snprintf(link, sizeof(link), "%s/%u:%u", sysDevBlock.c_str(),
		major(root.st_dev), minor(root.st_dev));
	char real[PATH_MAX];
	if (realpath(link, real) == nullptr)
		return std::string();
	std::string path(real);
	size_t slash = path.find_last_of('/');
	std::string name = slash == std::string::npos ? path : path.substr(slash + 1);
	return DiskName(link, name, Exists(path + "/partition"));
}

bool
ProbeFilesystem(const std::string& path, std::string* type, std::string* label,
	std::string* uuid)
{
	type->clear();
	label->clear();
	uuid->clear();
	blkid_probe probe = blkid_new_probe_from_filename(path.c_str());
	if (probe == nullptr)
		return false;
	blkid_probe_enable_partitions(probe, 0);
	blkid_probe_set_superblocks_flags(probe,
		BLKID_SUBLKS_TYPE | BLKID_SUBLKS_LABEL | BLKID_SUBLKS_UUID);
	int rc = blkid_do_safeprobe(probe);
	if (rc == 0) {
		const char* value = nullptr;
		if (blkid_probe_lookup_value(probe, "TYPE", &value, nullptr) == 0 && value != nullptr)
			*type = value;
		// blkid names the format; the kernel's NTFS driver is ntfs3.
		if (*type == "ntfs")
			*type = "ntfs3";
		value = nullptr;
		if (blkid_probe_lookup_value(probe, "LABEL", &value, nullptr) == 0 && value != nullptr)
			*label = value;
		value = nullptr;
		if (blkid_probe_lookup_value(probe, "UUID", &value, nullptr) == 0 && value != nullptr)
			*uuid = value;
	}
	blkid_free_probe(probe);
	return !type->empty();
}

bool
FilesystemAllowed(const std::string& type, const std::string& procFilesystems)
{
	if (type.empty())
		return false;
	static const char* denied[] = {
		"swap", "crypto_LUKS", "LVM2_member", "linux_raid_member", nullptr
	};
	for (int i = 0; denied[i] != nullptr; i++) {
		if (type == denied[i])
			return false;
	}
	size_t at = 0;
	while (at < procFilesystems.size()) {
		size_t end = procFilesystems.find('\n', at);
		if (end == std::string::npos)
			end = procFilesystems.size();
		std::string line = procFilesystems.substr(at, end - at);
		at = end + 1;
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.compare(0, 5, "nodev") == 0)
			continue;
		size_t start = 0;
		while (start < line.size() && (line[start] == ' ' || line[start] == '\t'))
			start++;
		if (line.compare(start, std::string::npos, type) == 0)
			return true;
	}
	return false;
}

bool
SwapListed(const std::string& devPath, const std::string& procSwaps)
{
	size_t at = 0;
	while (at < procSwaps.size()) {
		size_t end = procSwaps.find('\n', at);
		if (end == std::string::npos)
			end = procSwaps.size();
		std::string line = procSwaps.substr(at, end - at);
		at = end + 1;
		size_t stop = line.find_first_of(" \t");
		if (line.substr(0, stop) == devPath)
			return true;
	}
	return false;
}

bool
ShouldMount(const BlockPart& part, const std::string& procFilesystems,
	const std::string& procSwaps, const std::string& bootDevice, bool mounted,
	const std::string& bootDisk)
{
	if (mounted || part.devPath.empty() || part.devPath == bootDevice)
		return false;
	// The system disk holds the boot partition and the spare root. None
	// of its partitions is removable media.
	if (!bootDisk.empty() && part.disk == bootDisk)
		return false;
	if (part.sizeBytes <= 0)
		return false;
	if (SwapListed(part.devPath, procSwaps))
		return false;
	return FilesystemAllowed(part.fsType, procFilesystems);
}

bool
ParseUevent(const char* buf, size_t length, Uevent* out)
{
	*out = Uevent();
	if (buf == nullptr || length == 0)
		return false;
	// The first field is "action@devpath" on a kernel uevent. A captured
	// payload may also start with KEY=VALUE. A field with no '=' is ignored
	// below, so both shapes work.
	size_t at = 0;
	size_t first = strnlen(buf, length);
	if (first < length) {
		const void* atSign = memchr(buf, '@', first);
		const void* eq = memchr(buf, '=', first);
		if (atSign != nullptr && eq == nullptr)
			out->action.assign(buf, static_cast<const char*>(atSign) - buf);
	}
	while (at < length) {
		if (buf[at] == '\0') {
			at++;
			continue;
		}
		size_t n = strnlen(buf + at, length - at);
		std::string field(buf + at, n);
		at += n;
		if (at < length && buf[at] == '\0')
			at++;
		size_t eq = field.find('=');
		if (eq == std::string::npos)
			continue;
		std::string key = field.substr(0, eq);
		std::string value = field.substr(eq + 1);
		if (key == "ACTION")
			out->action = value;
		else if (key == "SUBSYSTEM")
			out->subsystem = value;
		else if (key == "DEVNAME")
			out->devname = value;
		else if (key == "DEVTYPE")
			out->devtype = value;
	}
	return !out->devname.empty();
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

static std::string
VolumeName(const std::string& label)
{
	if (label.empty())
		return "The volume";
	return label;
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
