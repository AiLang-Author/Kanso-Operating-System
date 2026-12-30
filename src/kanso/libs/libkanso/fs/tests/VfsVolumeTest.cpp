// The filetree volume is added beside the host mounts. It is absent until
// register_vfs_volume, and TearDown removes it so later tests still stat
// the host device.
#include "fs/desktop_volume.h"
#include "fs/vfs_volume.h"

#include <errno.h>
#include <sched.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <sys/wait.h>
#include <unistd.h>

#include <vector>

#include <fs_info.h>
#include <kanso_volume.h>

#include <gtest/gtest.h>

namespace {

dev_t
suggested_dev()
{
	return makedev(0, 255);
}

class VfsVolume : public ::testing::Test {
protected:
	void TearDown() override
	{
		kanso::fs::unregister_vfs_volume();
	}
};

}  // namespace

TEST_F(VfsVolume, HiddenUntilRegistered)
{
	struct stat root;
	ASSERT_EQ(stat("/", &root), 0);
	dev_t hint = suggested_dev();
	ASSERT_NE(hint, root.st_dev);
	ASSERT_NE(hint, static_cast<dev_t>(-1));

	struct fs_info absent;
	EXPECT_LT(fs_stat_dev(hint, &absent), 0);
	EXPECT_EQ(errno, ENOENT);
	EXPECT_EQ(dev_for_path("/"), root.st_dev);
	EXPECT_EQ(dev_for_path("/shared/does-not-exist-kanso"), static_cast<dev_t>(-1));

	kanso::fs::register_vfs_volume(static_cast<dev_t>(-1));
	EXPECT_EQ(dev_for_path("/"), root.st_dev);
}

TEST_F(VfsVolume, ListedWithCapabilities)
{
	struct stat root;
	ASSERT_EQ(stat("/", &root), 0);
	dev_t hint = suggested_dev();
	ASSERT_NE(hint, root.st_dev);
	kanso::fs::register_vfs_volume(hint);

	bool sawVfs = false;
	bool sawHost = false;
	int32 cookie = 0;
	for (int i = 0; i < 10000; i++) {
		errno = 0;
		dev_t next = next_dev(&cookie);
		if (next == static_cast<dev_t>(-1))
			break;
		if (next == hint)
			sawVfs = true;
		if (next == root.st_dev)
			sawHost = true;
	}
	EXPECT_TRUE(sawVfs);
	EXPECT_TRUE(sawHost);

	struct fs_info info;
	ASSERT_EQ(fs_stat_dev(hint, &info), 0);
	EXPECT_EQ(info.dev, hint);
	EXPECT_EQ(info.root, static_cast<ino_t>(1));
	EXPECT_EQ(info.block_size, static_cast<off_t>(4096));
	EXPECT_EQ(info.flags & B_FS_IS_PERSISTENT, static_cast<uint32>(B_FS_IS_PERSISTENT));
	EXPECT_EQ(info.flags & B_FS_HAS_ATTR, static_cast<uint32>(B_FS_HAS_ATTR));
	EXPECT_EQ(info.flags & B_FS_HAS_QUERY, static_cast<uint32>(B_FS_HAS_QUERY));
	EXPECT_EQ(info.flags & B_FS_HAS_MIME, static_cast<uint32>(B_FS_HAS_MIME));
	EXPECT_EQ(info.flags & B_FS_SUPPORTS_NODE_MONITORING,
		static_cast<uint32>(B_FS_SUPPORTS_NODE_MONITORING));
	EXPECT_EQ(info.flags & B_FS_IS_READONLY, static_cast<uint32>(0));
	EXPECT_EQ(info.flags & B_FS_IS_REMOVABLE, static_cast<uint32>(0));
	EXPECT_EQ(info.flags & B_FS_IS_SHARED, static_cast<uint32>(0));
	EXPECT_STREQ(info.fsh_name, "filetree");
	EXPECT_STREQ(info.device_name, "filetree");
	EXPECT_STREQ(info.volume_name, "Kanso");
	EXPECT_TRUE(kanso_volume_on_desktop(hint));

	struct fs_info host;
	ASSERT_EQ(fs_stat_dev(root.st_dev, &host), 0);
	EXPECT_STRNE(host.fsh_name, "filetree");
	EXPECT_EQ(host.flags & B_FS_HAS_MIME, static_cast<uint32>(0));
	EXPECT_TRUE(kanso_volume_on_desktop(root.st_dev));

	EXPECT_EQ(dev_for_path("/"), hint);
	EXPECT_EQ(dev_for_path("/shared/"), hint);
	EXPECT_EQ(dev_for_path("/users/bob"), hint);
	EXPECT_EQ(dev_for_path("/sandboxes/chrome/private"), hint);
	EXPECT_EQ(dev_for_path("/shared/does-not-exist-kanso"), hint);
	EXPECT_EQ(dev_for_path("kanso-not-absolute"), static_cast<dev_t>(-1));

	dev_t other = makedev(0, 254);
	ASSERT_NE(other, root.st_dev);
	kanso::fs::register_vfs_volume(other);
	EXPECT_LT(fs_stat_dev(hint, &info), 0);
	ASSERT_EQ(fs_stat_dev(other, &info), 0);
	EXPECT_EQ(info.dev, other);
	EXPECT_EQ(dev_for_path("/users/"), other);

	kanso::fs::unregister_vfs_volume();
	EXPECT_LT(fs_stat_dev(other, &info), 0);
	EXPECT_EQ(errno, ENOENT);
	EXPECT_EQ(dev_for_path("/"), root.st_dev);
	EXPECT_EQ(dev_for_path("/shared/does-not-exist-kanso"), static_cast<dev_t>(-1));
	EXPECT_FALSE(kanso_volume_on_desktop(other));
}

TEST(VfsVolumeClassify, FiletreeRootIsADesktopDisk)
{
	using kanso::fs::DesktopDisk;
	using kanso::fs::DesktopMountRow;
	std::vector<DesktopMountRow> rows = {
		{1, "/", "/", "ext4", ""},
		{makedev(0, 255), "/", "/", "filetree", ""},
		{3, "/proc", "/", "proc", ""},
	};
	std::vector<DesktopDisk> disks;
	kanso::fs::classify_desktop_volumes(rows, &disks);
	const DesktopDisk* vfs = nullptr;
	const DesktopDisk* host = nullptr;
	for (const DesktopDisk& disk : disks) {
		if (disk.dev == makedev(0, 255))
			vfs = &disk;
		if (disk.dev == 1)
			host = &disk;
	}
	ASSERT_NE(vfs, nullptr);
	EXPECT_EQ(vfs->name, "Kanso");
	EXPECT_TRUE(vfs->persistent);
	EXPECT_FALSE(vfs->shared);
	ASSERT_NE(host, nullptr);
	EXPECT_EQ(host->name, "Kanso");
}

// A disk mounted right after a lookup. The node monitor lists the volumes
// when the kernel reports the mount, then Tracker looks the new one up.
// In a child with its own mount namespace, so the host sees nothing.
TEST_F(VfsVolume, NewMountSeenRightAfterALookup)
{
	char dir[] = "/tmp/kanso-newmount-XXXXXX";
	ASSERT_NE(mkdtemp(dir), nullptr);
	pid_t child = fork();
	ASSERT_GE(child, 0);
	if (child == 0) {
		if (unshare(CLONE_NEWUSER | CLONE_NEWNS) != 0)
			_exit(77);
		struct stat st;
		struct fs_info info;
		if (stat("/", &st) != 0 || fs_stat_dev(st.st_dev, &info) != 0)
			_exit(2);
		if (mount("none", dir, "tmpfs", 0, nullptr) != 0)
			_exit(77);
		if (stat(dir, &st) != 0)
			_exit(3);
		std::vector<kanso::fs::ListedVolume> listed;
		if (!kanso::fs::list_unique_volumes(&listed))
			_exit(4);
		bool found = false;
		for (const kanso::fs::ListedVolume& volume : listed)
			found = found || volume.dev == st.st_dev;
		if (!found)
			_exit(5);
		if (fs_stat_dev(st.st_dev, &info) != 0)
			_exit(6);
		if (umount(dir) != 0)
			_exit(7);
		if (!kanso::fs::list_unique_volumes(&listed))
			_exit(8);
		for (const kanso::fs::ListedVolume& volume : listed) {
			if (volume.dev == st.st_dev)
				_exit(9);
		}
		_exit(fs_stat_dev(st.st_dev, &info) == 0 ? 10 : 0);
	}
	int status = 0;
	ASSERT_EQ(waitpid(child, &status, 0), child);
	rmdir(dir);
	ASSERT_TRUE(WIFEXITED(status));
	if (WEXITSTATUS(status) == 77)
		GTEST_SKIP() << "no user namespace here";
	EXPECT_EQ(WEXITSTATUS(status), 0)
		<< "5: not listed, 6: listed but not found, 9: still listed after umount";
}
