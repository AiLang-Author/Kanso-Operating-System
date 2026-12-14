#ifndef _PARTITIONING_INFO_H
#define _PARTITIONING_INFO_H

#include <DiskDeviceDefs.h>

class BPartitioningInfo {
public:
								BPartitioningInfo();
	virtual						~BPartitioningInfo();

			status_t			SetTo(off_t offset, off_t size);
			void				Unset();

			status_t			ExcludeOccupiedSpace(off_t offset, off_t size);

			partition_id		PartitionID() const;

			status_t			GetPartitionableSpaceAt(int32 index,
									off_t* offset, off_t* size) const;
			int32				CountPartitionableSpaces() const;

			void				PrintToStream() const;

								BPartitioningInfo(const BPartitioningInfo&) = delete;
			BPartitioningInfo&	operator=(const BPartitioningInfo&) = delete;

private:
			friend class BPartition;

			void				_Add(off_t offset, off_t size);

			struct Space {
				off_t			offset;
				off_t			size;
			};

			partition_id		fPartitionID;
			Space*				fSpaces;
			int32				fCount;
			int32				fCapacity;
};

#endif
