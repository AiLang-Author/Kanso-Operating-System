#ifndef _PARTITION_H
#define _PARTITION_H

#include <DiskDeviceDefs.h>
#include <Mime.h>
#include <String.h>

class BBitmap;
class BDiskDevice;
class BDiskDeviceVisitor;
class BDiskSystem;
class BPartitionParameterEditor;
class BPartitioningInfo;
class BPath;
class BVolume;
class DiskDeviceBuilder;

class BPartition {
public:
			off_t				Offset() const;
			off_t				Size() const;
			off_t				ContentSize() const;
			uint32				BlockSize() const;
			uint32				PhysicalBlockSize() const;
			int32				Index() const;
			uint32				Status() const;

			bool				ContainsFileSystem() const;
			bool				ContainsPartitioningSystem() const;

			bool				IsDevice() const;
			bool				IsReadOnly() const;
			bool				IsMounted() const;
			bool				IsBusy() const;

			uint32				Flags() const;

			const char*			Name() const;
			BString				ContentName() const;
			const char*			RawContentName() const;
			const char*			Type() const;
			const char*			ContentType() const;
			partition_id		ID() const;
			const char*			Parameters() const;
			const char*			ContentParameters() const;

			status_t			GetDiskSystem(BDiskSystem* diskSystem) const;

	virtual	status_t			GetPath(BPath* path) const;
			status_t			GetVolume(BVolume* volume) const;
			status_t			GetIcon(BBitmap* icon, icon_size which) const;
			status_t			GetIcon(uint8** _data, size_t* _size,
									type_code* _type) const;
			status_t			GetMountPoint(BPath* mountPoint) const;

			status_t			Mount(const char* mountPoint = NULL,
									uint32 mountFlags = 0,
									const char* parameters = NULL);
			status_t			Unmount(uint32 unmountFlags = 0);

			BDiskDevice*		Device() const;
			BPartition*			Parent() const;
			BPartition*			ChildAt(int32 index) const;
			int32				CountChildren() const;
			int32				CountDescendants() const;
			BPartition*			FindDescendant(partition_id id) const;

			status_t			GetPartitioningInfo(BPartitioningInfo* info) const;

			BPartition*			VisitEachChild(BDiskDeviceVisitor* visitor) const;
	virtual	BPartition*			VisitEachDescendant(
									BDiskDeviceVisitor* visitor) const;

			bool				CanDefragment(bool* whileMounted = NULL) const;
			status_t			Defragment() const;

			bool				CanRepair(bool checkOnly,
									bool* whileMounted = NULL) const;
			status_t			Repair(bool checkOnly) const;

			bool				CanResize(bool* canResizeContents = NULL,
									bool* whileMounted = NULL) const;
			status_t			GetResizeLimits(off_t* minimum,
									off_t* maximum) const;
			status_t			ValidateResize(off_t* size) const;
			status_t			Resize(off_t size);

			bool				CanMove() const;
			status_t			ValidateMove(off_t* newOffset) const;
			status_t			Move(off_t newOffset);

			bool				CanSetName() const;
			status_t			ValidateSetName(BString* name) const;
			status_t			SetName(const char* name);

			bool				CanSetContentName(bool* whileMounted = NULL) const;
			status_t			ValidateSetContentName(BString* name) const;
			status_t			SetContentName(const char* name);

			bool				CanSetType() const;
			status_t			ValidateSetType(const char* type) const;
			status_t			SetType(const char* type);

			bool				CanEditParameters() const;
			status_t			GetParameterEditor(B_PARAMETER_EDITOR_TYPE type,
									BPartitionParameterEditor** editor);
			status_t			SetParameters(const char* parameters);

			bool				CanEditContentParameters(
									bool* whileMounted = NULL) const;
			status_t			SetContentParameters(const char* parameters);

			status_t			GetNextSupportedType(int32* cookie,
									BString* type) const;
			status_t			GetNextSupportedChildType(int32* cookie,
									BString* type) const;
			bool				IsSubSystem(const char* diskSystem) const;

			bool				CanInitialize(const char* diskSystem) const;
			status_t			ValidateInitialize(const char* diskSystem,
									BString* name, const char* parameters);
			status_t			Initialize(const char* diskSystem,
									const char* name, const char* parameters);
			status_t			Uninitialize();

			bool				CanCreateChild() const;
			status_t			ValidateCreateChild(off_t* start, off_t* size,
									const char* type, BString* name,
									const char* parameters) const;
			status_t			CreateChild(off_t start, off_t size,
									const char* type, const char* name,
									const char* parameters,
									BPartition** child = NULL);

			bool				CanDeleteChild(int32 index) const;
			status_t			DeleteChild(int32 index);

			bool				SupportsChildName() const;

protected:
								BPartition();
	virtual						~BPartition();

private:
								BPartition(const BPartition&) = delete;
			BPartition&			operator=(const BPartition&) = delete;

			friend class BDiskDevice;
			friend class DiskDeviceBuilder;

			struct State;

			int32				_Level() const;
			bool				_Prepared() const;
			BDiskDevice*		_Root();
			status_t			_ResizeLimits(off_t* minimum, off_t* maximum,
									bool* contents) const;

			BDiskDevice*		fDevice;
			BPartition*			fParent;
			State*				fState;
};

#endif
