// Block-device scan and mount-server settings. No mount, no unmount.
// Mounted state stays in libkanso's mountinfo list. This file does not
// grow a disk-device roster.
#ifndef KANSO_MOUNT_UTIL_H
#define KANSO_MOUNT_UTIL_H

#include <Message.h>

#include <cstdint>
#include <string>
#include <sys/types.h>
#include <vector>

struct MountSettings {
	bool autoMountAll = true;
	bool autoMountAllBfs = false;
	bool suspended = false;
	bool initialMountAll = false;
	bool initialMountAllBfs = false;
	bool initialMountRestore = true;
	bool ejectWhenUnmounting = true;
	// UUID when blkid has one, otherwise the /dev path.
	std::vector<std::string> mounted;
};

struct BlockPart {
	std::string name;
	std::string devPath;
	std::string label;
	std::string fsType;
	std::string uuid;
	int64_t sizeBytes = 0;
	bool readOnly = false;
	bool removable = false;
	bool optical = false;
	bool partition = false;
	// The whole disk this node belongs to: the parent for a partition,
	// the node itself for a disk with no partition table.
	std::string disk;
};

MountSettings DefaultMountSettings();

// BFS flags cannot select a filesystem here. The copy the settings panel
// sees has those flags clear, and a BFS-only choice becomes "do nothing".
MountSettings EffectiveSettings(const MountSettings& in);

// replaceMounted is true for the settings file and false for a panel
// message, which does not carry the mounted list.
void UpdateSettings(MountSettings* settings, const BMessage& message,
	bool replaceMounted);
void WriteSettings(const MountSettings& settings, BMessage* message);
bool LoadSettings(const std::string& path, MountSettings* settings);
bool SaveSettings(const std::string& path, const MountSettings& settings);

bool WantHotplug(const MountSettings& settings, bool safeMode);
bool WantInitialAll(const MountSettings& settings, bool safeMode);
bool WantInitialRestore(const MountSettings& settings, bool safeMode);

// Directory names, not "." or "..". Uses getdents64 so Kanso's dirent.h,
// which is on the kit include path, cannot move d_name.
std::vector<std::string> ListDir(const std::string& path);

// sysClassBlock is a /sys/class/block tree (real or a test fixture).
// Parent disks that have partitions are omitted. loop, ram, dm-, zram,
// nbd and fd are omitted. The device node is /dev/<name>.
std::vector<BlockPart> ReadBlockSysfs(const std::string& sysClassBlock);

// The disk the running root filesystem is on ("sda"), from stat("/")
// and /sys/dev/block. Empty when it cannot be found.
std::string BootDisk(const std::string& sysDevBlock);

// libblkid on a file or a device node. Does not mount it. NTFS is
// reported as "ntfs3", the name of the kernel driver that mounts it.
bool ProbeFilesystem(const std::string& path, std::string* type,
	std::string* label, std::string* uuid);

// procFilesystems is the text of /proc/filesystems. nodev types and
// swap, LUKS and RAID members are rejected.
bool FilesystemAllowed(const std::string& type, const std::string& procFilesystems);

bool SwapListed(const std::string& devPath, const std::string& procSwaps);

// Already-mounted, any partition on the boot disk (bootDisk is "sda",
// bootDevice a /dev path), swap, and a type the kernel did not list are
// not mounted. readOnly is still eligible; the caller mounts it ro.
bool ShouldMount(const BlockPart& part, const std::string& procFilesystems,
	const std::string& procSwaps, const std::string& bootDevice, bool mounted,
	const std::string& bootDisk = std::string());

struct Uevent {
	std::string action;
	std::string subsystem;
	std::string devname;
	std::string devtype;
};

// buf is a NETLINK_KOBJECT_UEVENT payload: "action@path" then NUL-separated
// KEY=VALUE fields. Returns false when DEVNAME is missing.
bool ParseUevent(const char* buf, size_t length, Uevent* out);

// <parent>/<label>, or <parent>/<dev> when the label is empty. A name
// already in `taken` gets a -dev suffix, then -2, -3, ...
std::string MountPointFor(const std::string& parent, const std::string& label,
	const std::string& devName, const std::vector<std::string>& taken);

// mount(2) data. vfat, exfat, and ntfs3 are owned by uid/gid and are
// unreadable by any other account. Every other type returns empty: the
// 0700 directory above the mount is what keeps other accounts out.
std::string MountDataFor(const std::string& fsType, uid_t uid, gid_t gid);

// MS_NOSUID, MS_NODEV, and MS_NOEXEC. A read-only device, iso9660, and
// udf also get MS_RDONLY. Programs are not run from a stick.
unsigned long MountFlagsFor(bool readOnly, const std::string& fsType);

// ntfs3 and exfat can refuse a read-write mount when Windows left the
// volume dirty. The caller retries that mount once, read-only.
bool MountRetriesReadOnly(const std::string& fsType);

// The one sentence for that read-only retry. An empty label is "The volume".
std::string DirtyWindowsText(const std::string& label);

// The one sentence when the device is pulled before Eject.
std::string RemovedEarlyText(const std::string& label);

#endif
