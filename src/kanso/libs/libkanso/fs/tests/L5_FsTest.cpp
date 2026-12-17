#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include "fs/compat_types.h"
#include "fs/desktop_volume.h"
#include "fs/node_monitor.h"
#include "fs/path_cache.h"
#include <kanso_volume.h>

#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/syscall.h>

#include <chrono>
#include <condition_variable>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <NodeMonitor.h>
#include <Statable.h>
#include <StorageDefs.h>
#include <compat/sys/stat.h>
#include <fs_attr.h>
#include <fs_index.h>
#include <fs_info.h>
#include <fs_interface.h>
#include <syscalls.h>

#include <gtest/gtest.h>

namespace {

class L5_Fs : public ::testing::Test {
protected:
	void SetUp() override
	{
		savedUmask_ = umask(0);
		char tmpl[] = "/tmp/kanso-l5-XXXXXX";
		char* made = mkdtemp(tmpl);
		ASSERT_NE(made, nullptr);
		root_ = made;
	}

	void TearDown() override
	{
		kanso::fs::testing_reset_mounts();
		kanso::fs::set_node_monitor_sink(nullptr);
		if (!root_.empty())
			rm_tree(root_);
		umask(savedUmask_);
	}

	static void rm_tree(const std::string& path)
	{
		int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
		if (fd < 0) {
			unlink(path.c_str());
			return;
		}
		char buf[8192];
		for (;;) {
			long n = syscall(SYS_getdents64, fd, buf, sizeof(buf));
			if (n <= 0)
				break;
			long off = 0;
			while (off < n) {
				uint16_t reclen = 0;
				memcpy(&reclen, buf + off + 16, sizeof(reclen));
				if (reclen < 19)
					break;
				const char* name = buf + off + 19;
				if (strcmp(name, ".") != 0 && strcmp(name, "..") != 0)
					rm_tree(path + "/" + name);
				off += reclen;
			}
		}
		close(fd);
		rmdir(path.c_str());
	}

	std::string root_;
	mode_t savedUmask_ = 0;
};

status_t
read_stat_fd(int fd, struct stat* st)
{
	return _kern_read_stat(fd, nullptr, false, st, sizeof(*st));
}

std::string
entry_path(dev_t dev, ino_t dir, const char* leaf)
{
	char buf[B_PATH_NAME_LENGTH];
	status_t error = _kern_entry_ref_to_path(dev, dir, leaf, buf, sizeof(buf));
	if (error != B_OK)
		return std::string();
	return std::string(buf);
}

class FakeSink : public kanso::fs::NodeMonitorSink {
public:
	void OnNodeEvent(const kanso::fs::NodeMonitorEvent& event) override
	{
		std::lock_guard<std::mutex> guard(mu_);
		events_.push_back(event);
		cv_.notify_all();
	}

	bool Wait(int32 opcode, const std::string& name, kanso::fs::NodeMonitorEvent* out)
	{
		std::unique_lock<std::mutex> lock(mu_);
		bool found = cv_.wait_for(lock, std::chrono::seconds(2), [&] {
			for (const auto& event : events_) {
				if (event.opcode == opcode && event.name == name) {
					*out = event;
					return true;
				}
			}
			return false;
		});
		return found;
	}

	std::mutex mu_;
	std::condition_variable cv_;
	std::vector<kanso::fs::NodeMonitorEvent> events_;
};

}  // namespace

TEST_F(L5_Fs, DevWireRoundTrip)
{
	int32 wire = 0;
	EXPECT_TRUE(kanso::fs::dev_to_wire(static_cast<dev_t>(-1), &wire));
	EXPECT_EQ(wire, -1);
	EXPECT_EQ(kanso::fs::dev_from_wire(wire), static_cast<dev_t>(-1));

	dev_t small = static_cast<dev_t>(0x1234u);
	EXPECT_TRUE(kanso::fs::dev_to_wire(small, &wire));
	EXPECT_EQ(kanso::fs::dev_from_wire(wire), small);

	dev_t huge = static_cast<dev_t>(0x100000000ull);
	EXPECT_FALSE(kanso::fs::dev_to_wire(huge, &wire));
	EXPECT_EQ(kanso::fs::kWireRefSize, 12u);
}

TEST_F(L5_Fs, KernFileRoundTrip)
{
	int dir = _kern_open_dir(AT_FDCWD, root_.c_str());
	ASSERT_GT(dir, 0);
	struct stat dirStat;
	ASSERT_EQ(read_stat_fd(dir, &dirStat), B_OK);

	int fd = _kern_open(dir, "note", O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(fd, 0);
	const char* text = "kanso";
	ASSERT_EQ(_kern_write(fd, 0, text, 5), 5);
	char got[8] = {};
	ASSERT_EQ(_kern_read(fd, 0, got, 5), 5);
	EXPECT_EQ(std::string(got, 5), "kanso");
	// pread/pwrite leave the cursor alone. pos -1 uses it and advances.
	ASSERT_EQ(_kern_seek(fd, 0, SEEK_END), 5);
	ASSERT_EQ(_kern_write(fd, -1, "!", 1), 1);
	ASSERT_EQ(_kern_read(fd, 0, got, 6), 6);
	EXPECT_EQ(std::string(got, 6), "kanso!");

	ASSERT_EQ(_kern_rename(dir, "note", dir, "note2"), B_OK);
	std::string path = entry_path(dirStat.st_dev, dirStat.st_ino, "note2");
	EXPECT_EQ(path, root_ + "/note2");
	struct stat st;
	ASSERT_EQ(lstat(path.c_str(), &st), 0);
	EXPECT_EQ(st.st_size, 6);

	ASSERT_EQ(_kern_lock_node(fd), B_OK);
	ASSERT_EQ(_kern_unlock_node(fd), B_OK);
	ASSERT_EQ(_kern_fsync(fd, false), B_OK);
	ASSERT_EQ(_kern_close(fd), B_OK);
	ASSERT_EQ(_kern_unlink(dir, "note2"), B_OK);
	EXPECT_NE(lstat((root_ + "/note2").c_str(), &st), 0);
	ASSERT_EQ(_kern_close(dir), B_OK);
}

TEST_F(L5_Fs, EntryRefAfterMoveAndStaleInode)
{
	ASSERT_EQ(_kern_create_dir(AT_FDCWD, (root_ + "/sub").c_str(), 0755), B_OK);
	int sub = _kern_open_dir(AT_FDCWD, (root_ + "/sub").c_str());
	ASSERT_GT(sub, 0);
	struct stat subStat;
	ASSERT_EQ(read_stat_fd(sub, &subStat), B_OK);
	int fd = _kern_open(sub, "file", O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(fd, 0);
	ASSERT_EQ(_kern_write(fd, 0, "x", 1), 1);
	struct stat fileStat;
	ASSERT_EQ(read_stat_fd(fd, &fileStat), B_OK);
	ASSERT_EQ(_kern_close(fd), B_OK);
	ASSERT_EQ(_kern_close(sub), B_OK);

	EXPECT_EQ(entry_path(subStat.st_dev, subStat.st_ino, "file"), root_ + "/sub/file");

	// Bypass _kern_rename so the cache still names the old directory.
	ASSERT_EQ(rename((root_ + "/sub").c_str(), (root_ + "/sub2").c_str()), 0);
	std::string moved = entry_path(subStat.st_dev, subStat.st_ino, "file");
	EXPECT_EQ(moved, root_ + "/sub2/file");
	struct stat st;
	ASSERT_EQ(lstat(moved.c_str(), &st), 0);
	EXPECT_EQ(st.st_ino, fileStat.st_ino);
	EXPECT_EQ(st.st_dev, fileStat.st_dev);

	// Same parent stays put, so a stale cached path can be re-scanned.
	// The new file at the old name must not be returned for the old inode.
	int plain = _kern_open(AT_FDCWD, (root_ + "/orig").c_str(),
		O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(plain, 0);
	struct stat plainStat;
	ASSERT_EQ(read_stat_fd(plain, &plainStat), B_OK);
	ASSERT_EQ(_kern_close(plain), B_OK);
	ASSERT_EQ(rename((root_ + "/orig").c_str(), (root_ + "/kept").c_str()), 0);
	int neu = _kern_open(AT_FDCWD, (root_ + "/orig").c_str(),
		O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(neu, 0);
	struct stat neuStat;
	ASSERT_EQ(read_stat_fd(neu, &neuStat), B_OK);
	ASSERT_EQ(_kern_close(neu), B_OK);

	std::string found;
	ASSERT_EQ(kanso::fs::resolve_node(plainStat.st_dev, plainStat.st_ino, found),
		B_OK);
	EXPECT_EQ(found, root_ + "/kept");
	struct stat check;
	ASSERT_EQ(lstat(found.c_str(), &check), 0);
	EXPECT_EQ(check.st_ino, plainStat.st_ino);
	EXPECT_NE(check.st_ino, neuStat.st_ino);

	ASSERT_EQ(unlink((root_ + "/kept").c_str()), 0);
	std::string gone;
	status_t missing = kanso::fs::resolve_node(plainStat.st_dev, plainStat.st_ino,
		gone);
	if (missing == B_OK) {
		// The filesystem reused the inode. The hit must be that new file.
		struct stat reused;
		ASSERT_EQ(lstat(gone.c_str(), &reused), 0);
		EXPECT_EQ(reused.st_dev, plainStat.st_dev);
		EXPECT_EQ(reused.st_ino, plainStat.st_ino);
		EXPECT_EQ(gone, root_ + "/orig");
	} else {
		EXPECT_EQ(missing, B_ENTRY_NOT_FOUND);
	}
}

TEST_F(L5_Fs, TypedAttributes)
{
	int fd = _kern_open(AT_FDCWD, (root_ + "/attr").c_str(),
		O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(fd, 0);
	const char* mime = "text/plain";
	const uint32 type = 0x4d494d53;
	ASSERT_EQ(fs_write_attr(fd, "BEOS:TYPE", type, 0, mime, strlen(mime)),
		static_cast<ssize_t>(strlen(mime)));

	char buf[32] = {};
	ASSERT_EQ(fs_read_attr(fd, "BEOS:TYPE", 0, 0, buf, sizeof(buf)),
		static_cast<ssize_t>(strlen(mime)));
	EXPECT_EQ(std::string(buf, strlen(mime)), mime);

	struct attr_info info;
	ASSERT_EQ(fs_stat_attr(fd, "BEOS:TYPE", &info), 0);
	EXPECT_EQ(info.type, type);
	EXPECT_EQ(info.size, static_cast<off_t>(strlen(mime)));

	ASSERT_EQ(fs_write_attr(fd, "a/b%c", type, 0, "pq", 2), 2);
	ASSERT_EQ(fs_write_attr(fd, "a/b%c", type, 2, "rs", 2), 2);
	char mangled[8] = {};
	ASSERT_EQ(fs_read_attr(fd, "a/b%c", 0, 0, mangled, sizeof(mangled)), 4);
	EXPECT_EQ(std::string(mangled, 4), "pqrs");

	ASSERT_LT(fs_read_attr(fd, "missing", 0, 0, buf, sizeof(buf)), 0);
	EXPECT_EQ(errno, ENOENT);

	ASSERT_EQ(_kern_rename_attr(fd, "a/b%c", fd, "renamed"), B_OK);
	ASSERT_LT(fs_stat_attr(fd, "a/b%c", &info), 0);
	ASSERT_EQ(fs_read_attr(fd, "renamed", 0, 0, mangled, sizeof(mangled)), 4);

	int attrDir = _kern_open_attr_dir(fd, nullptr, false);
	ASSERT_GT(attrDir, 0);
	std::set<std::string> names;
	for (;;) {
		char storage[512];
		auto* entry = reinterpret_cast<struct dirent*>(storage);
		ssize_t n = _kern_read_dir(attrDir, entry, sizeof(storage), 1);
		ASSERT_GE(n, 0);
		if (n == 0)
			break;
		names.insert(entry->d_name);
	}
	EXPECT_TRUE(names.count("BEOS:TYPE"));
	EXPECT_TRUE(names.count("renamed"));
	EXPECT_FALSE(names.count("a/b%c"));
	ASSERT_EQ(_kern_close(attrDir), B_OK);
	ASSERT_EQ(_kern_remove_attr(fd, "renamed"), B_OK);
	ASSERT_EQ(_kern_close(fd), B_OK);
}

TEST_F(L5_Fs, VolumeAndBirthTime)
{
	struct stat st;
	ASSERT_EQ(stat(root_.c_str(), &st), 0);
	dev_t device = dev_for_path(root_.c_str());
	EXPECT_EQ(device, st.st_dev);
	EXPECT_NE(device, static_cast<dev_t>(-1));

	struct fs_info info;
	ASSERT_EQ(fs_stat_dev(device, &info), 0);
	EXPECT_EQ(info.dev, device);
	EXPECT_GT(info.block_size, 0);
	EXPECT_NE(info.fsh_name[0], '\0');
	// ext4 and tmpfs store user xattrs, so the volume can be queried.
	// The query walks those xattrs. It does not build an index.
	EXPECT_EQ(info.flags & B_FS_HAS_QUERY, static_cast<uint32>(B_FS_HAS_QUERY));

	struct fs_info rootInfo;
	ASSERT_EQ(fs_stat_dev(dev_for_path("/"), &rootInfo), 0);
	EXPECT_STRNE(rootInfo.volume_name, "Root");
	EXPECT_STRNE(rootInfo.volume_name, "Haiku");
	EXPECT_NE(rootInfo.volume_name[0], '\0');

	bool saw = false;
	int32 cookie = 0;
	for (int i = 0; i < 10000; i++) {
		errno = 0;
		dev_t next = next_dev(&cookie);
		if (next == static_cast<dev_t>(-1))
			break;
		if (next == device)
			saw = true;
	}
	EXPECT_TRUE(saw);
	EXPECT_EQ(_kern_write_fs_info(device, &info, FS_WRITE_FSINFO_NAME), B_NOT_SUPPORTED);
	EXPECT_EQ(fs_create_index(device, "BEOS:TYPE", 0, 0), B_UNSUPPORTED);
	EXPECT_EQ(fs_stat_index(device, "BEOS:TYPE", nullptr), B_UNSUPPORTED);
	// Open succeeds. Do not read: the device is the host volume, and a
	// read would walk it. QueryScanTest covers matches on a temp tree.
	int queryFd = _kern_open_query(device, "name=*", 6, 0, -1, 0);
	EXPECT_GT(queryFd, 0);
	if (queryFd > 0)
		EXPECT_EQ(_kern_close(queryFd), B_OK);

	int fd = _kern_open(AT_FDCWD, (root_ + "/born").c_str(),
		O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(fd, 0);
	struct stat kern;
	ASSERT_EQ(read_stat_fd(fd, &kern), B_OK);
	EXPECT_EQ(kern.st_dev, st.st_dev);
	struct statx born;
	memset(&born, 0, sizeof(born));
	ASSERT_EQ(statx(AT_FDCWD, (root_ + "/born").c_str(), 0,
		STATX_BTIME | STATX_MTIME, &born), 0);
	if ((born.stx_mask & STATX_BTIME) != 0)
		EXPECT_EQ(kern.st_crtime, static_cast<time_t>(born.stx_btime.tv_sec));
	else
		EXPECT_EQ(kern.st_crtime, kern.st_mtime);
	ASSERT_EQ(_kern_close(fd), B_OK);

	struct stat_beos beos;
	convert_to_stat_beos(&kern, &beos);
	EXPECT_EQ(beos.st_dev, kern.st_dev);
	EXPECT_EQ(beos.st_ino, kern.st_ino);
	EXPECT_EQ(beos.st_crtim.tv_sec, kern.st_crtime);
	struct stat back;
	convert_from_stat_beos(&beos, &back);
	EXPECT_EQ(back.st_crtime, kern.st_crtime);
}

TEST_F(L5_Fs, InotifyMovePairing)
{
	int dir = _kern_open_dir(AT_FDCWD, root_.c_str());
	ASSERT_GT(dir, 0);
	struct stat dirStat;
	ASSERT_EQ(read_stat_fd(dir, &dirStat), B_OK);

	FakeSink sink;
	kanso::fs::set_node_monitor_sink(&sink);
	const port_id port = 7;
	const uint32 token = 11;
	ASSERT_EQ(_kern_start_watching(dirStat.st_dev, dirStat.st_ino,
		B_WATCH_DIRECTORY | B_WATCH_NAME, port, token), B_OK);

	int fd = _kern_open(dir, "alpha", O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(fd, 0);
	ASSERT_EQ(_kern_close(fd), B_OK);

	kanso::fs::NodeMonitorEvent created;
	ASSERT_TRUE(sink.Wait(B_ENTRY_CREATED, "alpha", &created));
	EXPECT_EQ(created.port, port);
	EXPECT_EQ(created.token, token);
	EXPECT_EQ(created.directory, dirStat.st_ino);
	EXPECT_EQ(created.device, dirStat.st_dev);
	EXPECT_NE(created.node, 0);

	ASSERT_EQ(rename((root_ + "/alpha").c_str(), (root_ + "/beta").c_str()), 0);
	kanso::fs::NodeMonitorEvent moved;
	ASSERT_TRUE(sink.Wait(B_ENTRY_MOVED, "beta", &moved))
		<< "events: " << sink.events_.size();
	EXPECT_EQ(moved.from_name, "alpha");
	EXPECT_EQ(moved.name, "beta");
	EXPECT_EQ(moved.from_directory, dirStat.st_ino);
	EXPECT_EQ(moved.to_directory, dirStat.st_ino);
	EXPECT_EQ(moved.node, created.node);
	EXPECT_EQ(moved.port, port);
	EXPECT_EQ(moved.token, token);

	ASSERT_EQ(_kern_stop_watching(dirStat.st_dev, dirStat.st_ino, port, token), B_OK);
	ASSERT_EQ(_kern_stop_notifying(port, token), B_OK);
	ASSERT_EQ(_kern_close(dir), B_OK);
}

TEST_F(L5_Fs, ConcurrentOpenReadClose)
{
	int dir = _kern_open_dir(AT_FDCWD, root_.c_str());
	ASSERT_GT(dir, 0);
	int fd = _kern_open(dir, "shared", O_RDWR | O_CREAT | O_TRUNC, 0644);
	ASSERT_GT(fd, 0);
	ASSERT_EQ(_kern_write(fd, 0, "abcd", 4), 4);
	ASSERT_EQ(_kern_close(fd), B_OK);

	std::vector<std::thread> threads;
	std::mutex mu;
	int failures = 0;
	for (int i = 0; i < 4; i++) {
		threads.emplace_back([&] {
			for (int n = 0; n < 20; n++) {
				int child = _kern_open(dir, "shared", O_RDONLY, 0);
				char buf[4] = {};
				ssize_t got = child > 0 ? _kern_read(child, 0, buf, 4) : -1;
				if (child <= 0 || got != 4 || memcmp(buf, "abcd", 4) != 0) {
					std::lock_guard<std::mutex> guard(mu);
					failures++;
				}
				if (child > 0)
					_kern_close(child);
			}
		});
	}
	for (auto& thread : threads)
		thread.join();
	EXPECT_EQ(failures, 0);
	ASSERT_EQ(_kern_close(dir), B_OK);
}

TEST_F(L5_Fs, DesktopDiskTable)
{
	using kanso::fs::DesktopDisk;
	using kanso::fs::DesktopMountRow;
	std::vector<DesktopMountRow> rows = {
		{1, "/", "/", "ext4", ""},
		{2, "/proc", "/", "proc", ""},
		{3, "/run", "/", "tmpfs", ""},
		{4, "/media/usb", "/", "vfat", ""},
		{1, "/mnt/usr", "/usr", "ext4", ""},
		{5, "/mnt/share", "/", "nfs", "share"},
		{6, "/mnt/sub", "/sub", "ext4", ""},
		{4, "/media/usb", "/", "vfat", ""},
	};
	// A bind listed before "/" still loses to the root mount.
	rows.insert(rows.begin(), DesktopMountRow{7, "/mnt/early", "/usr", "ext4", ""});
	rows.insert(rows.begin() + 1, DesktopMountRow{7, "/", "/", "ext4", "labeled"});

	std::vector<DesktopDisk> disks;
	kanso::fs::classify_desktop_volumes(rows, &disks);

	auto find = [&](dev_t dev) -> const DesktopDisk* {
		for (const DesktopDisk& disk : disks) {
			if (disk.dev == dev)
				return &disk;
		}
		return nullptr;
	};
	ASSERT_NE(find(1), nullptr);
	EXPECT_EQ(find(1)->name, "Kanso");
	EXPECT_FALSE(find(1)->shared);
	EXPECT_TRUE(find(1)->persistent);
	EXPECT_EQ(find(2), nullptr);
	EXPECT_EQ(find(3), nullptr);
	ASSERT_NE(find(4), nullptr);
	EXPECT_EQ(find(4)->name, "usb");
	EXPECT_FALSE(find(4)->shared);
	ASSERT_NE(find(5), nullptr);
	EXPECT_TRUE(find(5)->shared);
	EXPECT_EQ(find(5)->name, "share");
	EXPECT_TRUE(find(5)->persistent);
	EXPECT_EQ(find(6), nullptr);
	ASSERT_NE(find(7), nullptr);
	EXPECT_EQ(find(7)->name, "labeled");

	int copies = 0;
	for (const DesktopDisk& disk : disks) {
		if (disk.dev == 4)
			copies++;
	}
	EXPECT_EQ(copies, 1);

	EXPECT_TRUE(kanso_volume_on_desktop(dev_for_path("/")));
}

TEST_F(L5_Fs, MountEventDiff)
{
	const dev_t added = static_cast<dev_t>(0x7fff0001);
	FakeSink sink;
	kanso::fs::set_node_monitor_sink(&sink);
	const port_id port = 7;
	const uint32 token = 21;
	ASSERT_EQ(_kern_start_watching(static_cast<dev_t>(-1), static_cast<ino_t>(-1),
		B_WATCH_MOUNT, port, token), B_OK);

	std::vector<kanso::fs::NodeMonitorTestMount> live;
	int32 cookie = 0;
	for (;;) {
		errno = 0;
		dev_t device = next_dev(&cookie);
		if (device == static_cast<dev_t>(-1))
			break;
		kanso::fs::NodeMonitorTestMount item;
		item.device = device;
		item.mount_point = "/";
		live.push_back(item);
	}
	ASSERT_FALSE(live.empty());

	size_t before = 0;
	{
		std::lock_guard<std::mutex> guard(sink.mu_);
		before = sink.events_.size();
	}
	kanso::fs::testing_set_mounts(live);
	{
		std::lock_guard<std::mutex> guard(sink.mu_);
		EXPECT_EQ(sink.events_.size(), before);
	}

	live.push_back(kanso::fs::NodeMonitorTestMount{added, "/tmp/kanso-vol-synthetic"});
	kanso::fs::testing_set_mounts(live);
	kanso::fs::NodeMonitorEvent mounted;
	ASSERT_TRUE(sink.Wait(B_DEVICE_MOUNTED, "", &mounted));
	EXPECT_EQ(mounted.new_device, added);
	EXPECT_EQ(mounted.port, port);
	EXPECT_EQ(mounted.token, token);
	struct stat parent;
	ASSERT_EQ(stat("/tmp", &parent), 0);
	EXPECT_EQ(mounted.device, parent.st_dev);
	EXPECT_EQ(mounted.directory, parent.st_ino);

	size_t afterMount = 0;
	{
		std::lock_guard<std::mutex> guard(sink.mu_);
		afterMount = sink.events_.size();
	}
	kanso::fs::testing_set_mounts(live);
	{
		std::lock_guard<std::mutex> guard(sink.mu_);
		EXPECT_EQ(sink.events_.size(), afterMount);
	}

	live.pop_back();
	kanso::fs::testing_set_mounts(live);
	bool sawUnmount = false;
	{
		std::lock_guard<std::mutex> guard(sink.mu_);
		for (const auto& event : sink.events_) {
			if (event.opcode == B_DEVICE_UNMOUNTED && event.device == added)
				sawUnmount = true;
		}
	}
	EXPECT_TRUE(sawUnmount);

	ASSERT_EQ(_kern_stop_watching(static_cast<dev_t>(-1), static_cast<ino_t>(-1),
		port, token), B_OK);
	kanso::fs::testing_reset_mounts();
	kanso::fs::set_node_monitor_sink(nullptr);
}

// The cases Tracker's old filter (KansoVolumeVisibleOnDesktop) covered. The
// classifier is now the only filter.
TEST_F(L5_Fs, DesktopDiskPseudoAndPaths)
{
	using kanso::fs::DesktopDisk;
	using kanso::fs::DesktopMountRow;
	std::vector<DesktopMountRow> rows = {
		{1, "/", "/", "ext4", ""},
		{2, "/home", "/", "ext4", ""},
		{3, "/boot/efi", "/", "vfat", ""},
		{4, "/media/bob/USB", "/", "fuse", ""},
		{5, "/runtime", "/", "ext4", ""},
		{10, "/proc", "/", "proc", ""},
		{11, "/sys", "/", "sysfs", ""},
		{12, "/sys/fs/cgroup", "/", "cgroup2", ""},
		{13, "/run/user/1000", "/", "tmpfs", ""},
		{14, "/dev/shm", "/", "tmpfs", ""},
		{15, "/dev", "/", "devtmpfs", ""},
		{16, "/srv", "/", "", ""},
		{17, "/run/media/disk", "/", "ext4", ""},
		{18, "/run/kanso/volumes/1000/SanDisk", "/", "ntfs3", "SanDisk"},
	};
	std::vector<DesktopDisk> disks;
	kanso::fs::classify_desktop_volumes(rows, &disks);
	std::vector<dev_t> shown;
	for (const DesktopDisk& disk : disks)
		shown.push_back(disk.dev);
	EXPECT_EQ(shown, (std::vector<dev_t>{1, 2, 3, 4, 5, 18}));
}
