// Where a removable volume is mounted, and the options the kernel is given.
// The mount and the unmount stay with the caller.
#ifndef KANSO_VOLUME_MOUNT_H
#define KANSO_VOLUME_MOUNT_H

#include <string>
#include <sys/types.h>
#include <vector>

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

// A decimal uid in a file. An empty file, uid 0, and a non-number are
// rejected. A trailing newline is ignored.
bool ReadUidFile(const std::string& path, uid_t* uid);

// The account on the glass, from /run/kanso/active-uid. uid 0 is not a
// signed-in user. When the account has no passwd row, the gid is the uid.
bool ReadActiveAccount(uid_t* uid, gid_t* gid);

// /run/kanso/volumes is root:root 0755. The account directory under it
// is 0700, so another account cannot walk into this user's sticks.
bool EnsureVolumeHome(uid_t uid, gid_t gid, std::string* home);

// /run/kanso/volumes/<uid>/<leaf>, with neither side empty. The account
// directory itself is not a leaf, and neither is /run/kanso/volumes-not.
bool IsVolumeLeaf(const std::string& path);

#endif
