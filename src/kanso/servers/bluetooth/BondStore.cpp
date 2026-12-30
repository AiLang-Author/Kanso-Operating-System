#include "BondStore.h"

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>


namespace {

typedef std::map<std::string, std::string> Fields;


bool
IsAddress(const std::string& text)
{
	if (text.size() != 17)
		return false;
	for (size_t i = 0; i < text.size(); i++) {
		if (i % 3 == 2 ? text[i] != ':' : !isxdigit((unsigned char)text[i]))
			return false;
	}
	return true;
}


std::string
ToHex(const uint8* data, size_t size)
{
	std::string out;
	char pair[3];
	for (size_t i = 0; i < size; i++) {
		snprintf(pair, sizeof(pair), "%02x", data[i]);
		out += pair;
	}
	return out;
}


std::vector<uint8>
FromHex(const std::string& text)
{
	std::vector<uint8> out;
	for (size_t i = 0; i + 1 < text.size(); i += 2)
		out.push_back((uint8)strtoul(text.substr(i, 2).c_str(), NULL, 16));
	return out;
}


Fields
ReadFields(const std::string& path)
{
	Fields fields;
	std::ifstream file(path);
	std::string line;
	while (std::getline(file, line)) {
		size_t split = line.find('=');
		if (split != std::string::npos)
			fields[line.substr(0, split)] = line.substr(split + 1);
	}
	return fields;
}


int
Number(const Fields& fields, const char* name, int fallback)
{
	Fields::const_iterator found = fields.find(name);
	return found == fields.end() ? fallback : atoi(found->second.c_str());
}


std::string
Text(const Fields& fields, const char* name)
{
	Fields::const_iterator found = fields.find(name);
	return found == fields.end() ? std::string() : found->second;
}


// The name comes from the remote device; a newline would add fields.
std::string
OneLine(std::string text)
{
	for (char& c : text) {
		if ((unsigned char)c < 0x20)
			c = ' ';
	}
	return text;
}

}  // namespace


BondStore::BondStore(const char* directory)
	:
	fDirectory(directory)
{
}


void
BondStore::Load()
{
	std::lock_guard<std::mutex> locked(fLock);
	fBonds.clear();
	// Not readdir(): the <dirent.h> found here is Haiku's, and glibc's
	// readdir() returns a different struct.
	std::error_code error;
	std::filesystem::directory_iterator entry(fDirectory, error);
	if (!error) {
		for (; entry != std::filesystem::directory_iterator();
				entry.increment(error)) {
			std::string name = entry->path().filename().string();
			if (!IsAddress(name))
				continue;
			Fields fields = ReadFields(fDirectory + "/" + name);
			std::vector<uint8> key = FromHex(Text(fields, "key"));
			if (key.size() != 16)
				continue;
			Bond bond;
			bond.address = name;
			bond.name = Text(fields, "name");
			memcpy(bond.key, key.data(), 16);
			bond.keyType = (uint8)Number(fields, "key_type", 0);
			bond.pinLength = (uint8)Number(fields, "pin_length", 0);
			bond.descriptor = FromHex(Text(fields, "descriptor"));
			bond.parser = (uint16)Number(fields, "parser", 0x0100);
			bond.vendor = (uint16)Number(fields, "vendor", 0);
			bond.product = (uint16)Number(fields, "product", 0);
			bond.version = (uint16)Number(fields, "version", 0);
			bond.country = (uint8)Number(fields, "country", 0);
			bond.subclass = (uint8)Number(fields, "subclass", 0);
			fBonds.push_back(bond);
		}
	}

	Fields fields = ReadFields(fDirectory + "/settings");
	AdapterDefaults d;
	d.powered = Number(fields, "powered", d.powered) != 0;
	d.connectable = Number(fields, "connectable", d.connectable) != 0;
	d.pairable = Number(fields, "pairable", d.pairable) != 0;
	d.discoverable = Number(fields, "discoverable", d.discoverable) != 0;
	d.ssp = Number(fields, "ssp", d.ssp) != 0;
	d.le = Number(fields, "le", d.le) != 0;
	d.secure = Number(fields, "secure", d.secure) != 0;
	d.name = Text(fields, "name");
	d.major = Number(fields, "major", d.major);
	d.minor = Number(fields, "minor", d.minor);
	fDefaults = d;
}


std::vector<Bond>
BondStore::All()
{
	std::lock_guard<std::mutex> locked(fLock);
	return fBonds;
}


bool
BondStore::Find(const std::string& address, Bond* bond)
{
	std::lock_guard<std::mutex> locked(fLock);
	for (const Bond& known : fBonds) {
		if (known.address == address) {
			if (bond != NULL)
				*bond = known;
			return true;
		}
	}
	return false;
}


status_t
BondStore::Put(const Bond& bond)
{
	if (!IsAddress(bond.address))
		return B_BAD_VALUE;
	std::ostringstream text;
	text << "name=" << OneLine(bond.name)
		<< "\nkey=" << ToHex(bond.key, sizeof(bond.key))
		<< "\nkey_type=" << (int)bond.keyType
		<< "\npin_length=" << (int)bond.pinLength
		<< "\nparser=" << bond.parser
		<< "\nvendor=" << bond.vendor
		<< "\nproduct=" << bond.product
		<< "\nversion=" << bond.version
		<< "\ncountry=" << (int)bond.country
		<< "\nsubclass=" << (int)bond.subclass
		<< "\ndescriptor="
		<< ToHex(bond.descriptor.data(), bond.descriptor.size()) << "\n";

	std::lock_guard<std::mutex> locked(fLock);
	bool replaced = false;
	for (Bond& known : fBonds) {
		if (known.address == bond.address) {
			known = bond;
			replaced = true;
		}
	}
	if (!replaced)
		fBonds.push_back(bond);
	return Write(bond.address, text.str());
}


void
BondStore::Remove(const std::string& address)
{
	if (!IsAddress(address))
		return;
	std::lock_guard<std::mutex> locked(fLock);
	for (size_t i = 0; i < fBonds.size(); i++) {
		if (fBonds[i].address == address) {
			fBonds.erase(fBonds.begin() + i);
			unlink((fDirectory + "/" + address).c_str());
			return;
		}
	}
}


AdapterDefaults
BondStore::Defaults()
{
	std::lock_guard<std::mutex> locked(fLock);
	return fDefaults;
}


status_t
BondStore::SetDefaults(const AdapterDefaults& d)
{
	std::ostringstream text;
	text << "powered=" << d.powered
		<< "\nconnectable=" << d.connectable
		<< "\npairable=" << d.pairable
		<< "\ndiscoverable=" << d.discoverable
		<< "\nssp=" << d.ssp
		<< "\nle=" << d.le
		<< "\nsecure=" << d.secure
		<< "\nname=" << OneLine(d.name)
		<< "\nmajor=" << d.major
		<< "\nminor=" << d.minor << "\n";
	std::lock_guard<std::mutex> locked(fLock);
	fDefaults = d;
	return Write("settings", text.str());
}


status_t
BondStore::Write(const std::string& file, const std::string& text)
{
	if (mkdir(fDirectory.c_str(), 0700) != 0 && errno != EEXIST)
		return B_FROM_POSIX_ERROR(errno);
	std::string path = fDirectory + "/" + file;
	std::string temporary = fDirectory + "/.new";
	int fd = open(temporary.c_str(),
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	bool ok = write(fd, text.data(), text.size()) == (ssize_t)text.size()
		&& fsync(fd) == 0;
	int saved = errno;
	close(fd);
	if (ok && rename(temporary.c_str(), path.c_str()) == 0)
		return B_OK;
	if (ok)
		saved = errno;
	unlink(temporary.c_str());
	return B_FROM_POSIX_ERROR(saved);
}
