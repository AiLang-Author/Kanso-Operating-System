#ifndef _DISK_DEVICE_H
#define _DISK_DEVICE_H

#include <Messenger.h>
#include <Partition.h>

class BDiskDevice : public BPartition {
public:
								BDiskDevice();
	virtual						~BDiskDevice();

			bool				HasMedia() const;
			bool				IsRemovableMedia() const;
			bool				IsReadOnlyMedia() const;
			bool				IsWriteOnceMedia() const;

			status_t			Eject(bool update = false);

			status_t			SetTo(partition_id id);
			status_t			Update(bool* updated = NULL);
			void				Unset();
			status_t			InitCheck() const;

	virtual	status_t			GetPath(BPath* path) const;

			bool				IsModified() const;
			status_t			PrepareModifications();
			status_t			CommitModifications(bool synchronously = true,
									BMessenger progressMessenger = BMessenger(),
									bool receiveCompleteProgressUpdates = true);
			status_t			CancelModifications();

			bool				IsFile() const;
			status_t			GetFilePath(BPath* path) const;

private:
								BDiskDevice(const BDiskDevice&) = delete;
			BDiskDevice&		operator=(const BDiskDevice&) = delete;

			friend class BDiskDeviceRoster;
			friend class BPartition;
			friend class DiskDeviceBuilder;

			struct JobList;

			status_t			_Reload(const char* path, bool* updated);
			void				_DropJobs();

			JobList*			fJobs;
			bool				fPrepared;
			status_t			fInitStatus;
};

#endif
