// Exercises the Linux block catalog on a throwaway image. The boot
// disk is only queried, never passed to mkfs or parted.
#include "linux/LinuxDisk.h"

#include <sys/stat.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iostream>
#include <string>
#include <unistd.h>

namespace {

int gFailed = 0;

void
Expect(bool cond, const std::string& text)
{
	if (cond)
		return;
	std::cerr << "FAIL " << text << "\n";
	gFailed++;
}

std::string
Slurp(const std::string& path)
{
	std::ifstream in(path);
	std::string out;
	char buf[4096];
	while (in.read(buf, sizeof(buf)) || in.gcount() > 0)
		out.append(buf, static_cast<size_t>(in.gcount()));
	return out;
}

bool
Listed(const std::vector<kanso::disk::BlockNode>& nodes, const std::string& path,
	kanso::disk::BlockNode* found)
{
	for (const kanso::disk::BlockNode& node : nodes) {
		if (node.path == path) {
			*found = node;
			return true;
		}
		for (const kanso::disk::BlockNode& child : node.children) {
			if (child.path == path) {
				*found = child;
				return true;
			}
		}
	}
	return false;
}

}  // namespace

int
main()
{
	using kanso::disk::BlockCatalog;
	using kanso::disk::BlockNode;
	BlockCatalog& catalog = BlockCatalog::Get();

	std::string boot = catalog.BootPartition();
	Expect(!boot.empty(), "boot partition is known");
	Expect(catalog.WriteProtected(boot), "boot partition is write-protected");
	std::cerr << "boot " << boot << "\n";

	std::vector<BlockNode> nodes = catalog.Scan();
	Expect(!nodes.empty(), "scan finds a disk");
	bool sawBoot = false;
	bool sawLoop = false;
	for (const BlockNode& disk : nodes) {
		if (disk.path.compare(0, 10, "/dev/loop") == 0
			|| disk.name.compare(0, 4, "loop") == 0
			|| disk.name.compare(0, 3, "dm-") == 0
			|| disk.name.compare(0, 4, "zram") == 0)
			sawLoop = true;
		if (disk.bootDisk || disk.path == boot)
			sawBoot = true;
		for (const BlockNode& child : disk.children) {
			if (child.path == boot)
				sawBoot = true;
		}
		std::cerr << "disk " << disk.path << " size " << disk.size
			<< " table " << disk.tableKind << " children " << disk.children.size()
			<< " boot " << disk.bootDisk << "\n";
	}
	Expect(sawBoot, "scan includes the boot disk");
	Expect(!sawLoop, "scan omits loop, dm, and zram");

	BlockNode bootNode;
	Expect(Listed(nodes, boot, &bootNode), "boot node is in the scan");
	int formatBoot = catalog.Format(bootNode, "EXT4 File System", "nope");
	Expect(formatBoot == EPERM, "format of the boot partition is refused");
	int tableBoot = catalog.CreateTable(bootNode, "GUID Partition Map");
	Expect(tableBoot == EPERM, "repartition of the boot disk is refused");
	std::string mounts = Slurp("/proc/self/mountinfo");
	Expect(mounts.find(" / /") != std::string::npos || mounts.find(" / ") != std::string::npos,
		"root is still mounted");

	int unmountBoot = catalog.Unmount(bootNode, false);
	Expect(unmountBoot == EPERM, "unmount of the boot volume is refused");

	char imageName[] = "/tmp/kanso-disk-XXXXXX";
	int imageFd = mkstemp(imageName);
	Expect(imageFd >= 0, "temp image");
	if (imageFd < 0)
		return 1;
	Expect(ftruncate(imageFd, 64 * 1024 * 1024) == 0, "truncate image");
	close(imageFd);
	std::string image = imageName;

	int32_t id = catalog.RegisterFile(image);
	Expect(id > 0, "register file image");
	nodes = catalog.Scan();
	BlockNode imageNode;
	bool foundImage = false;
	for (const BlockNode& node : nodes) {
		if (node.isFile && node.path == image) {
			imageNode = node;
			foundImage = true;
		}
	}
	Expect(foundImage, "scan lists the file image");
	Expect(!catalog.WriteProtected(image), "a file image is not the boot disk");

	int table = catalog.CreateTable(imageNode, "GUID Partition Map");
	Expect(table == 0, "gpt label on the file image");
	nodes = catalog.Scan();
	foundImage = false;
	for (const BlockNode& node : nodes) {
		if (node.isFile && node.path == image) {
			imageNode = node;
			foundImage = true;
		}
	}
	Expect(foundImage && imageNode.hasTable && imageNode.tableKind == "gpt",
		"scan sees the gpt label");
	auto free = catalog.Free(imageNode);
	Expect(!free.empty(), "empty gpt has partitionable space");
	if (!free.empty()) {
		std::cerr << "free " << free[0].first << " +" << free[0].second << "\n";
		int created = catalog.CreatePartition(imageNode, free[0].first,
			free[0].second / 2, "ext4", "Data");
		Expect(created == 0, "create a partition on the file image");
	}

	nodes = catalog.Scan();
	BlockNode part;
	bool foundPart = false;
	for (const BlockNode& node : nodes) {
		if (node.path == image && !node.children.empty()) {
			part = node.children[0];
			foundPart = true;
		}
	}
	Expect(foundPart, "scan sees the new partition");
	if (foundPart) {
		int formatted = catalog.Format(part, "EXT4 File System", "KansoTest");
		Expect(formatted == 0, "format the file partition ext4");
		nodes = catalog.Scan();
		for (const BlockNode& node : nodes) {
			if (node.path != image)
				continue;
			for (const BlockNode& child : node.children) {
				if (child.offset == part.offset) {
					part = child;
					std::cerr << "formatted fs " << part.fsLinux
						<< " label " << part.label << "\n";
				}
			}
		}
		Expect(part.fsLinux == "ext4", "blkid sees ext4");
		Expect(part.label == "KansoTest", "volume label was written");
		int mounted = catalog.Mount(part);
		Expect(mounted != 0, "file mount returns a real errno without a loop device");
		std::cerr << "mount errno " << mounted << "\n";
		int removed = catalog.DeletePartition(imageNode, part.partNumber);
		Expect(removed == 0, "delete the file partition");
	}

	int whole = catalog.Format(imageNode, "FAT32 File System", "KANSO");
	// The image still has a gpt label. Formatting the raw file is allowed
	// and replaces the bytes mkfs writes at offset 0. parted may still
	// see a damaged table afterwards. A fresh file is cleaner.
	(void)whole;
	unlink(image.c_str());

	char fatName[] = "/tmp/kanso-fat-XXXXXX";
	int fatFd = mkstemp(fatName);
	Expect(fatFd >= 0, "fat image");
	if (fatFd >= 0) {
		Expect(ftruncate(fatFd, 32 * 1024 * 1024) == 0, "truncate fat");
		close(fatFd);
		int32_t fatId = catalog.RegisterFile(fatName);
		Expect(fatId > 0, "register fat image");
		BlockNode fat;
		for (const BlockNode& node : catalog.Scan()) {
			if (node.path == fatName)
				fat = node;
		}
		int fatFmt = catalog.Format(fat, "FAT32 File System", "KANSO");
		Expect(fatFmt == 0, "format a file as fat32");
		for (const BlockNode& node : catalog.Scan()) {
			if (node.path == fatName) {
				std::cerr << "fat fs " << node.fsLinux << " label " << node.label << "\n";
				Expect(node.fsLinux == "vfat", "blkid sees vfat");
			}
		}
		catalog.UnregisterFile(fatName);
		unlink(fatName);
	}

	catalog.UnregisterFile(image);
	std::string still = Slurp("/proc/self/mountinfo");
	Expect(still.find(boot) != std::string::npos || still.find(" / ") != std::string::npos,
		"boot volume stayed mounted");

	if (gFailed != 0) {
		std::cerr << gFailed << " failed\n";
		return 1;
	}
	std::cerr << "ok\n";
	return 0;
}
