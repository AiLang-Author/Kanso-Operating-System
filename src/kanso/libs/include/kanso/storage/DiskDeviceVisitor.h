#ifndef _DISK_DEVICE_VISITOR_H
#define _DISK_DEVICE_VISITOR_H

#include <SupportDefs.h>

class BDiskDevice;
class BPartition;

class BDiskDeviceVisitor {
public:
								BDiskDeviceVisitor();
	virtual						~BDiskDeviceVisitor();

			// Return true to stop the walk.
	virtual	bool				Visit(BDiskDevice* device);
	virtual	bool				Visit(BPartition* partition, int32 level);
};

#endif
