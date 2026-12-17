// Host tests. They read files and a fake sysfs tree. They do not mount,
// unmount, or open a block device.
#include "mount_util.h"

#include "fs/desktop_volume.h"

#include <gtest/gtest.h>

#include <cstdio>
#include <cstdlib>
#include <sys/mount.h>
#include <sys/stat.h>
#include <unistd.h>

#include <string>

namespace {

std::string
MakeTempDir()
{
	char path[] = "/tmp/mount-scan-XXXXXX";
	if (mkdtemp(path) == nullptr)
		return std::string();
	return path;
}

bool
WriteFile(const std::string& path, const std::string& text)
{
	FILE* file = fopen(path.c_str(), "w");
	if (file == nullptr)
		return false;
	size_t wrote = fwrite(text.data(), 1, text.size(), file);
	return fclose(file) == 0 && wrote == text.size();
}

bool
Mkdir(const std::string& path)
{
	return mkdir(path.c_str(), 0755) == 0;
}

void
RemoveTree(const std::string& path)
{
	std::vector<std::string> names = ListDir(path);
	if (names.empty()) {
		if (unlink(path.c_str()) != 0)
			rmdir(path.c_str());
		return;
	}
	for (const std::string& name : names)
		RemoveTree(path + "/" + name);
	rmdir(path.c_str());
}

const BlockPart*
FindPart(const std::vector<BlockPart>& parts, const std::string& name)
{
	for (const BlockPart& part : parts) {
		if (part.name == name)
			return &part;
	}
	return nullptr;
}

}  // namespace

TEST(MOUNT, SettingsRoundTrip)
{
	MountSettings settings = DefaultMountSettings();
	settings.ejectWhenUnmounting = false;
	settings.mounted.push_back("abc-uuid");
	settings.mounted.push_back("/dev/sdb1");

	std::string dir = MakeTempDir();
	ASSERT_FALSE(dir.empty());
	std::string path = dir + "/mount_server";
	ASSERT_TRUE(SaveSettings(path, settings));

	struct stat st;
	ASSERT_EQ(stat(path.c_str(), &st), 0);
	EXPECT_EQ(st.st_mode & 0777, 0600u);

	MountSettings loaded;
	ASSERT_TRUE(LoadSettings(path, &loaded));
	EXPECT_TRUE(loaded.autoMountAll);
	EXPECT_FALSE(loaded.autoMountAllBfs);
	EXPECT_FALSE(loaded.suspended);
	EXPECT_FALSE(loaded.initialMountAll);
	EXPECT_FALSE(loaded.initialMountAllBfs);
	EXPECT_TRUE(loaded.initialMountRestore);
	EXPECT_FALSE(loaded.ejectWhenUnmounting);
	ASSERT_EQ(loaded.mounted.size(), 2u);
	EXPECT_EQ(loaded.mounted[0], "abc-uuid");
	EXPECT_EQ(loaded.mounted[1], "/dev/sdb1");

	BMessage message;
	WriteSettings(loaded, &message);
	bool bfs = true;
	ASSERT_EQ(message.FindBool("autoMountAllBFS", &bfs), B_OK);
	EXPECT_FALSE(bfs);
	bfs = true;
	ASSERT_EQ(message.FindBool("initialMountAllBFS", &bfs), B_OK);
	EXPECT_FALSE(bfs);

	RemoveTree(dir);
}

TEST(MOUNT, BfsOnlyBecomesDoNothing)
{
	MountSettings settings = DefaultMountSettings();
	settings.autoMountAll = false;
	settings.autoMountAllBfs = true;
	settings.suspended = false;
	MountSettings effective = EffectiveSettings(settings);
	EXPECT_FALSE(effective.autoMountAll);
	EXPECT_FALSE(effective.autoMountAllBfs);
	EXPECT_TRUE(effective.suspended);
	EXPECT_FALSE(WantHotplug(settings, false));

	settings = DefaultMountSettings();
	settings.initialMountAll = false;
	settings.initialMountAllBfs = true;
	settings.initialMountRestore = true;
	effective = EffectiveSettings(settings);
	EXPECT_FALSE(effective.initialMountAllBfs);
	EXPECT_FALSE(effective.initialMountRestore);
	EXPECT_FALSE(WantInitialRestore(settings, false));
	EXPECT_FALSE(WantInitialAll(settings, false));

	MountSettings safe = DefaultMountSettings();
	EXPECT_FALSE(WantHotplug(safe, true));
	EXPECT_FALSE(WantInitialAll(safe, true));
	EXPECT_FALSE(WantInitialRestore(safe, true));

	BMessage empty;
	MountSettings updated = DefaultMountSettings();
	updated.autoMountAll = false;
	updated.initialMountRestore = false;
	UpdateSettings(&updated, empty, false);
	EXPECT_TRUE(updated.autoMountAll);
	EXPECT_FALSE(updated.initialMountAll);
	EXPECT_TRUE(updated.initialMountRestore);
}

TEST(MOUNT, BlockSysfsSkipsParentsAndLoop)
{
	std::string root = MakeTempDir();
	ASSERT_FALSE(root.empty());
	std::string block = root + "/block";
	ASSERT_TRUE(Mkdir(block));

	ASSERT_TRUE(Mkdir(block + "/sda"));
	ASSERT_TRUE(WriteFile(block + "/sda/size", "100\n"));
	ASSERT_TRUE(WriteFile(block + "/sda/ro", "0\n"));
	ASSERT_TRUE(WriteFile(block + "/sda/removable", "0\n"));

	ASSERT_TRUE(Mkdir(block + "/sda1"));
	ASSERT_TRUE(WriteFile(block + "/sda1/partition", "1\n"));
	ASSERT_TRUE(WriteFile(block + "/sda1/size", "40\n"));
	ASSERT_TRUE(WriteFile(block + "/sda1/ro", "0\n"));
	ASSERT_TRUE(WriteFile(block + "/sda1/removable", "1\n"));

	ASSERT_TRUE(Mkdir(block + "/sdb"));
	ASSERT_TRUE(WriteFile(block + "/sdb/size", "8\n"));
	ASSERT_TRUE(WriteFile(block + "/sdb/ro", "1\n"));
	ASSERT_TRUE(WriteFile(block + "/sdb/removable", "0\n"));

	ASSERT_TRUE(Mkdir(block + "/loop0"));
	ASSERT_TRUE(WriteFile(block + "/loop0/size", "8\n"));
	ASSERT_TRUE(WriteFile(block + "/loop0/ro", "0\n"));
	ASSERT_TRUE(WriteFile(block + "/loop0/removable", "0\n"));

	ASSERT_TRUE(Mkdir(block + "/sr0"));
	ASSERT_TRUE(WriteFile(block + "/sr0/size", "0\n"));
	ASSERT_TRUE(WriteFile(block + "/sr0/ro", "0\n"));
	ASSERT_TRUE(WriteFile(block + "/sr0/removable", "1\n"));
	ASSERT_TRUE(Mkdir(block + "/sr0/device"));
	ASSERT_TRUE(WriteFile(block + "/sr0/device/type", "5\n"));

	std::vector<BlockPart> parts = ReadBlockSysfs(block);
	EXPECT_EQ(FindPart(parts, "sda"), nullptr);
	EXPECT_EQ(FindPart(parts, "loop0"), nullptr);
	const BlockPart* sda1 = FindPart(parts, "sda1");
	ASSERT_NE(sda1, nullptr);
	EXPECT_EQ(sda1->devPath, "/dev/sda1");
	EXPECT_EQ(sda1->sizeBytes, 40 * 512);
	EXPECT_TRUE(sda1->partition);
	EXPECT_TRUE(sda1->removable);
	EXPECT_FALSE(sda1->readOnly);
	const BlockPart* sdb = FindPart(parts, "sdb");
	ASSERT_NE(sdb, nullptr);
	EXPECT_TRUE(sdb->readOnly);
	EXPECT_FALSE(sdb->partition);
	const BlockPart* sr0 = FindPart(parts, "sr0");
	ASSERT_NE(sr0, nullptr);
	EXPECT_TRUE(sr0->optical);
	EXPECT_TRUE(sr0->readOnly);

	RemoveTree(root);
}

TEST(MOUNT, ProbeFilesystemImages)
{
	std::string type;
	std::string label;
	std::string uuid;
	std::string dir = MOUNT_FIXTURE_DIR;
	ASSERT_TRUE(ProbeFilesystem(dir + "/ext4.bin", &type, &label, &uuid));
	EXPECT_EQ(type, "ext4");
	EXPECT_EQ(label, "KANSOEXT");
	EXPECT_FALSE(uuid.empty());

	ASSERT_TRUE(ProbeFilesystem(dir + "/vfat.bin", &type, &label, &uuid));
	EXPECT_EQ(type, "vfat");
	EXPECT_EQ(label, "KANSOVAT");
	EXPECT_EQ(uuid, "D097-6635");

	ASSERT_TRUE(ProbeFilesystem(dir + "/iso9660.bin", &type, &label, &uuid));
	EXPECT_EQ(type, "iso9660");
	EXPECT_EQ(label, "KANSOISO");
}

TEST(MOUNT, MountPointNames)
{
	const std::string home = "/run/kanso/volumes/1000";
	std::vector<std::string> taken;
	EXPECT_EQ(MountPointFor(home, "A/B", "sda1", taken),
		"/run/kanso/volumes/1000/A_B");
	EXPECT_EQ(MountPointFor(home, "", "sda1", taken),
		"/run/kanso/volumes/1000/sda1");
	EXPECT_EQ(MountPointFor(home, "..", "", taken),
		"/run/kanso/volumes/1000/disk");
	taken.push_back("/run/kanso/volumes/1000/A_B");
	EXPECT_EQ(MountPointFor(home, "A/B", "sda1", taken),
		"/run/kanso/volumes/1000/A_B-sda1");
	taken.push_back("/run/kanso/volumes/1000/A_B-sda1");
	EXPECT_EQ(MountPointFor(home, "A/B", "sda1", taken),
		"/run/kanso/volumes/1000/A_B-sda1-2");
}

TEST(MOUNT, MountDataAndFlags)
{
	EXPECT_EQ(MountDataFor("vfat", 1000, 1000),
		"uid=1000,gid=1000,fmask=0077,dmask=0077,iocharset=utf8,shortname=mixed");
	EXPECT_EQ(MountDataFor("exfat", 1000, 1001),
		"uid=1000,gid=1001,fmask=0077,dmask=0077,iocharset=utf8");
	EXPECT_EQ(MountDataFor("ntfs3", 1000, 1000),
		"uid=1000,gid=1000,umask=077");
	EXPECT_EQ(MountDataFor("ext4", 1000, 1000), "");
	EXPECT_EQ(MountDataFor("iso9660", 1000, 1000), "");
	const unsigned long base = MS_NOSUID | MS_NODEV | MS_NOEXEC;
	EXPECT_EQ(MountFlagsFor(false, "vfat"), base);
	EXPECT_EQ(MountFlagsFor(false, "ntfs3"), base);
	EXPECT_EQ(MountFlagsFor(true, "vfat"), base | MS_RDONLY);
	EXPECT_EQ(MountFlagsFor(false, "iso9660"), base | MS_RDONLY);
	EXPECT_EQ(MountFlagsFor(false, "udf"), base | MS_RDONLY);
}

TEST(MOUNT, VolumeLeaf)
{
	EXPECT_TRUE(IsVolumeLeaf("/run/kanso/volumes/1000/SanDisk"));
	EXPECT_FALSE(IsVolumeLeaf("/run/kanso/volumes/1000"));
	EXPECT_FALSE(IsVolumeLeaf("/run/kanso/volumes"));
	EXPECT_FALSE(IsVolumeLeaf("/run/kanso/volumes-not"));
	EXPECT_FALSE(IsVolumeLeaf("/run/kanso/volumes/1000/SanDisk/extra"));
	EXPECT_FALSE(IsVolumeLeaf("/run/kanso/volumes//SanDisk"));
	EXPECT_FALSE(IsVolumeLeaf("/media/SanDisk"));
}

TEST(MOUNT, DirtyVolume)
{
	EXPECT_TRUE(MountRetriesReadOnly("ntfs3"));
	EXPECT_TRUE(MountRetriesReadOnly("exfat"));
	EXPECT_FALSE(MountRetriesReadOnly("vfat"));
	EXPECT_FALSE(MountRetriesReadOnly("ext4"));
	EXPECT_FALSE(MountRetriesReadOnly("iso9660"));
	EXPECT_EQ(DirtyWindowsText("SanDisk"),
		"SanDisk was not shut down cleanly in Windows; it is read-only.");
	EXPECT_EQ(DirtyWindowsText(""),
		"The volume was not shut down cleanly in Windows; it is read-only.");
	EXPECT_EQ(RemovedEarlyText("SanDisk"),
		"SanDisk was removed before it was ejected.");
	EXPECT_EQ(RemovedEarlyText(""),
		"The volume was removed before it was ejected.");
}

TEST(MOUNT, FilesystemAllowList)
{
	const char* proc = "nodev\tproc\nnodev\tsysfs\n\text4\n\tvfat\n";
	EXPECT_TRUE(FilesystemAllowed("ext4", proc));
	EXPECT_TRUE(FilesystemAllowed("vfat", proc));
	EXPECT_FALSE(FilesystemAllowed("proc", proc));
	EXPECT_FALSE(FilesystemAllowed("swap", "\tswap\n"));
	EXPECT_FALSE(FilesystemAllowed("crypto_LUKS", proc));
	EXPECT_FALSE(FilesystemAllowed("LVM2_member", proc));
	EXPECT_FALSE(FilesystemAllowed("linux_raid_member", proc));
	EXPECT_FALSE(FilesystemAllowed("", proc));
}

TEST(MOUNT, UeventParse)
{
	const char raw[] =
		"add@/devices/pci/block/sda1\0"
		"ACTION=add\0"
		"SUBSYSTEM=block\0"
		"DEVNAME=sda1\0"
		"DEVTYPE=partition";
	Uevent event;
	ASSERT_TRUE(ParseUevent(raw, sizeof(raw) - 1, &event));
	EXPECT_EQ(event.action, "add");
	EXPECT_EQ(event.subsystem, "block");
	EXPECT_EQ(event.devname, "sda1");
	EXPECT_EQ(event.devtype, "partition");

	const char remove[] = "ACTION=remove\0DEVNAME=sdb\0SUBSYSTEM=block";
	ASSERT_TRUE(ParseUevent(remove, sizeof(remove) - 1, &event));
	EXPECT_EQ(event.action, "remove");
	EXPECT_EQ(event.devname, "sdb");

	const char missing[] = "ACTION=add\0SUBSYSTEM=block";
	EXPECT_FALSE(ParseUevent(missing, sizeof(missing) - 1, &event));
}

TEST(MOUNT, ShouldMountRejectsBootSwapAndEmpty)
{
	BlockPart part;
	part.devPath = "/dev/sda1";
	part.sizeBytes = 4096;
	part.fsType = "ext4";
	const char* proc = "\text4\nnodev\tproc\n";
	EXPECT_FALSE(ShouldMount(part, proc, "", "/dev/sda1", false));
	EXPECT_FALSE(ShouldMount(part, proc, "/dev/sda1\tpartition\tswap\n",
		"/dev/vda", false));
	EXPECT_TRUE(ShouldMount(part, proc, "", "/dev/vda", false));
	EXPECT_FALSE(ShouldMount(part, proc, "", "/dev/vda", true));
	part.sizeBytes = 0;
	EXPECT_FALSE(ShouldMount(part, proc, "", "/dev/vda", false));
	part.sizeBytes = 4096;
	part.fsType = "crypto_LUKS";
	EXPECT_FALSE(ShouldMount(part, proc, "", "/dev/vda", false));
}

TEST(MOUNT, ShouldMountSkipsEveryPartitionOnTheBootDisk)
{
	BlockPart part;
	part.devPath = "/dev/sda1";
	part.disk = "sda";
	part.sizeBytes = 4096;
	part.fsType = "vfat";
	const char* proc = "\tvfat\n\tntfs3\n";
	EXPECT_FALSE(ShouldMount(part, proc, "", "/dev/root", false, "sda"));
	part.devPath = "/dev/sdb";
	part.disk = "sdb";
	part.fsType = "ntfs3";
	EXPECT_TRUE(ShouldMount(part, proc, "", "/dev/root", false, "sda"));
}

TEST(MOUNT, DesktopShowsMediaHidesRun)
{
	using kanso::fs::DesktopDisk;
	using kanso::fs::DesktopMountRow;
	std::vector<DesktopMountRow> rows = {
		{1, "/media/stick", "/", "vfat", "STICK"},
		{2, "/run/media/hidden", "/", "vfat", "HIDDEN"},
		{3, "/", "/", "ext4", ""},
		{4, "/run/kanso/volumes/1000/SanDisk", "/", "ntfs3", "SanDisk"},
		{5, "/run/kanso/volumes-not", "/", "ext4", "NO"},
	};
	std::vector<DesktopDisk> disks;
	kanso::fs::classify_desktop_volumes(rows, &disks);

	const DesktopDisk* media = nullptr;
	const DesktopDisk* run = nullptr;
	const DesktopDisk* root = nullptr;
	const DesktopDisk* stick = nullptr;
	const DesktopDisk* almost = nullptr;
	for (const DesktopDisk& disk : disks) {
		if (disk.dev == 1)
			media = &disk;
		if (disk.dev == 2)
			run = &disk;
		if (disk.dev == 3)
			root = &disk;
		if (disk.dev == 4)
			stick = &disk;
		if (disk.dev == 5)
			almost = &disk;
	}
	ASSERT_NE(media, nullptr);
	EXPECT_EQ(media->name, "STICK");
	EXPECT_EQ(run, nullptr);
	ASSERT_NE(root, nullptr);
	ASSERT_NE(stick, nullptr);
	EXPECT_EQ(stick->name, "SanDisk");
	EXPECT_EQ(almost, nullptr);
}
