#ifndef KANSO_BOND_STORE_H
#define KANSO_BOND_STORE_H

#include <SupportDefs.h>

#include <mutex>
#include <string>
#include <vector>

// A paired BR/EDR device: the link key, and what its HID service said.
struct Bond {
	std::string			address;
	std::string			name;
	uint8				key[16] = {};
	uint8				keyType = 0;
	uint8				pinLength = 0;
	std::vector<uint8>	descriptor;
	uint16				parser = 0x0100;
	uint16				vendor = 0;
	uint16				product = 0;
	uint16				version = 0;
	uint8				country = 0;
	uint8				subclass = 0;
};

// The adapter state to restore at boot.
struct AdapterDefaults {
	bool				powered = true;
	bool				connectable = true;
	bool				pairable = true;
	bool				discoverable = false;
	bool				ssp = true;
	bool				le = true;
	bool				secure = true;
	std::string			name;
	int32				major = 1;
	int32				minor = 1;
};

// One file per device, plus "settings", in a directory only root can read:
// a link key lets its holder impersonate the device.
class BondStore {
public:
	explicit					BondStore(const char* directory);

			void				Load();
			std::vector<Bond>	All();
			bool				Find(const std::string& address, Bond* bond);
			status_t			Put(const Bond& bond);
			void				Remove(const std::string& address);

			AdapterDefaults		Defaults();
			status_t			SetDefaults(const AdapterDefaults& defaults);

private:
			status_t			Write(const std::string& file,
									const std::string& text);
			status_t			WriteNode(const std::string& name, bool secret,
									const std::string& text);
			void				LoadFiles();
			bool				LoadNodes();
			bool				ImportFile(const std::string& name, bool secret);
			void				Remember(const std::string& name,
									const std::string& text);
			// Caller holds fLock. A failed node read retries here. Writes
			// wait until that read works, so a standard value cannot replace
			// a pairing the database still has.
			bool				ReleaseHold();

			std::mutex			fLock;
			std::string			fDirectory;
			bool				fNodes;
			bool				fHold;
			std::vector<Bond>	fBonds;
			AdapterDefaults		fDefaults;
};

#endif
