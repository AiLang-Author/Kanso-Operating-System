// Reads the disks of the machine it runs on.
#include <gtest/gtest.h>

#include <stdio.h>
#include <string.h>
#include <sys/resource.h>
#include <unistd.h>

#include <DiskDevice.h>
#include <DiskDeviceRoster.h>
#include <DiskDeviceVisitor.h>
#include <Looper.h>
#include <Messenger.h>
#include <OS.h>


namespace {

class FirstPartition : public BDiskDeviceVisitor {
public:
	virtual bool Visit(BDiskDevice*)
	{
		return false;
	}

	virtual bool Visit(BPartition* partition, int32)
	{
		fID = partition->ID();
		return true;
	}

	partition_id	fID = -1;
};


class Limit {
public:
	Limit(int resource, rlim_t value)
		:
		fResource(resource)
	{
		getrlimit((__rlimit_resource)fResource, &fOld);
		struct rlimit limit = fOld;
		limit.rlim_cur = value;
		setrlimit((__rlimit_resource)fResource, &limit);
	}

	~Limit()
	{
		setrlimit((__rlimit_resource)fResource, &fOld);
	}

private:
	int				fResource;
	struct rlimit	fOld;
};


int32
CountInotify()
{
	int32 count = 0;
	for (int fd = 0; fd < 1024; fd++) {
		char link[32];
		char target[256] = {};
		snprintf(link, sizeof(link), "/proc/self/fd/%d", fd);
		if (readlink(link, target, sizeof(target) - 1) > 0
			&& strstr(target, "inotify") != NULL) {
			count++;
		}
	}
	return count;
}

}	// namespace


// Without a device of the caller there is nothing the partition could live in.
TEST(BDiskDeviceRoster, VisitWithoutADeviceReturnsNoPartition)
{
	BDiskDeviceRoster roster;
	FirstPartition visitor;
	BPartition* partition = (BPartition*)0x1;
	if (!roster.VisitEachPartition(&visitor, NULL, &partition))
		GTEST_SKIP() << "no partitions here";
	EXPECT_EQ(partition, nullptr);

	BDiskDevice device;
	ASSERT_TRUE(roster.VisitEachPartition(&visitor, &device, &partition));
	ASSERT_NE(partition, nullptr);
	EXPECT_EQ(partition->ID(), visitor.fID);
}


TEST(BDiskDeviceRoster, PartitionIsNotADevice)
{
	BDiskDeviceRoster roster;
	FirstPartition visitor;
	BDiskDevice device;
	BPartition* partition = NULL;
	if (!roster.VisitEachPartition(&visitor, &device, &partition))
		GTEST_SKIP() << "no partitions here";

	BDiskDevice found;
	EXPECT_EQ(roster.GetDeviceWithID(device.ID(), &found), B_OK);
	EXPECT_EQ(found.ID(), device.ID());
	EXPECT_EQ(roster.GetDeviceWithID(visitor.fID, &found), B_ENTRY_NOT_FOUND);
}


TEST(BDiskDeviceRoster, StartWatchingReportsFailureAndCanBeRepeated)
{
	BLooper* looper = new BLooper("test watcher");
	looper->Run();
	BMessenger target(looper);
	ASSERT_TRUE(target.IsValid());
	BDiskDeviceRoster roster;
	const int32 before = CountInotify();

	{
		Limit noMoreFiles(RLIMIT_NOFILE, 3);
		EXPECT_NE(roster.StartWatching(target), B_OK);
		snooze(100000);
	}
	if (geteuid() != 0) {
		Limit noMoreThreads(RLIMIT_NPROC, 0);
		EXPECT_NE(roster.StartWatching(target), B_OK);
	}

	EXPECT_EQ(roster.StartWatching(target), B_OK);
	snooze(100000);
	EXPECT_EQ(CountInotify(), before + 1);
	EXPECT_EQ(roster.StopWatching(target), B_OK);

	looper->Lock();
	looper->Quit();
}
