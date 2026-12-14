// DriveSetup roster against a file image. Refuses the boot disk.
// Does not format or partition /dev/sda.

#include <DiskDevice.h>
#include <DiskDeviceRoster.h>
#include <DiskDeviceTypes.h>
#include <PartitioningInfo.h>
#include <Path.h>
#include <String.h>

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <fcntl.h>
#include <sys/stat.h>

static int gFailed = 0;

static void
Expect(bool ok, const char* what)
{
	if (ok)
		return;
	fprintf(stderr, "fail: %s\n", what);
	gFailed++;
}

static bool
MakeImage(const char* path, off_t size)
{
	int fd = open(path, O_RDWR | O_CREAT | O_TRUNC, 0644);
	if (fd < 0)
		return false;
	bool ok = ftruncate(fd, size) == 0;
	close(fd);
	return ok;
}

static BPartition*
Child(BDiskDevice* disk)
{
	return disk->CountChildren() > 0 ? disk->ChildAt(0) : NULL;
}

int
main()
{
	BDiskDeviceRoster roster;
	BDiskDevice disk;
	bool sawBoot = false;
	while (roster.GetNextDevice(&disk) == B_OK) {
		BPath path;
		if (disk.GetPath(&path) != B_OK)
			continue;
		if (strcmp(path.Path(), "/dev/sda") != 0)
			continue;
		sawBoot = true;
		Expect(disk.IsReadOnly(), "boot disk is read-only");
		Expect(!disk.CanResize(NULL, NULL), "boot disk cannot resize");
		Expect(!disk.CanInitialize(kPartitionTypeEFI), "no table on boot disk");
		Expect(!disk.CanInitialize(kPartitionTypeEXT4), "no format of boot disk");
		Expect(disk.PrepareModifications() == B_OK, "boot disk can be prepared");
		disk.CancelModifications();
		bool sawRoot = false;
		for (int32 i = 0; i < disk.CountChildren(); i++) {
			BPartition* part = disk.ChildAt(i);
			BPath partPath;
			part->GetPath(&partPath);
			if (strcmp(partPath.Path(), "/dev/sda1") != 0)
				continue;
			sawRoot = true;
			Expect(part->IsMounted(), "root partition is mounted");
			Expect(part->IsReadOnly(), "root partition is read-only");
			Expect(!part->CanResize(NULL, NULL), "root cannot resize");
			Expect(!part->CanInitialize(kPartitionTypeEXT4), "no format of root");
			status_t unmount = part->Unmount();
			Expect(unmount != B_OK, "unmount of root fails");
		}
		Expect(sawRoot, "saw /dev/sda1");
	}
	Expect(sawBoot, "saw /dev/sda");

	const char* gptPath = "/tmp/kanso-drive-gpt.img";
	const char* fatPath = "/tmp/kanso-drive-fat.img";
	const char* ntfsPath = "/tmp/kanso-drive-ntfs.img";
	unlink(gptPath);
	unlink(fatPath);
	unlink(ntfsPath);
	Expect(MakeImage(gptPath, 64 * 1024 * 1024), "create gpt image");
	partition_id id = roster.RegisterFileDevice(gptPath);
	Expect(id > 0, "register gpt image");
	Expect(roster.RegisterFileDevice("/dev/sda") < 0, "do not register the boot disk");

	Expect(disk.SetTo(id) == B_OK, "open gpt image");
	Expect(disk.IsFile(), "image is a file device");
	Expect(disk.PrepareModifications() == B_OK, "prepare image");
	Expect(disk.Initialize(kPartitionTypeEXT4, "Nope", NULL) == B_OK, "queue format");
	Expect(disk.IsModified(), "format is queued");
	disk.CancelModifications();
	Expect(!disk.IsModified(), "cancel drops the format");
	Expect(disk.Update(NULL) == B_OK, "reload after cancel");
	Expect(!disk.ContainsFileSystem(), "cancel did not format");

	Expect(disk.PrepareModifications() == B_OK, "prepare table");
	Expect(disk.Initialize(kPartitionTypeEFI, NULL, NULL) == B_OK, "queue gpt");
	Expect(disk.CommitModifications() == B_OK, "write gpt");
	Expect(disk.ContainsPartitioningSystem(), "image has a table");
	Expect(strcmp(disk.Type(), kPartitionTypeEFI) == 0, "type is GUID Partition Map");

	BPartitioningInfo info;
	Expect(disk.GetPartitioningInfo(&info) == B_OK, "partitioning info");
	Expect(info.CountPartitionableSpaces() >= 1, "has free space");
	off_t start = 0;
	off_t size = 0;
	Expect(info.GetPartitionableSpaceAt(0, &start, &size) == B_OK, "first gap");
	Expect(disk.PrepareModifications() == B_OK, "prepare create");
	BString partName("Data");
	Expect(disk.ValidateCreateChild(&start, &size, kPartitionTypeEXT4, &partName,
		NULL) == B_OK, "validate create");
	Expect(disk.CreateChild(start, size, kPartitionTypeEXT4, partName.String(),
		NULL) == B_OK, "queue create");
	Expect(disk.CommitModifications() == B_OK, "write partition");
	BPartition* part = Child(&disk);
	Expect(part != NULL, "child exists");
	if (part != NULL) {
		partition_id partId = part->ID();
		Expect(disk.PrepareModifications() == B_OK, "prepare format");
		Expect(part->Initialize(kPartitionTypeEXT4, "KansoTest", NULL) == B_OK,
			"queue ext4");
		Expect(disk.CommitModifications() == B_OK, "write ext4");
		part = disk.FindDescendant(partId);
		Expect(part != NULL, "child id survived format");
		if (part != NULL) {
			Expect(strcmp(part->ContentType(), kPartitionTypeEXT4) == 0,
				"content type ext4");
			Expect(part->ContentName() == "KansoTest", "volume label KansoTest");
			Expect(strcmp(part->Name(), "Data") == 0, "gpt name stays Data");

			off_t original = part->Size();
			off_t minimum = 0;
			off_t maximum = 0;
			Expect(part->GetResizeLimits(&minimum, &maximum) == B_OK,
				"ext4 resize limits");
			bool contents = false;
			bool whileMounted = true;
			Expect(part->CanResize(&contents, &whileMounted), "ext4 can resize");
			Expect(contents, "ext4 resize includes the filesystem");
			Expect(!whileMounted, "resize stays offline");
			Expect(minimum + 1024 * 1024 <= original, "ext4 can shrink");
			Expect(maximum >= original, "maximum covers the current size");
			printf("ext4 size %lld min %lld max %lld\n",
				(long long)original, (long long)minimum, (long long)maximum);

			off_t cancelled = original / 2;
			Expect(disk.PrepareModifications() == B_OK, "prepare cancelled resize");
			Expect(part->ValidateResize(&cancelled) == B_OK,
				"validate cancelled resize");
			Expect(cancelled < original, "cancelled size is smaller");
			Expect(part->Resize(cancelled) == B_OK, "queue cancelled resize");
			disk.CancelModifications();
			Expect(disk.Update(NULL) == B_OK, "reload after cancelled resize");
			part = disk.FindDescendant(partId);
			Expect(part != NULL && part->Size() == original,
				"cancel did not resize");

			if (part != NULL) {
				off_t smaller = original / 2;
				Expect(disk.PrepareModifications() == B_OK, "prepare shrink");
				Expect(part->ValidateResize(&smaller) == B_OK, "validate shrink");
				Expect(part->Resize(smaller) == B_OK, "queue shrink");
				Expect(disk.CommitModifications() == B_OK, "write shrink");
				part = disk.FindDescendant(partId);
				Expect(part != NULL, "child id survived shrink");
				if (part != NULL) {
					printf("shrunk %lld -> %lld\n",
						(long long)original, (long long)part->Size());
					Expect(part->Size() == smaller, "shrunk to the requested size");
					Expect(strcmp(part->ContentType(), kPartitionTypeEXT4) == 0,
						"still ext4 after shrink");
					Expect(part->ContentName() == "KansoTest",
						"label survived shrink");
					Expect(strcmp(part->Name(), "Data") == 0,
						"gpt name survived shrink");

					off_t grown = original;
					off_t min2 = 0;
					off_t max2 = 0;
					Expect(part->GetResizeLimits(&min2, &max2) == B_OK,
						"limits after shrink");
					Expect(max2 >= original, "freed gap allows the original size");
					Expect(disk.PrepareModifications() == B_OK, "prepare grow");
					Expect(part->ValidateResize(&grown) == B_OK, "validate grow");
					Expect(grown == original, "grow target stays the original size");
					Expect(part->Resize(grown) == B_OK, "queue grow");
					Expect(disk.CommitModifications() == B_OK, "write grow");
					part = disk.FindDescendant(partId);
					Expect(part != NULL && part->Size() == original,
						"grew back to the original size");
					if (part != NULL) {
						Expect(part->ContentName() == "KansoTest",
							"label survived grow");
						Expect(strcmp(part->Name(), "Data") == 0,
							"gpt name survived grow");
					}
				}
			}

			if (part != NULL) {
				status_t mounted = part->Mount();
				Expect(mounted != B_OK, "file mount returns an error without root");
				Expect(!part->IsMounted(), "file image is not mounted");
				printf("mount status %d\n", mounted);
			}
		}
		Expect(disk.PrepareModifications() == B_OK, "prepare delete");
		Expect(disk.CanDeleteChild(0), "can delete child");
		Expect(disk.DeleteChild(0) == B_OK, "queue delete");
		Expect(disk.CommitModifications() == B_OK, "delete partition");
		Expect(disk.CountChildren() == 0, "child is gone");
	}

	Expect(MakeImage(fatPath, 32 * 1024 * 1024), "create fat image");
	partition_id fatId = roster.RegisterFileDevice(fatPath);
	Expect(fatId > 0, "register fat image");
	Expect(disk.SetTo(fatId) == B_OK, "open fat image");
	Expect(disk.PrepareModifications() == B_OK, "prepare fat");
	Expect(disk.Initialize(kPartitionTypeFAT32, "KANSO", NULL) == B_OK, "queue fat");
	Expect(disk.CommitModifications() == B_OK, "write fat");
	Expect(disk.ContainsFileSystem(), "fat is a filesystem");
	Expect(strcmp(disk.ContentType(), kPartitionTypeFAT32) == 0, "content type fat");
	Expect(disk.ContentName() == "KANSO", "fat label KANSO");
	Expect(!disk.CanResize(NULL, NULL), "whole-file fat cannot resize");

	Expect(MakeImage(ntfsPath, 40 * 1024 * 1024), "create ntfs image");
	partition_id ntfsId = roster.RegisterFileDevice(ntfsPath);
	Expect(ntfsId > 0, "register ntfs image");
	Expect(disk.SetTo(ntfsId) == B_OK, "open ntfs image");
	Expect(disk.PrepareModifications() == B_OK, "prepare ntfs table");
	Expect(disk.Initialize(kPartitionTypeEFI, NULL, NULL) == B_OK, "queue ntfs gpt");
	Expect(disk.CommitModifications() == B_OK, "write ntfs gpt");
	BPartitioningInfo ntfsInfo;
	Expect(disk.GetPartitioningInfo(&ntfsInfo) == B_OK, "ntfs partitioning info");
	off_t ntfsStart = 0;
	off_t ntfsSize = 0;
	Expect(ntfsInfo.GetPartitionableSpaceAt(0, &ntfsStart, &ntfsSize) == B_OK,
		"ntfs gap");
	Expect(disk.PrepareModifications() == B_OK, "prepare ntfs create");
	BString ntfsName("Files");
	Expect(disk.ValidateCreateChild(&ntfsStart, &ntfsSize, kPartitionTypeNTFS,
		&ntfsName, NULL) == B_OK, "validate ntfs create");
	Expect(disk.CreateChild(ntfsStart, ntfsSize, kPartitionTypeNTFS,
		ntfsName.String(), NULL) == B_OK, "queue ntfs create");
	Expect(disk.CommitModifications() == B_OK, "write ntfs partition");
	BPartition* ntfsPart = Child(&disk);
	Expect(ntfsPart != NULL, "ntfs child exists");
	if (ntfsPart != NULL) {
		partition_id ntfsPartId = ntfsPart->ID();
		Expect(disk.PrepareModifications() == B_OK, "prepare ntfs format");
		Expect(ntfsPart->Initialize(kPartitionTypeNTFS, "KansoNtfs", NULL) == B_OK,
			"queue ntfs");
		Expect(disk.CommitModifications() == B_OK, "write ntfs");
		ntfsPart = disk.FindDescendant(ntfsPartId);
		Expect(ntfsPart != NULL, "ntfs child survived format");
		if (ntfsPart != NULL) {
			off_t ntfsOriginal = ntfsPart->Size();
			off_t ntfsMin = 0;
			off_t ntfsMax = 0;
			status_t ntfsLimits = ntfsPart->GetResizeLimits(&ntfsMin, &ntfsMax);
			printf("ntfs size %lld min %lld max %lld status %d\n",
				(long long)ntfsOriginal, (long long)ntfsMin,
				(long long)ntfsMax, ntfsLimits);
			Expect(ntfsLimits == B_OK, "ntfs resize limits");
			off_t ntfsSmaller = 16 * 1024 * 1024;
			if (ntfsSmaller < ntfsMin)
				ntfsSmaller = ntfsMin;
			Expect(disk.PrepareModifications() == B_OK, "prepare ntfs shrink");
			Expect(ntfsPart->ValidateResize(&ntfsSmaller) == B_OK,
				"validate ntfs shrink");
			Expect(ntfsSmaller < ntfsOriginal, "ntfs shrink is smaller");
			Expect(ntfsPart->Resize(ntfsSmaller) == B_OK, "queue ntfs shrink");
			Expect(disk.CommitModifications() == B_OK, "write ntfs shrink");
			ntfsPart = disk.FindDescendant(ntfsPartId);
			Expect(ntfsPart != NULL && ntfsPart->Size() == ntfsSmaller,
				"ntfs shrunk to the requested size");
			if (ntfsPart != NULL) {
				Expect(strcmp(ntfsPart->ContentType(), kPartitionTypeNTFS) == 0,
					"still ntfs after shrink");
				Expect(ntfsPart->ContentName() == "KansoNtfs",
					"ntfs label survived shrink");
				Expect(strcmp(ntfsPart->Name(), "Files") == 0,
					"ntfs gpt name survived shrink");
			}
		}
	}

	Expect(roster.UnregisterFileDevice(id) == B_OK, "unregister gpt");
	Expect(roster.UnregisterFileDevice(fatPath) == B_OK, "unregister fat");
	Expect(roster.UnregisterFileDevice(ntfsPath) == B_OK, "unregister ntfs");
	unlink(gptPath);
	unlink(fatPath);
	unlink(ntfsPath);

	if (gFailed != 0) {
		fprintf(stderr, "%d checks failed\n", gFailed);
		return 1;
	}
	printf("ok\n");
	return 0;
}
