// Linux block devices for DriveSetup. Scan uses sysfs and mountinfo.
// Partition and format call parted and mkfs. The boot disk is never
// passed to those tools.
#ifndef KANSO_LINUX_DISK_H
#define KANSO_LINUX_DISK_H

#include <cstdint>
#include <string>
#include <utility>
#include <vector>

namespace kanso {
namespace disk {

struct BlockNode {
	int32_t id = -1;
	std::string path;
	std::string name;
	std::string partName;
	std::string model;
	std::string label;
	std::string fsLinux;
	std::string tableKind;
	std::string mountPoint;
	int64_t offset = 0;
	int64_t size = 0;
	uint32_t blockSize = 512;
	int partNumber = 0;
	bool isDevice = false;
	bool isFile = false;
	bool readOnly = false;
	bool removable = false;
	bool optical = false;
	bool hasMedia = false;
	bool mounted = false;
	bool hasTable = false;
	bool bootPartition = false;
	bool bootDisk = false;
	std::vector<BlockNode> children;
};

struct DiskSystemDesc {
	std::string name;
	std::string shortName;
	std::string pretty;
	bool fileSystem = false;
	bool initializing = false;
	bool creatingChild = false;
	bool deletingChild = false;
	bool settingName = false;
	bool contentName = false;
	bool writing = false;
};

// Positive errno on failure, 0 on success. RegisterFile returns a
// positive id, or a negative errno.
class BlockCatalog {
public:
	static BlockCatalog& Get();

	std::vector<BlockNode> Scan();
	std::vector<DiskSystemDesc> Systems() const;

	int32_t RegisterFile(const std::string& path);
	int UnregisterFile(const std::string& path);
	int UnregisterFile(int32_t id);

	bool WriteProtected(const std::string& path);
	bool UnmountProtected(const std::string& path, const std::string& point);
	std::string BootPartition();

	int Mount(const BlockNode& node);
	int Unmount(const BlockNode& node, bool force);
	// True once after Mount fell back to read-only for a dirty ntfs3 or
	// exfat volume. Cleared when read.
	bool TakeDirtyReadOnly(const std::string& path);
	int Eject(const BlockNode& node);

	int Format(const BlockNode& node, const std::string& pretty,
		const std::string& label);
	// The sentence from the last disk-tool failure. Empty when the last
	// tool finished. Drive Setup shows this instead of a status number.
	std::string LastFailure() const;
	// One ext4 partition covering an empty disk. message is what to show.
	int SetupRecommended(const std::string& path, const std::string& label,
		std::string* message);
	int CreateTable(const BlockNode& node, const std::string& pretty);
	int CreatePartition(const BlockNode& parent, int64_t start, int64_t size,
		const std::string& partedType, const std::string& name);
	int DeletePartition(const BlockNode& parent, int number);
	int RenamePartition(const BlockNode& parent, int number,
		const std::string& name);
	// minimum is the smallest aligned size. filesystem is true when the
	// contents themselves can be resized (ext or NTFS).
	int MinimumSize(const BlockNode& node, int64_t* minimum, bool* filesystem);
	int Resize(const BlockNode& parent, const BlockNode& child, int64_t newSize);

	std::vector<std::pair<int64_t, int64_t>> Free(const BlockNode& node) const;
	std::string PrettyForFs(const std::string& linuxType) const;
	std::string PrettyForTable(const std::string& kind) const;

private:
	BlockCatalog() = default;

	int32_t IdFor(const std::string& key);
	int RefuseWrite(const std::string& path);
};

}  // namespace disk
}  // namespace kanso

#endif
