#ifndef _DISK_SYSTEM_H
#define _DISK_SYSTEM_H

#include <DiskDeviceDefs.h>
#include <String.h>

class BPartition;

class BDiskSystem {
public:
								BDiskSystem();
								BDiskSystem(const BDiskSystem& other);
								~BDiskSystem();

			status_t			InitCheck() const;

			const char*			Name() const;
			const char*			ShortName() const;
			const char*			PrettyName() const;

			bool				SupportsDefragmenting(bool* whileMounted) const;
			bool				SupportsRepairing(bool checkOnly,
									bool* whileMounted) const;
			bool				SupportsResizing(bool* whileMounted) const;
			bool				SupportsResizingChild() const;
			bool				SupportsMoving(bool* whileMounted) const;
			bool				SupportsMovingChild() const;
			bool				SupportsName() const;
			bool				SupportsContentName() const;
			bool				SupportsSettingName() const;
			bool				SupportsSettingContentName(
									bool* whileMounted) const;
			bool				SupportsSettingType() const;
			bool				SupportsSettingParameters() const;
			bool				SupportsSettingContentParameters(
									bool* whileMounted) const;
			bool				SupportsCreatingChild() const;
			bool				SupportsDeletingChild() const;
			bool				SupportsInitializing() const;
			bool				SupportsWriting() const;

			status_t			GetTypeForContentType(const char* contentType,
									BString* type) const;

			bool				IsPartitioningSystem() const;
			bool				IsFileSystem() const;

			BDiskSystem&		operator=(const BDiskSystem& other);

private:
			friend class BDiskDeviceRoster;
			friend class BPartition;

			void				_SetTo(const char* name, const char* shortName,
									const char* pretty, bool fileSystem,
									bool initializing, bool creatingChild,
									bool deletingChild, bool settingName,
									bool contentName, bool writing);
			void				_Unset();

			status_t			fStatus;
			BString				fName;
			BString				fShortName;
			BString				fPrettyName;
			bool				fFileSystem;
			bool				fInitializing;
			bool				fCreatingChild;
			bool				fDeletingChild;
			bool				fSettingName;
			bool				fContentName;
			bool				fWriting;
};

#endif
