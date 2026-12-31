// BDiskDevice over the Linux block catalog. Jobs stay on the device
// object until CommitModifications. The boot disk is refused by the
// catalog before parted or mkfs runs.

#include "linux/LinuxDisk.h"

#include <DiskDevice.h>
#include <DiskDeviceRoster.h>
#include <DiskDeviceTypes.h>
#include <DiskDeviceVisitor.h>
#include <DiskSystem.h>
#include <Errors.h>
#include <PartitionParameterEditor.h>
#include <PartitioningInfo.h>
#include <Path.h>
#include <Variant.h>
#include <Volume.h>
#include <fs_volume.h>

#include <sys/inotify.h>
#include <sys/stat.h>

#include <poll.h>
#include <pthread.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <utility>
#include <vector>

using kanso::disk::BlockCatalog;
using kanso::disk::BlockNode;
using kanso::disk::DiskSystemDesc;

namespace {

constexpr int64_t kMiB = 1024 * 1024;
constexpr int64_t kMinPart = 8 * kMiB;

status_t
FromErrno(int err)
{
	if (err == 0)
		return B_OK;
	if (err < 0)
		return err;
	return B_FROM_POSIX_ERROR(err);
}

bool
Mountable(const std::string& fs)
{
	return fs == "ext2" || fs == "ext3" || fs == "ext4" || fs == "vfat"
		|| fs == "fat" || fs == "msdos" || fs == "ntfs" || fs == "ntfs3"
		|| fs == "iso9660" || fs == "udf" || fs == "btrfs" || fs == "exfat"
		|| fs == "xfs";
}

int64_t
AlignUp(int64_t value)
{
	return (value + kMiB - 1) & ~(kMiB - 1);
}

int64_t
AlignDown(int64_t value)
{
	return value & ~(kMiB - 1);
}

std::string
PartedType(const char* type)
{
	std::string pretty = type == NULL ? std::string() : type;
	if (pretty.empty() || pretty == kPartitionTypeEXT4)
		return "ext4";
	if (pretty == kPartitionTypeEXT2 || pretty == "ext2")
		return "ext2";
	if (pretty == kPartitionTypeEXT3 || pretty == "ext3")
		return "ext3";
	if (pretty == kPartitionTypeFAT32 || pretty == "vfat" || pretty == "fat32")
		return "fat32";
	if (pretty == kPartitionTypeNTFS || pretty == "ntfs")
		return "ntfs";
	return pretty;
}

void
CleanName(BString* name, int32 maxLen)
{
	if (name == NULL)
		return;
	BString cleaned;
	const char* text = name->String();
	for (int32 i = 0; text[i] != '\0' && cleaned.Length() < maxLen; i++) {
		unsigned char c = static_cast<unsigned char>(text[i]);
		if (c < 0x20 || c == '/' || c == '"' || c == ':')
			continue;
		cleaned.Append(static_cast<char>(c), 1);
	}
	name->SetTo(cleaned);
}

const DiskSystemDesc*
FindSystem(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return NULL;
	static std::vector<DiskSystemDesc> cache;
	cache = BlockCatalog::Get().Systems();
	for (const DiskSystemDesc& desc : cache) {
		if (desc.pretty == name || desc.name == name || desc.shortName == name)
			return &desc;
	}
	return NULL;
}

const BlockNode*
FindById(const std::vector<BlockNode>& disks, int32_t id, const BlockNode** root)
{
	for (const BlockNode& disk : disks) {
		if (disk.id == id) {
			if (root != NULL)
				*root = &disk;
			return &disk;
		}
		for (const BlockNode& child : disk.children) {
			if (child.id == id) {
				if (root != NULL)
					*root = &disk;
				return &child;
			}
		}
	}
	return NULL;
}

struct DiskJob {
	enum Kind { Format, Table, Create, Delete, Rename, Resize };
	Kind kind = Format;
	std::string path;
	std::string childPath;
	std::string pretty;
	std::string name;
	std::string partedType;
	std::string tableKind;
	std::string fsLinux;
	int64_t offset = 0;
	int64_t size = 0;
	int64_t start = 0;
	int64_t childSize = 0;
	int64_t newSize = 0;
	int64_t parentSize = 0;
	int partNumber = 0;
	bool isFile = false;
	bool isDevice = false;
};

int
RunJob(const DiskJob& job)
{
	BlockCatalog& catalog = BlockCatalog::Get();
	BlockNode node;
	node.path = job.path;
	node.offset = job.offset;
	node.size = job.size;
	node.isFile = job.isFile;
	node.isDevice = job.isDevice;
	node.tableKind = job.tableKind;
	node.hasTable = !job.tableKind.empty();
	node.partNumber = job.partNumber;
	node.hasMedia = true;
	switch (job.kind) {
		case DiskJob::Format:
			return catalog.Format(node, job.pretty, job.name);
		case DiskJob::Table:
			return catalog.CreateTable(node, job.pretty);
		case DiskJob::Create:
			node.hasTable = true;
			return catalog.CreatePartition(node, job.start, job.childSize,
				job.partedType, job.name);
		case DiskJob::Delete:
			return catalog.DeletePartition(node, job.partNumber);
		case DiskJob::Rename:
			return catalog.RenamePartition(node, job.partNumber, job.name);
		case DiskJob::Resize: {
			BlockNode parent;
			parent.path = job.path;
			parent.size = job.parentSize;
			parent.tableKind = job.tableKind;
			parent.hasTable = !job.tableKind.empty();
			parent.isFile = job.isFile;
			parent.hasMedia = true;
			BlockNode child;
			child.path = job.childPath.empty() ? job.path : job.childPath;
			child.offset = job.offset;
			child.size = job.size;
			child.isFile = job.isFile;
			child.fsLinux = job.fsLinux;
			child.partNumber = job.partNumber;
			child.hasMedia = true;
			return catalog.Resize(parent, child, job.newSize);
		}
	}
	return EINVAL;
}

bool
DiskEvent(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	return strncmp(name, "sd", 2) == 0 || strncmp(name, "nvme", 4) == 0
		|| strncmp(name, "mmcblk", 6) == 0 || strncmp(name, "sr", 2) == 0
		|| strncmp(name, "vd", 2) == 0 || strncmp(name, "hd", 2) == 0
		|| strncmp(name, "xvd", 3) == 0 || strncmp(name, "loop", 4) == 0;
}

struct WatchState {
	std::mutex mu;
	std::vector<BMessenger> targets;
	pthread_t thread;
	bool started = false;
};

WatchState&
Watch()
{
	static WatchState state;
	return state;
}

void
NotifyWatchers()
{
	std::vector<BMessenger> copy;
	{
		std::lock_guard<std::mutex> guard(Watch().mu);
		copy = Watch().targets;
	}
	for (BMessenger& target : copy) {
		BMessage message(B_DEVICE_UPDATE);
		target.SendMessage(&message);
	}
}

// Returns the inotify descriptor, or a negative error.
int
OpenWatch()
{
	int fd = inotify_init1(IN_CLOEXEC);
	if (fd < 0) {
		int error = errno;
		fprintf(stderr, "disk: inotify init failed: %s\n", strerror(error));
		return B_FROM_POSIX_ERROR(error);
	}
	int block = inotify_add_watch(fd, "/sys/class/block",
		IN_CREATE | IN_DELETE | IN_ATTRIB | IN_MOVE);
	int dev = inotify_add_watch(fd, "/dev", IN_CREATE | IN_DELETE | IN_ATTRIB);
	if (block < 0 && dev < 0) {
		int error = errno;
		fprintf(stderr, "disk: inotify watch failed: %s\n", strerror(error));
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}
	return fd;
}

void*
WatchThread(void* data)
{
	int fd = static_cast<int>(reinterpret_cast<intptr_t>(data));
	char buf[4096];
	bool pending = false;
	while (true) {
		pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int rc = poll(&pfd, 1, pending ? 200 : 1000);
		if (rc < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (rc == 0) {
			if (pending) {
				pending = false;
				NotifyWatchers();
			}
			continue;
		}
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			break;
		}
		ssize_t at = 0;
		while (at < n) {
			inotify_event* event = reinterpret_cast<inotify_event*>(buf + at);
			if (event->len > 0 && DiskEvent(event->name))
				pending = true;
			at += sizeof(inotify_event) + event->len;
		}
	}
	{
		// The next StartWatching() starts a new thread.
		std::lock_guard<std::mutex> guard(Watch().mu);
		Watch().started = false;
	}
	close(fd);
	return NULL;
}

BPartition*
Walk(BPartition* part, BDiskDeviceVisitor* visitor, int32 level)
{
	bool stop = false;
	if (level == 0) {
		BDiskDevice* device = dynamic_cast<BDiskDevice*>(part);
		if (device != NULL)
			stop = visitor->Visit(device);
		else
			stop = visitor->Visit(part, level);
	} else
		stop = visitor->Visit(part, level);
	if (stop)
		return part;
	for (int32 i = 0; i < part->CountChildren(); i++) {
		if (BPartition* hit = Walk(part->ChildAt(i), visitor, level + 1))
			return hit;
	}
	return NULL;
}

}  // namespace


struct BPartition::State {
	int32 id = -1;
	int32 index = 0;
	std::string path;
	std::string name;
	std::string partName;
	std::string model;
	std::string label;
	std::string fsLinux;
	std::string tableKind;
	std::string mountPoint;
	std::string type;
	std::string contentType;
	int64_t offset = 0;
	int64_t size = 0;
	uint32 blockSize = 512;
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
	std::vector<BPartition*> children;
};

struct BDiskDevice::JobList {
	std::vector<DiskJob> items;
};


class DiskDeviceBuilder {
public:
	static void Describe(BPartition::State* state)
	{
		BlockCatalog& catalog = BlockCatalog::Get();
		if (state->hasTable)
			state->type = catalog.PrettyForTable(state->tableKind);
		else if (!state->fsLinux.empty())
			state->type = catalog.PrettyForFs(state->fsLinux);
		else if (state->isDevice) {
			if (state->optical)
				state->type = kDeviceTypeOptical;
			else if (state->isFile)
				state->type = "File";
			else
				state->type = kDeviceTypeHardDisk;
		} else
			state->type = kPartitionTypeUnrecognized;
		if (!state->fsLinux.empty())
			state->contentType = catalog.PrettyForFs(state->fsLinux);
	}

	static void Clear(BPartition* part)
	{
		if (part->fState == NULL)
			return;
		std::vector<BPartition*> children;
		children.swap(part->fState->children);
		delete part->fState;
		part->fState = NULL;
		for (BPartition* child : children)
			delete child;
	}

	static void Fill(BPartition* part, const BlockNode& node, BDiskDevice* device,
		BPartition* parent, int32 index)
	{
		Clear(part);
		part->fDevice = device;
		part->fParent = parent;
		part->fState = new BPartition::State;
		BPartition::State* state = part->fState;
		state->id = node.id;
		state->index = index;
		state->path = node.path;
		state->name = node.name;
		state->partName = node.partName;
		state->model = node.model;
		state->label = node.label;
		state->fsLinux = node.fsLinux;
		state->tableKind = node.tableKind;
		state->mountPoint = node.mountPoint;
		state->offset = node.offset;
		state->size = node.size;
		state->blockSize = node.blockSize == 0 ? 512 : node.blockSize;
		state->partNumber = node.partNumber;
		state->isDevice = node.isDevice;
		state->isFile = node.isFile;
		state->readOnly = node.readOnly;
		state->removable = node.removable;
		state->optical = node.optical;
		state->hasMedia = node.hasMedia;
		state->mounted = node.mounted;
		state->hasTable = node.hasTable;
		state->bootPartition = node.bootPartition;
		state->bootDisk = node.bootDisk;
		Describe(state);
		for (size_t i = 0; i < node.children.size(); i++) {
			BPartition* child = new BPartition();
			Fill(child, node.children[i], device, part, static_cast<int32>(i));
			state->children.push_back(child);
		}
	}

	static BlockNode Snapshot(const BPartition* part)
	{
		BlockNode node;
		const BPartition::State* state = part->fState;
		if (state == NULL)
			return node;
		node.id = state->id;
		node.path = state->path;
		node.name = state->name;
		node.partName = state->partName;
		node.model = state->model;
		node.label = state->label;
		node.fsLinux = state->fsLinux;
		node.tableKind = state->tableKind;
		node.mountPoint = state->mountPoint;
		node.offset = state->offset;
		node.size = state->size;
		node.blockSize = state->blockSize;
		node.partNumber = state->partNumber;
		node.isDevice = state->isDevice;
		node.isFile = state->isFile;
		node.readOnly = state->readOnly;
		node.removable = state->removable;
		node.optical = state->optical;
		node.hasMedia = state->hasMedia;
		node.mounted = state->mounted;
		node.hasTable = state->hasTable;
		node.bootPartition = state->bootPartition;
		node.bootDisk = state->bootDisk;
		for (BPartition* child : state->children)
			node.children.push_back(Snapshot(child));
		return node;
	}
};


const char* kDeviceTypeFloppyDisk = "Floppy Disk Media";
const char* kDeviceTypeHardDisk = "Hard Disk Media";
const char* kDeviceTypeOptical = "Optical Media";
const char* kPartitionTypeUnrecognized = "Unrecognized";
const char* kPartitionTypeMultisession = "Multisession Storage Device";
const char* kPartitionTypeAudioSession = "Audio Session";
const char* kPartitionTypeDataSession = "Data Session";
const char* kPartitionTypeAmiga = "Amiga Partition Map";
const char* kPartitionTypeApple = "Apple Partition Map";
const char* kPartitionTypeEFI = "GUID Partition Map";
const char* kPartitionTypeIntel = "Intel Partition Map";
const char* kPartitionTypeIntelExtended = "Intel Extended Partition";
const char* kPartitionTypeVMDK = "VMDK Partition";
const char* kPartitionTypeAmigaFFS = "AmigaFFS File System";
const char* kPartitionTypeBFS = "Be File System";
const char* kPartitionTypeBTRFS = "Btrfs File System";
const char* kPartitionTypeEXFAT = "exFAT File System";
const char* kPartitionTypeEXT2 = "EXT2 File System";
const char* kPartitionTypeEXT3 = "EXT3 File System";
const char* kPartitionTypeEXT4 = "EXT4 File System";
const char* kPartitionTypeFAT12 = "FAT12 File System";
const char* kPartitionTypeFAT16 = "FAT16 File System";
const char* kPartitionTypeFAT32 = "FAT32 File System";
const char* kPartitionTypeHFS = "HFS File System";
const char* kPartitionTypeHFSPlus = "HFS+ File System";
const char* kPartitionTypeISO9660 = "ISO9660 File System";
const char* kPartitionTypeNTFS = "NTFS File System";
const char* kPartitionTypeReiser = "Reiser File System";
const char* kPartitionTypeUDF = "UDF File System";


BPartition::BPartition()
	:
	fDevice(NULL),
	fParent(NULL),
	fState(NULL)
{
}


BPartition::~BPartition()
{
	DiskDeviceBuilder::Clear(this);
}


off_t
BPartition::Offset() const
{
	if (fState == NULL || fState->isDevice)
		return 0;
	return fState->offset;
}


off_t
BPartition::Size() const
{
	return fState == NULL ? 0 : fState->size;
}


off_t
BPartition::ContentSize() const
{
	if (fState == NULL || !Mountable(fState->fsLinux))
		return 0;
	return fState->size;
}


uint32
BPartition::BlockSize() const
{
	if (fState == NULL || fState->blockSize == 0)
		return 512;
	return fState->blockSize;
}


uint32
BPartition::PhysicalBlockSize() const
{
	return BlockSize();
}


int32
BPartition::Index() const
{
	return fState == NULL ? 0 : fState->index;
}


uint32
BPartition::Status() const
{
	if (fState == NULL)
		return B_PARTITION_UNRECOGNIZED;
	if (fState->hasTable || Mountable(fState->fsLinux) || fState->isDevice)
		return B_PARTITION_VALID;
	if (fState->fsLinux.empty())
		return B_PARTITION_UNINITIALIZED;
	return B_PARTITION_UNRECOGNIZED;
}


bool
BPartition::ContainsFileSystem() const
{
	return fState != NULL && Mountable(fState->fsLinux);
}


bool
BPartition::ContainsPartitioningSystem() const
{
	return fState != NULL && fState->hasTable;
}


bool
BPartition::IsDevice() const
{
	return fState != NULL && fState->isDevice;
}


bool
BPartition::IsReadOnly() const
{
	if (fState == NULL)
		return true;
	return fState->readOnly || fState->bootDisk || fState->bootPartition;
}


bool
BPartition::IsMounted() const
{
	return fState != NULL && fState->mounted;
}


bool
BPartition::IsBusy() const
{
	return false;
}


uint32
BPartition::Flags() const
{
	uint32 flags = 0;
	if (IsDevice())
		flags |= B_PARTITION_IS_DEVICE;
	if (ContainsFileSystem())
		flags |= B_PARTITION_FILE_SYSTEM;
	if (ContainsPartitioningSystem())
		flags |= B_PARTITION_PARTITIONING_SYSTEM;
	if (IsReadOnly())
		flags |= B_PARTITION_READ_ONLY;
	if (IsMounted())
		flags |= B_PARTITION_MOUNTED;
	return flags;
}


const char*
BPartition::Name() const
{
	if (fState == NULL)
		return "";
	if (!fState->partName.empty())
		return fState->partName.c_str();
	if (fState->isDevice && !fState->model.empty())
		return fState->model.c_str();
	if (!fState->name.empty())
		return fState->name.c_str();
	return "";
}


BString
BPartition::ContentName() const
{
	if (fState == NULL)
		return BString();
	return BString(fState->label.c_str());
}


const char*
BPartition::RawContentName() const
{
	if (fState == NULL || fState->label.empty())
		return "";
	return fState->label.c_str();
}


const char*
BPartition::Type() const
{
	if (fState == NULL || fState->type.empty())
		return "";
	return fState->type.c_str();
}


const char*
BPartition::ContentType() const
{
	if (fState == NULL || fState->contentType.empty())
		return "";
	return fState->contentType.c_str();
}


partition_id
BPartition::ID() const
{
	return fState == NULL ? -1 : fState->id;
}


const char*
BPartition::Parameters() const
{
	return NULL;
}


const char*
BPartition::ContentParameters() const
{
	return NULL;
}


status_t
BPartition::GetDiskSystem(BDiskSystem* diskSystem) const
{
	if (diskSystem == NULL)
		return B_BAD_VALUE;
	const char* name = ContainsPartitioningSystem() ? Type() : ContentType();
	return BDiskDeviceRoster().GetDiskSystem(diskSystem, name);
}


status_t
BPartition::GetPath(BPath* path) const
{
	if (path == NULL)
		return B_BAD_VALUE;
	if (fState == NULL || fState->path.empty())
		return B_ENTRY_NOT_FOUND;
	return path->SetTo(fState->path.c_str());
}


status_t
BPartition::GetVolume(BVolume* volume) const
{
	if (volume == NULL)
		return B_BAD_VALUE;
	volume->Unset();
	if (fState == NULL || !fState->mounted || fState->mountPoint.empty())
		return B_ENTRY_NOT_FOUND;
	struct stat st;
	if (stat(fState->mountPoint.c_str(), &st) != 0)
		return B_FROM_POSIX_ERROR(errno);
	return volume->SetTo(st.st_dev);
}


status_t
BPartition::GetIcon(BBitmap*, icon_size) const
{
	return B_NOT_SUPPORTED;
}


status_t
BPartition::GetIcon(uint8**, size_t*, type_code*) const
{
	return B_NOT_SUPPORTED;
}


status_t
BPartition::GetMountPoint(BPath* mountPoint) const
{
	if (mountPoint == NULL)
		return B_BAD_VALUE;
	if (fState == NULL || !fState->mounted || fState->mountPoint.empty())
		return B_ENTRY_NOT_FOUND;
	return mountPoint->SetTo(fState->mountPoint.c_str());
}


status_t
BPartition::Mount(const char*, uint32, const char*)
{
	if (fState == NULL)
		return B_NO_INIT;
	if (fState->mounted)
		return B_OK;
	int err = BlockCatalog::Get().Mount(DiskDeviceBuilder::Snapshot(this));
	if (err != 0)
		return FromErrno(err);
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	const BlockNode* root = NULL;
	const BlockNode* node = FindById(disks, fState->id, &root);
	if (node != NULL) {
		fState->mounted = node->mounted;
		fState->mountPoint = node->mountPoint;
	}
	return B_OK;
}


status_t
BPartition::Unmount(uint32 unmountFlags)
{
	if (fState == NULL)
		return B_NO_INIT;
	if (!fState->mounted && fState->mountPoint.empty())
		return B_BAD_VALUE;
	bool force = (unmountFlags & B_FORCE_UNMOUNT) != 0;
	int err = BlockCatalog::Get().Unmount(DiskDeviceBuilder::Snapshot(this), force);
	if (err != 0)
		return FromErrno(err);
	fState->mounted = false;
	fState->mountPoint.clear();
	return B_OK;
}


BDiskDevice*
BPartition::Device() const
{
	return fDevice;
}


BPartition*
BPartition::Parent() const
{
	return fParent;
}


BPartition*
BPartition::ChildAt(int32 index) const
{
	if (fState == NULL || index < 0
		|| index >= static_cast<int32>(fState->children.size()))
		return NULL;
	return fState->children[static_cast<size_t>(index)];
}


int32
BPartition::CountChildren() const
{
	if (fState == NULL)
		return 0;
	return static_cast<int32>(fState->children.size());
}


int32
BPartition::CountDescendants() const
{
	int32 count = 0;
	for (int32 i = 0; i < CountChildren(); i++) {
		count++;
		count += ChildAt(i)->CountDescendants();
	}
	return count;
}


BPartition*
BPartition::FindDescendant(partition_id id) const
{
	if (fState != NULL && fState->id == id)
		return const_cast<BPartition*>(this);
	for (int32 i = 0; i < CountChildren(); i++) {
		if (BPartition* found = ChildAt(i)->FindDescendant(id))
			return found;
	}
	return NULL;
}


status_t
BPartition::GetPartitioningInfo(BPartitioningInfo* info) const
{
	if (info == NULL)
		return B_BAD_VALUE;
	if (fState == NULL)
		return B_NO_INIT;
	info->Unset();
	info->fPartitionID = fState->id;
	if (!fState->hasTable)
		return B_OK;
	std::vector<std::pair<int64_t, int64_t>> spaces
		= BlockCatalog::Get().Free(DiskDeviceBuilder::Snapshot(this));
	for (const std::pair<int64_t, int64_t>& space : spaces)
		info->_Add(space.first, space.second);
	return B_OK;
}


BPartition*
BPartition::VisitEachChild(BDiskDeviceVisitor* visitor) const
{
	if (visitor == NULL)
		return NULL;
	int32 level = _Level();
	for (int32 i = 0; i < CountChildren(); i++) {
		BPartition* child = ChildAt(i);
		if (visitor->Visit(child, level + 1))
			return child;
	}
	return NULL;
}


BPartition*
BPartition::VisitEachDescendant(BDiskDeviceVisitor* visitor) const
{
	if (visitor == NULL)
		return NULL;
	return Walk(const_cast<BPartition*>(this), visitor, _Level());
}


bool
BPartition::CanDefragment(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


status_t
BPartition::Defragment() const
{
	return B_NOT_SUPPORTED;
}


bool
BPartition::CanRepair(bool, bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


status_t
BPartition::Repair(bool) const
{
	return B_NOT_SUPPORTED;
}


bool
BPartition::CanResize(bool* canResizeContents, bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	off_t minimum = 0;
	off_t maximum = 0;
	bool contents = false;
	status_t status = _ResizeLimits(&minimum, &maximum, &contents);
	if (canResizeContents != NULL)
		*canResizeContents = status == B_OK && contents;
	return status == B_OK;
}


status_t
BPartition::GetResizeLimits(off_t* minimum, off_t* maximum) const
{
	if (minimum == NULL || maximum == NULL)
		return B_BAD_VALUE;
	return _ResizeLimits(minimum, maximum, NULL);
}


status_t
BPartition::ValidateResize(off_t* size) const
{
	if (size == NULL)
		return B_BAD_VALUE;
	off_t minimum = 0;
	off_t maximum = 0;
	status_t status = _ResizeLimits(&minimum, &maximum, NULL);
	if (status != B_OK)
		return status;
	if (fState != NULL && *size == fState->size)
		return B_OK;
	int64_t aligned = AlignDown(*size);
	if (aligned < minimum)
		aligned = minimum;
	if (aligned > maximum)
		aligned = maximum;
	if (aligned < minimum || aligned > maximum || aligned < kMinPart)
		return B_BAD_VALUE;
	*size = aligned;
	return B_OK;
}


status_t
BPartition::Resize(off_t size)
{
	if (!_Prepared())
		return B_NO_INIT;
	if (fParent == NULL || fParent->fState == NULL || fState == NULL)
		return B_ERROR;
	status_t status = ValidateResize(&size);
	if (status != B_OK)
		return status;
	if (size == fState->size)
		return B_OK;
	DiskJob job;
	job.kind = DiskJob::Resize;
	job.path = fParent->fState->path;
	job.childPath = fState->path;
	job.offset = fState->offset;
	job.size = fState->size;
	job.newSize = size;
	job.parentSize = fParent->fState->size;
	job.partNumber = fState->partNumber;
	job.tableKind = fParent->fState->tableKind;
	job.fsLinux = fState->fsLinux;
	job.isFile = fState->isFile;
	_Root()->fJobs->items.push_back(job);
	return B_OK;
}


status_t
BPartition::_ResizeLimits(off_t* minimum, off_t* maximum, bool* contents) const
{
	if (minimum != NULL)
		*minimum = 0;
	if (maximum != NULL)
		*maximum = 0;
	if (contents != NULL)
		*contents = false;
	if (fState == NULL || fParent == NULL || fParent->fState == NULL)
		return B_NOT_ALLOWED;
	if (fState->isDevice || fState->partNumber <= 0 || fState->mounted)
		return B_NOT_ALLOWED;
	if (IsReadOnly() || !fState->hasMedia || !fParent->fState->hasTable)
		return B_NOT_ALLOWED;
	if (BlockCatalog::Get().WriteProtected(fParent->fState->path))
		return B_NOT_ALLOWED;

	bool hasFilesystem = false;
	int64_t minBytes = 0;
	int err = BlockCatalog::Get().MinimumSize(DiskDeviceBuilder::Snapshot(this),
		&minBytes, &hasFilesystem);
	if (err != 0)
		return FromErrno(err);
	if (minBytes < kMinPart)
		minBytes = kMinPart;
	minBytes = AlignUp(minBytes);

	const State* parent = fParent->fState;
	int64_t usable = parent->tableKind == "gpt" ? parent->size - kMiB : parent->size;
	int64_t next = usable;
	for (BPartition* sibling : parent->children) {
		if (sibling == NULL || sibling->fState == NULL || sibling == this)
			continue;
		int64_t start = sibling->fState->offset;
		if (start >= fState->offset + fState->size && start < next)
			next = start;
	}
	int64_t maxBytes = AlignDown(next - fState->offset);
	if (maxBytes < minBytes)
		return B_NOT_ALLOWED;
	bool room = maxBytes >= fState->size + kMiB
		|| fState->size >= minBytes + kMiB;
	if (!room)
		return B_NOT_ALLOWED;
	if (minimum != NULL)
		*minimum = minBytes;
	if (maximum != NULL)
		*maximum = maxBytes;
	if (contents != NULL)
		*contents = hasFilesystem;
	return B_OK;
}


bool
BPartition::CanMove() const
{
	return false;
}


status_t
BPartition::ValidateMove(off_t*) const
{
	return B_NOT_SUPPORTED;
}


status_t
BPartition::Move(off_t)
{
	return B_NOT_SUPPORTED;
}


bool
BPartition::CanSetName() const
{
	if (fState == NULL || fState->isDevice || fParent == NULL
		|| fParent->fState == NULL)
		return false;
	if (IsReadOnly())
		return false;
	if (BlockCatalog::Get().WriteProtected(fState->path))
		return false;
	return fParent->fState->tableKind == "gpt";
}


status_t
BPartition::ValidateSetName(BString* name) const
{
	if (!CanSetName())
		return B_NOT_ALLOWED;
	if (name == NULL)
		return B_BAD_VALUE;
	CleanName(name, 36);
	if (name->IsEmpty())
		return B_BAD_VALUE;
	return B_OK;
}


status_t
BPartition::SetName(const char* name)
{
	if (!_Prepared())
		return B_NO_INIT;
	BString cleaned(name);
	status_t status = ValidateSetName(&cleaned);
	if (status != B_OK)
		return status;
	if (fParent == NULL || fParent->fState == NULL)
		return B_BAD_VALUE;
	DiskJob job;
	job.kind = DiskJob::Rename;
	job.path = fParent->fState->path;
	job.partNumber = fState->partNumber;
	job.name = cleaned.String();
	_Root()->fJobs->items.push_back(job);
	return B_OK;
}


bool
BPartition::CanSetContentName(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


status_t
BPartition::ValidateSetContentName(BString*) const
{
	return B_NOT_SUPPORTED;
}


status_t
BPartition::SetContentName(const char*)
{
	return B_NOT_SUPPORTED;
}


bool
BPartition::CanSetType() const
{
	return false;
}


status_t
BPartition::ValidateSetType(const char*) const
{
	return B_NOT_SUPPORTED;
}


status_t
BPartition::SetType(const char*)
{
	return B_NOT_SUPPORTED;
}


bool
BPartition::CanEditParameters() const
{
	return false;
}


status_t
BPartition::GetParameterEditor(B_PARAMETER_EDITOR_TYPE,
	BPartitionParameterEditor** editor)
{
	if (editor != NULL)
		*editor = NULL;
	return B_NOT_SUPPORTED;
}


status_t
BPartition::SetParameters(const char*)
{
	return B_NOT_SUPPORTED;
}


bool
BPartition::CanEditContentParameters(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


status_t
BPartition::SetContentParameters(const char*)
{
	return B_NOT_SUPPORTED;
}


status_t
BPartition::GetNextSupportedType(int32* cookie, BString* type) const
{
	if (fParent == NULL)
		return B_ENTRY_NOT_FOUND;
	return fParent->GetNextSupportedChildType(cookie, type);
}


status_t
BPartition::GetNextSupportedChildType(int32* cookie, BString* type) const
{
	if (cookie == NULL || type == NULL)
		return B_BAD_VALUE;
	if (fState == NULL || !fState->hasTable)
		return B_ENTRY_NOT_FOUND;
	std::vector<DiskSystemDesc> systems = BlockCatalog::Get().Systems();
	int32 seen = 0;
	for (const DiskSystemDesc& sys : systems) {
		if (!sys.fileSystem || !sys.initializing)
			continue;
		if (seen == *cookie) {
			type->SetTo(sys.pretty.c_str());
			*cookie = seen + 1;
			return B_OK;
		}
		seen++;
	}
	return B_ENTRY_NOT_FOUND;
}


bool
BPartition::IsSubSystem(const char*) const
{
	return false;
}


bool
BPartition::CanInitialize(const char* diskSystem) const
{
	if (fState == NULL || diskSystem == NULL || diskSystem[0] == '\0')
		return false;
	if (!fState->hasMedia || IsReadOnly())
		return false;
	if (BlockCatalog::Get().WriteProtected(fState->path))
		return false;
	const DiskSystemDesc* desc = FindSystem(diskSystem);
	if (desc == NULL || !desc->initializing)
		return false;
	if (!desc->fileSystem)
		return fState->isDevice;
	return CountChildren() == 0;
}


status_t
BPartition::ValidateInitialize(const char* diskSystem, BString* name,
	const char*)
{
	if (!CanInitialize(diskSystem))
		return B_NOT_ALLOWED;
	if (name != NULL)
		CleanName(name, 32);
	return B_OK;
}


status_t
BPartition::Initialize(const char* diskSystem, const char* name, const char*)
{
	if (!_Prepared())
		return B_NO_INIT;
	status_t status = ValidateInitialize(diskSystem, NULL, NULL);
	if (status != B_OK)
		return status;
	const DiskSystemDesc* desc = FindSystem(diskSystem);
	if (desc == NULL)
		return B_BAD_VALUE;
	DiskJob job;
	job.kind = desc->fileSystem ? DiskJob::Format : DiskJob::Table;
	job.path = fState->path;
	job.offset = fState->offset;
	job.size = fState->size;
	job.isFile = fState->isFile;
	job.isDevice = fState->isDevice;
	job.pretty = diskSystem;
	job.name = name == NULL ? std::string() : name;
	job.tableKind = fState->tableKind;
	_Root()->fJobs->items.push_back(job);
	return B_OK;
}


status_t
BPartition::Uninitialize()
{
	return B_NOT_SUPPORTED;
}


bool
BPartition::CanCreateChild() const
{
	if (fState == NULL || !fState->hasTable || !fState->hasMedia || IsReadOnly())
		return false;
	return !BlockCatalog::Get().WriteProtected(fState->path);
}


status_t
BPartition::ValidateCreateChild(off_t* start, off_t* size, const char* type,
	BString* name, const char*) const
{
	if (start == NULL || size == NULL)
		return B_BAD_VALUE;
	if (!CanCreateChild())
		return B_NOT_ALLOWED;
	if (type != NULL && type[0] != '\0' && PartedType(type).empty())
		return B_BAD_VALUE;
	std::vector<std::pair<int64_t, int64_t>> gaps
		= BlockCatalog::Get().Free(DiskDeviceBuilder::Snapshot(this));
	int64_t reqStart = *start;
	int64_t reqEnd = reqStart + *size;
	bool inside = false;
	for (const std::pair<int64_t, int64_t>& gap : gaps) {
		if (reqStart >= gap.first && reqEnd <= gap.first + gap.second) {
			inside = true;
			break;
		}
	}
	if (!inside)
		return B_BAD_VALUE;
	int64_t aligned = AlignUp(reqStart);
	int64_t alignedEnd = AlignDown(reqEnd);
	if (alignedEnd - aligned < kMinPart)
		return B_DEVICE_FULL;
	*start = aligned;
	*size = alignedEnd - aligned;
	if (name != NULL)
		CleanName(name, 36);
	return B_OK;
}


status_t
BPartition::CreateChild(off_t start, off_t size, const char* type,
	const char* name, const char* parameters, BPartition** child)
{
	if (child != NULL)
		*child = NULL;
	if (!_Prepared())
		return B_NO_INIT;
	BString cleaned(name == NULL ? "" : name);
	status_t status = ValidateCreateChild(&start, &size, type, &cleaned,
		parameters);
	if (status != B_OK)
		return status;
	DiskJob job;
	job.kind = DiskJob::Create;
	job.path = fState->path;
	job.size = fState->size;
	job.start = start;
	job.childSize = size;
	job.isFile = fState->isFile;
	job.tableKind = fState->tableKind;
	job.partedType = PartedType(type);
	job.name = cleaned.String();
	_Root()->fJobs->items.push_back(job);
	return B_OK;
}


bool
BPartition::CanDeleteChild(int32 index) const
{
	BPartition* child = ChildAt(index);
	if (child == NULL || child->fState == NULL || fState == NULL)
		return false;
	if (!fState->hasTable || child->IsMounted() || child->IsDevice())
		return false;
	if (IsReadOnly() || child->IsReadOnly())
		return false;
	if (child->fState->partNumber <= 0)
		return false;
	return !BlockCatalog::Get().WriteProtected(fState->path);
}


status_t
BPartition::DeleteChild(int32 index)
{
	if (!_Prepared())
		return B_NO_INIT;
	if (!CanDeleteChild(index))
		return B_NOT_ALLOWED;
	BPartition* child = ChildAt(index);
	DiskJob job;
	job.kind = DiskJob::Delete;
	job.path = fState->path;
	job.partNumber = child->fState->partNumber;
	job.tableKind = fState->tableKind;
	_Root()->fJobs->items.push_back(job);
	return B_OK;
}


bool
BPartition::SupportsChildName() const
{
	return fState != NULL && fState->hasTable && fState->tableKind == "gpt";
}


int32
BPartition::_Level() const
{
	int32 level = 0;
	for (const BPartition* ancestor = fParent; ancestor != NULL;
			ancestor = ancestor->fParent)
		level++;
	return level;
}


bool
BPartition::_Prepared() const
{
	return fDevice != NULL && fDevice->fPrepared;
}


BDiskDevice*
BPartition::_Root()
{
	return fDevice;
}


BDiskDevice::BDiskDevice()
	:
	fJobs(new JobList),
	fPrepared(false),
	fInitStatus(B_NO_INIT)
{
	fDevice = this;
}


BDiskDevice::~BDiskDevice()
{
	Unset();
	delete fJobs;
	fJobs = NULL;
}


bool
BDiskDevice::HasMedia() const
{
	return fState != NULL && fState->hasMedia;
}


bool
BDiskDevice::IsRemovableMedia() const
{
	return fState != NULL && (fState->removable || fState->optical);
}


bool
BDiskDevice::IsReadOnlyMedia() const
{
	return IsReadOnly();
}


bool
BDiskDevice::IsWriteOnceMedia() const
{
	return false;
}


status_t
BDiskDevice::Eject(bool update)
{
	if (fInitStatus != B_OK || fState == NULL)
		return B_NO_INIT;
	int err = BlockCatalog::Get().Eject(DiskDeviceBuilder::Snapshot(this));
	if (err != 0)
		return FromErrno(err);
	if (update)
		return Update(NULL);
	return B_OK;
}


status_t
BDiskDevice::SetTo(partition_id id)
{
	Unset();
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	const BlockNode* root = NULL;
	if (FindById(disks, id, &root) == NULL || root == NULL) {
		fInitStatus = B_ENTRY_NOT_FOUND;
		return fInitStatus;
	}
	DiskDeviceBuilder::Fill(this, *root, this, NULL, 0);
	fInitStatus = B_OK;
	return B_OK;
}


status_t
BDiskDevice::Update(bool* updated)
{
	if (fInitStatus != B_OK || fState == NULL)
		return B_NO_INIT;
	std::string path = fState->path;
	return _Reload(path.c_str(), updated);
}


void
BDiskDevice::Unset()
{
	DiskDeviceBuilder::Clear(this);
	fDevice = this;
	fParent = NULL;
	_DropJobs();
	fPrepared = false;
	fInitStatus = B_NO_INIT;
}


status_t
BDiskDevice::InitCheck() const
{
	return fInitStatus;
}


status_t
BDiskDevice::GetPath(BPath* path) const
{
	return BPartition::GetPath(path);
}


bool
BDiskDevice::IsModified() const
{
	return fJobs != NULL && !fJobs->items.empty();
}


status_t
BDiskDevice::PrepareModifications()
{
	if (fInitStatus != B_OK || fState == NULL)
		return B_NO_INIT;
	if (!fState->hasMedia)
		return B_DEVICE_NOT_FOUND;
	if (fPrepared)
		return B_BAD_VALUE;
	fPrepared = true;
	return B_OK;
}


status_t
BDiskDevice::CommitModifications(bool, BMessenger, bool)
{
	if (fInitStatus != B_OK || fState == NULL || !fPrepared)
		return B_NO_INIT;
	std::string path = fState->path;
	int first = 0;
	if (fJobs != NULL) {
		for (const DiskJob& job : fJobs->items) {
			int err = RunJob(job);
			if (err != 0) {
				first = err;
				break;
			}
		}
	}
	_DropJobs();
	fPrepared = false;
	status_t reload = _Reload(path.c_str(), NULL);
	if (first != 0)
		return FromErrno(first);
	return reload;
}


status_t
BDiskDevice::CancelModifications()
{
	_DropJobs();
	fPrepared = false;
	return B_OK;
}


bool
BDiskDevice::IsFile() const
{
	return fState != NULL && fState->isFile;
}


status_t
BDiskDevice::GetFilePath(BPath* path) const
{
	if (!IsFile())
		return B_BAD_VALUE;
	return GetPath(path);
}


status_t
BDiskDevice::_Reload(const char* path, bool* updated)
{
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	const BlockNode* match = NULL;
	for (const BlockNode& disk : disks) {
		if (disk.isDevice && disk.path == path) {
			match = &disk;
			break;
		}
	}
	if (match == NULL) {
		if (updated != NULL)
			*updated = true;
		Unset();
		return B_ENTRY_NOT_FOUND;
	}
	DiskDeviceBuilder::Fill(this, *match, this, NULL, 0);
	fInitStatus = B_OK;
	fDevice = this;
	if (updated != NULL)
		*updated = true;
	return B_OK;
}


void
BDiskDevice::_DropJobs()
{
	if (fJobs != NULL)
		fJobs->items.clear();
}


BDiskSystem::BDiskSystem()
	:
	fStatus(B_NO_INIT),
	fFileSystem(false),
	fInitializing(false),
	fCreatingChild(false),
	fDeletingChild(false),
	fSettingName(false),
	fContentName(false),
	fWriting(false)
{
}


BDiskSystem::BDiskSystem(const BDiskSystem& other)
	:
	BDiskSystem()
{
	*this = other;
}


BDiskSystem::~BDiskSystem()
{
}


status_t
BDiskSystem::InitCheck() const
{
	return fStatus;
}


const char*
BDiskSystem::Name() const
{
	return fName.String();
}


const char*
BDiskSystem::ShortName() const
{
	return fShortName.String();
}


const char*
BDiskSystem::PrettyName() const
{
	return fPrettyName.String();
}


bool
BDiskSystem::SupportsDefragmenting(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


bool
BDiskSystem::SupportsRepairing(bool, bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


bool
BDiskSystem::SupportsResizing(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


bool
BDiskSystem::SupportsResizingChild() const
{
	return false;
}


bool
BDiskSystem::SupportsMoving(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


bool
BDiskSystem::SupportsMovingChild() const
{
	return false;
}


bool
BDiskSystem::SupportsName() const
{
	return fSettingName;
}


bool
BDiskSystem::SupportsContentName() const
{
	return fContentName;
}


bool
BDiskSystem::SupportsSettingName() const
{
	return fSettingName;
}


bool
BDiskSystem::SupportsSettingContentName(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return fContentName;
}


bool
BDiskSystem::SupportsSettingType() const
{
	return false;
}


bool
BDiskSystem::SupportsSettingParameters() const
{
	return false;
}


bool
BDiskSystem::SupportsSettingContentParameters(bool* whileMounted) const
{
	if (whileMounted != NULL)
		*whileMounted = false;
	return false;
}


bool
BDiskSystem::SupportsCreatingChild() const
{
	return fCreatingChild;
}


bool
BDiskSystem::SupportsDeletingChild() const
{
	return fDeletingChild;
}


bool
BDiskSystem::SupportsInitializing() const
{
	return fInitializing;
}


bool
BDiskSystem::SupportsWriting() const
{
	return fWriting;
}


status_t
BDiskSystem::GetTypeForContentType(const char*, BString*) const
{
	return B_NOT_SUPPORTED;
}


bool
BDiskSystem::IsPartitioningSystem() const
{
	return fStatus == B_OK && !fFileSystem;
}


bool
BDiskSystem::IsFileSystem() const
{
	return fStatus == B_OK && fFileSystem;
}


BDiskSystem&
BDiskSystem::operator=(const BDiskSystem& other)
{
	if (this == &other)
		return *this;
	fStatus = other.fStatus;
	fName = other.fName;
	fShortName = other.fShortName;
	fPrettyName = other.fPrettyName;
	fFileSystem = other.fFileSystem;
	fInitializing = other.fInitializing;
	fCreatingChild = other.fCreatingChild;
	fDeletingChild = other.fDeletingChild;
	fSettingName = other.fSettingName;
	fContentName = other.fContentName;
	fWriting = other.fWriting;
	return *this;
}


void
BDiskSystem::_SetTo(const char* name, const char* shortName, const char* pretty,
	bool fileSystem, bool initializing, bool creatingChild, bool deletingChild,
	bool settingName, bool contentName, bool writing)
{
	fStatus = B_OK;
	fName.SetTo(name);
	fShortName.SetTo(shortName);
	fPrettyName.SetTo(pretty);
	fFileSystem = fileSystem;
	fInitializing = initializing;
	fCreatingChild = creatingChild;
	fDeletingChild = deletingChild;
	fSettingName = settingName;
	fContentName = contentName;
	fWriting = writing;
}


void
BDiskSystem::_Unset()
{
	fStatus = B_NO_INIT;
	fName.SetTo("");
	fShortName.SetTo("");
	fPrettyName.SetTo("");
	fFileSystem = false;
	fInitializing = false;
	fCreatingChild = false;
	fDeletingChild = false;
	fSettingName = false;
	fContentName = false;
	fWriting = false;
}


BPartitioningInfo::BPartitioningInfo()
	:
	fPartitionID(-1),
	fSpaces(NULL),
	fCount(0),
	fCapacity(0)
{
}


BPartitioningInfo::~BPartitioningInfo()
{
	Unset();
}


status_t
BPartitioningInfo::SetTo(off_t offset, off_t size)
{
	Unset();
	if (size < 0)
		return B_BAD_VALUE;
	_Add(offset, size);
	return B_OK;
}


void
BPartitioningInfo::Unset()
{
	delete[] fSpaces;
	fSpaces = NULL;
	fCount = 0;
	fCapacity = 0;
	fPartitionID = -1;
}


status_t
BPartitioningInfo::ExcludeOccupiedSpace(off_t offset, off_t size)
{
	if (size <= 0)
		return B_OK;
	off_t end = offset + size;
	Space* next = NULL;
	int32 count = 0;
	int32 capacity = fCount * 2 + 2;
	if (capacity > 0)
		next = new Space[capacity];
	for (int32 i = 0; i < fCount; i++) {
		off_t spaceOff = fSpaces[i].offset;
		off_t spaceEnd = spaceOff + fSpaces[i].size;
		if (spaceEnd <= offset || spaceOff >= end) {
			next[count].offset = spaceOff;
			next[count].size = fSpaces[i].size;
			count++;
			continue;
		}
		if (spaceOff < offset) {
			next[count].offset = spaceOff;
			next[count].size = offset - spaceOff;
			count++;
		}
		if (spaceEnd > end) {
			next[count].offset = end;
			next[count].size = spaceEnd - end;
			count++;
		}
	}
	delete[] fSpaces;
	fSpaces = next;
	fCount = count;
	fCapacity = capacity;
	return B_OK;
}


partition_id
BPartitioningInfo::PartitionID() const
{
	return fPartitionID;
}


status_t
BPartitioningInfo::GetPartitionableSpaceAt(int32 index, off_t* offset,
	off_t* size) const
{
	if (offset == NULL || size == NULL)
		return B_BAD_VALUE;
	if (index < 0 || index >= fCount)
		return B_ENTRY_NOT_FOUND;
	*offset = fSpaces[index].offset;
	*size = fSpaces[index].size;
	return B_OK;
}


int32
BPartitioningInfo::CountPartitionableSpaces() const
{
	return fCount;
}


void
BPartitioningInfo::PrintToStream() const
{
	printf("partition %" B_PRId32 " spaces %" B_PRId32 "\n", fPartitionID, fCount);
	for (int32 i = 0; i < fCount; i++) {
		printf("  %" B_PRIdOFF " + %" B_PRIdOFF "\n", fSpaces[i].offset,
			fSpaces[i].size);
	}
}


void
BPartitioningInfo::_Add(off_t offset, off_t size)
{
	if (fCount == fCapacity) {
		int32 capacity = fCapacity == 0 ? 4 : fCapacity * 2;
		Space* grown = new Space[capacity];
		for (int32 i = 0; i < fCount; i++)
			grown[i] = fSpaces[i];
		delete[] fSpaces;
		fSpaces = grown;
		fCapacity = capacity;
	}
	fSpaces[fCount].offset = offset;
	fSpaces[fCount].size = size;
	fCount++;
}


BPartitionParameterEditor::BPartitionParameterEditor()
	:
	fModificationMessage(NULL)
{
}


BPartitionParameterEditor::~BPartitionParameterEditor()
{
	delete fModificationMessage;
}


void
BPartitionParameterEditor::SetTo(BPartition*)
{
}


void
BPartitionParameterEditor::SetModificationMessage(BMessage* message)
{
	delete fModificationMessage;
	fModificationMessage = message;
}


BMessage*
BPartitionParameterEditor::ModificationMessage() const
{
	return fModificationMessage;
}


BView*
BPartitionParameterEditor::View()
{
	return NULL;
}


bool
BPartitionParameterEditor::ValidateParameters() const
{
	return false;
}


status_t
BPartitionParameterEditor::ParameterChanged(const char*, const BVariant&)
{
	return B_NOT_SUPPORTED;
}


status_t
BPartitionParameterEditor::GetParameters(BString&)
{
	return B_NOT_SUPPORTED;
}


BDiskDeviceVisitor::BDiskDeviceVisitor()
{
}


BDiskDeviceVisitor::~BDiskDeviceVisitor()
{
}


bool
BDiskDeviceVisitor::Visit(BDiskDevice*)
{
	return false;
}


bool
BDiskDeviceVisitor::Visit(BPartition*, int32)
{
	return false;
}


BDiskDeviceRoster::BDiskDeviceRoster()
	:
	fDeviceCookie(0),
	fDiskSystemCookie(0)
{
}


BDiskDeviceRoster::~BDiskDeviceRoster()
{
}


status_t
BDiskDeviceRoster::GetNextDevice(BDiskDevice* device)
{
	if (device == NULL)
		return B_BAD_VALUE;
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	if (fDeviceCookie < 0 || fDeviceCookie >= static_cast<int32>(disks.size()))
		return B_ENTRY_NOT_FOUND;
	status_t status = device->SetTo(disks[static_cast<size_t>(fDeviceCookie)].id);
	fDeviceCookie++;
	return status;
}


status_t
BDiskDeviceRoster::RewindDevices()
{
	fDeviceCookie = 0;
	return B_OK;
}


status_t
BDiskDeviceRoster::GetNextDiskSystem(BDiskSystem* system)
{
	if (system == NULL)
		return B_BAD_VALUE;
	std::vector<DiskSystemDesc> systems = BlockCatalog::Get().Systems();
	if (fDiskSystemCookie < 0
		|| fDiskSystemCookie >= static_cast<int32>(systems.size()))
		return B_ENTRY_NOT_FOUND;
	const DiskSystemDesc& desc = systems[static_cast<size_t>(fDiskSystemCookie)];
	system->_SetTo(desc.name.c_str(), desc.shortName.c_str(), desc.pretty.c_str(),
		desc.fileSystem, desc.initializing, desc.creatingChild, desc.deletingChild,
		desc.settingName, desc.contentName, desc.writing);
	fDiskSystemCookie++;
	return B_OK;
}


status_t
BDiskDeviceRoster::RewindDiskSystems()
{
	fDiskSystemCookie = 0;
	return B_OK;
}


status_t
BDiskDeviceRoster::GetDiskSystem(BDiskSystem* system, const char* name)
{
	if (system == NULL || name == NULL)
		return B_BAD_VALUE;
	std::vector<DiskSystemDesc> systems = BlockCatalog::Get().Systems();
	for (const DiskSystemDesc& desc : systems) {
		if (desc.pretty == name || desc.name == name || desc.shortName == name) {
			system->_SetTo(desc.name.c_str(), desc.shortName.c_str(),
				desc.pretty.c_str(), desc.fileSystem, desc.initializing,
				desc.creatingChild, desc.deletingChild, desc.settingName,
				desc.contentName, desc.writing);
			return B_OK;
		}
	}
	system->_Unset();
	return B_ENTRY_NOT_FOUND;
}


partition_id
BDiskDeviceRoster::RegisterFileDevice(const char* filename)
{
	if (filename == NULL)
		return B_BAD_VALUE;
	return BlockCatalog::Get().RegisterFile(filename);
}


status_t
BDiskDeviceRoster::UnregisterFileDevice(const char* filename)
{
	if (filename == NULL)
		return B_BAD_VALUE;
	return FromErrno(BlockCatalog::Get().UnregisterFile(std::string(filename)));
}


status_t
BDiskDeviceRoster::UnregisterFileDevice(partition_id device)
{
	return FromErrno(BlockCatalog::Get().UnregisterFile(device));
}


bool
BDiskDeviceRoster::VisitEachDevice(BDiskDeviceVisitor* visitor,
	BDiskDevice* device)
{
	if (visitor == NULL)
		return false;
	int32 saved = fDeviceCookie;
	fDeviceCookie = 0;
	BDiskDevice stack;
	BDiskDevice* use = device != NULL ? device : &stack;
	bool stopped = false;
	while (!stopped && GetNextDevice(use) == B_OK)
		stopped = visitor->Visit(use);
	fDeviceCookie = saved;
	if (!stopped)
		use->Unset();
	return stopped;
}


bool
BDiskDeviceRoster::VisitEachPartition(BDiskDeviceVisitor* visitor,
	BDiskDevice* device, BPartition** partition)
{
	// The partition belongs to the device, so there is none to return when the
	// caller passes no device.
	if (partition != NULL)
		*partition = NULL;
	if (visitor == NULL)
		return false;
	int32 saved = fDeviceCookie;
	fDeviceCookie = 0;
	BDiskDevice stack;
	BDiskDevice* use = device != NULL ? device : &stack;
	BPartition* found = NULL;
	while (GetNextDevice(use) == B_OK) {
		found = use->VisitEachDescendant(visitor);
		if (found != NULL)
			break;
	}
	fDeviceCookie = saved;
	if (found == NULL)
		use->Unset();
	else if (device != NULL && partition != NULL)
		*partition = found;
	return found != NULL;
}


namespace {

class MountedVisitor : public BDiskDeviceVisitor {
public:
	explicit MountedVisitor(BDiskDeviceVisitor* inner, bool mountedOnly)
		:
		fInner(inner),
		fMountedOnly(mountedOnly)
	{
	}

	virtual bool Visit(BDiskDevice* device)
	{
		if (device == NULL)
			return false;
		bool want = fMountedOnly ? device->IsMounted()
			: device->ContainsFileSystem() && !device->IsMounted();
		if (want && fInner->Visit(device))
			return true;
		return false;
	}

	virtual bool Visit(BPartition* partition, int32 level)
	{
		if (partition == NULL)
			return false;
		bool want = fMountedOnly ? partition->IsMounted()
			: partition->ContainsFileSystem() && !partition->IsMounted();
		if (want && fInner->Visit(partition, level))
			return true;
		return false;
	}

private:
	BDiskDeviceVisitor* fInner;
	bool fMountedOnly;
};

status_t
Publish(const BlockNode* node, const BlockNode* root, BDiskDevice* device,
	BPartition** partition)
{
	if (device == NULL || root == NULL || node == NULL)
		return B_BAD_VALUE;
	status_t status = device->SetTo(root->id);
	if (status != B_OK)
		return status;
	if (partition == NULL)
		return B_OK;
	*partition = device->FindDescendant(node->id);
	if (*partition == NULL)
		return B_ENTRY_NOT_FOUND;
	return B_OK;
}

}  // namespace


bool
BDiskDeviceRoster::VisitEachMountedPartition(BDiskDeviceVisitor* visitor,
	BDiskDevice* device, BPartition** partition)
{
	if (visitor == NULL)
		return false;
	MountedVisitor filter(visitor, true);
	return VisitEachPartition(&filter, device, partition);
}


bool
BDiskDeviceRoster::VisitEachMountablePartition(BDiskDeviceVisitor* visitor,
	BDiskDevice* device, BPartition** partition)
{
	if (visitor == NULL)
		return false;
	MountedVisitor filter(visitor, false);
	return VisitEachPartition(&filter, device, partition);
}


status_t
BDiskDeviceRoster::FindPartitionByVolume(const BVolume& volume,
	BDiskDevice* device, BPartition** partition)
{
	if (device == NULL || partition == NULL || volume.InitCheck() != B_OK)
		return B_BAD_VALUE;
	dev_t want = volume.Device();
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	for (const BlockNode& disk : disks) {
		if (disk.mounted && !disk.mountPoint.empty()) {
			struct stat st;
			if (stat(disk.mountPoint.c_str(), &st) == 0 && st.st_dev == want)
				return Publish(&disk, &disk, device, partition);
		}
		for (const BlockNode& child : disk.children) {
			if (!child.mounted || child.mountPoint.empty())
				continue;
			struct stat st;
			if (stat(child.mountPoint.c_str(), &st) == 0 && st.st_dev == want)
				return Publish(&child, &disk, device, partition);
		}
	}
	return B_ENTRY_NOT_FOUND;
}


status_t
BDiskDeviceRoster::FindPartitionByMountPoint(const char* mountPoint,
	BDiskDevice* device, BPartition** partition)
{
	if (mountPoint == NULL || device == NULL || partition == NULL)
		return B_BAD_VALUE;
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	for (const BlockNode& disk : disks) {
		if (disk.mountPoint == mountPoint)
			return Publish(&disk, &disk, device, partition);
		for (const BlockNode& child : disk.children) {
			if (child.mountPoint == mountPoint)
				return Publish(&child, &disk, device, partition);
		}
	}
	return B_ENTRY_NOT_FOUND;
}


status_t
BDiskDeviceRoster::GetDeviceWithID(partition_id id, BDiskDevice* device) const
{
	if (device == NULL)
		return B_BAD_VALUE;
	status_t status = device->SetTo(id);
	if (status == B_OK && device->ID() != id) {
		// SetTo() takes the id of a partition for its disk.
		device->Unset();
		return B_ENTRY_NOT_FOUND;
	}
	return status;
}


status_t
BDiskDeviceRoster::GetPartitionWithID(partition_id id, BDiskDevice* device,
	BPartition** partition) const
{
	if (device == NULL || partition == NULL)
		return B_BAD_VALUE;
	status_t status = device->SetTo(id);
	if (status != B_OK)
		return status;
	*partition = device->FindDescendant(id);
	if (*partition == NULL)
		return B_ENTRY_NOT_FOUND;
	return B_OK;
}


status_t
BDiskDeviceRoster::GetDeviceForPath(const char* filename, BDiskDevice* device)
{
	if (filename == NULL || device == NULL)
		return B_BAD_VALUE;
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	for (const BlockNode& disk : disks) {
		if (disk.path == filename)
			return device->SetTo(disk.id);
		for (const BlockNode& child : disk.children) {
			if (child.path == filename)
				return device->SetTo(disk.id);
		}
	}
	return B_ENTRY_NOT_FOUND;
}


status_t
BDiskDeviceRoster::GetPartitionForPath(const char* filename,
	BDiskDevice* device, BPartition** partition)
{
	if (filename == NULL || device == NULL || partition == NULL)
		return B_BAD_VALUE;
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	for (const BlockNode& disk : disks) {
		for (const BlockNode& child : disk.children) {
			if (child.path == filename && child.path != disk.path)
				return Publish(&child, &disk, device, partition);
		}
		if (disk.path == filename)
			return Publish(&disk, &disk, device, partition);
	}
	return B_ENTRY_NOT_FOUND;
}


status_t
BDiskDeviceRoster::GetFileDeviceForPath(const char* filename,
	BDiskDevice* device)
{
	if (filename == NULL || device == NULL)
		return B_BAD_VALUE;
	std::vector<BlockNode> disks = BlockCatalog::Get().Scan();
	for (const BlockNode& disk : disks) {
		if (disk.isFile && disk.isDevice && disk.path == filename)
			return device->SetTo(disk.id);
	}
	return B_ENTRY_NOT_FOUND;
}


status_t
BDiskDeviceRoster::StartWatching(BMessenger target, uint32)
{
	if (!target.IsValid())
		return B_BAD_VALUE;
	WatchState& state = Watch();
	std::lock_guard<std::mutex> guard(state.mu);
	for (const BMessenger& existing : state.targets) {
		if (existing == target)
			return B_OK;
	}
	if (!state.started) {
		int fd = OpenWatch();
		if (fd < 0)
			return fd;
		int err = pthread_create(&state.thread, NULL, WatchThread,
			reinterpret_cast<void*>(static_cast<intptr_t>(fd)));
		if (err != 0) {
			fprintf(stderr, "disk: watcher thread failed: %s\n", strerror(err));
			close(fd);
			return B_FROM_POSIX_ERROR(err);
		}
		pthread_detach(state.thread);
		state.started = true;
	}
	state.targets.push_back(target);
	return B_OK;
}


status_t
BDiskDeviceRoster::StopWatching(BMessenger target)
{
	WatchState& state = Watch();
	std::lock_guard<std::mutex> guard(state.mu);
	std::vector<BMessenger> kept;
	for (const BMessenger& existing : state.targets) {
		if (!(existing == target))
			kept.push_back(existing);
	}
	state.targets.swap(kept);
	return B_OK;
}
