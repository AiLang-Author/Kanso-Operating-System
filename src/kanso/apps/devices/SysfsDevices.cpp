#include "SysfsDevices.h"

#include <zlib.h>

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <system_error>
#include <filesystem>

namespace fs = std::filesystem;

namespace {

struct IdTable {
	std::map<uint32_t, std::string> vendors;
	std::map<uint32_t, std::string> devices;
};

std::string
trim(std::string text)
{
	while (!text.empty() && (text.back() == '\n' || text.back() == '\r'
			|| text.back() == ' ' || text.back() == '\t'))
		text.pop_back();
	size_t start = 0;
	while (start < text.size()
		&& (text[start] == ' ' || text[start] == '\t'))
		start++;
	return text.substr(start);
}

std::string
read_text(const fs::path& path)
{
	std::ifstream in(path);
	if (!in)
		return std::string();
	std::string line;
	std::getline(in, line);
	return trim(line);
}

bool
parse_hex(const std::string& text, uint32_t& out)
{
	if (text.empty())
		return false;
	char* end = nullptr;
	unsigned long value = std::strtoul(text.c_str(), &end, 16);
	if (end == text.c_str())
		return false;
	out = static_cast<uint32_t>(value);
	return true;
}

std::string
hex4(uint32_t value)
{
	char buf[8];
	std::snprintf(buf, sizeof(buf), "%04x", value & 0xffff);
	return buf;
}

bool
is_bdf(const std::string& name)
{
	if (name.size() != 12 || name[4] != ':' || name[7] != ':' || name[10] != '.')
		return false;
	for (size_t i = 0; i < name.size(); i++) {
		if (i == 4 || i == 7 || i == 10)
			continue;
		unsigned char c = static_cast<unsigned char>(name[i]);
		if (i == 11) {
			if (c < '0' || c > '7')
				return false;
			continue;
		}
		if (!std::isxdigit(c))
			return false;
	}
	return true;
}

bool
split_id(const std::string& line, uint32_t& id, std::string& name)
{
	size_t i = 0;
	while (i < line.size() && std::isxdigit(static_cast<unsigned char>(line[i])))
		i++;
	if (i == 0)
		return false;
	id = static_cast<uint32_t>(std::strtoul(line.substr(0, i).c_str(), nullptr, 16));
	while (i < line.size() && std::isspace(static_cast<unsigned char>(line[i])))
		i++;
	name = line.substr(i);
	return !name.empty();
}

bool
read_line(gzFile file, std::string& line)
{
	line.clear();
	char part[512];
	while (gzgets(file, part, sizeof(part)) != NULL) {
		line += part;
		if (line.back() == '\n') {
			line.pop_back();
			return true;
		}
	}
	return !line.empty();
}


void
load_ids(const std::string& path, IdTable& table)
{
	if (path.empty())
		return;
	// The image has pci.ids compressed. gzopen reads plain files too.
	gzFile in = gzopen(path.c_str(), "re");
	if (in == NULL)
		return;
	std::string line;
	uint32_t vendor = 0;
	bool haveVendor = false;
	while (read_line(in, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.empty() || line[0] == '#')
			continue;
		if (line[0] == '\t' && line.size() > 1 && line[1] == '\t')
			continue;
		uint32_t id = 0;
		std::string name;
		if (line[0] == '\t') {
			if (!haveVendor || !split_id(line.substr(1), id, name))
				continue;
			table.devices[(vendor << 16) | (id & 0xffff)] = name;
			continue;
		}
		if (!split_id(line, id, name))
			continue;
		vendor = id & 0xffff;
		haveVendor = true;
		table.vendors[vendor] = name;
	}
	gzclose(in);
}

std::string
vendor_name(const IdTable& table, uint32_t vendor)
{
	auto it = table.vendors.find(vendor & 0xffff);
	if (it == table.vendors.end())
		return std::string();
	return it->second;
}

std::string
device_name(const IdTable& table, uint32_t vendor, uint32_t device)
{
	auto it = table.devices.find(((vendor & 0xffff) << 16) | (device & 0xffff));
	if (it == table.devices.end())
		return std::string();
	return it->second;
}

std::string
driver_name(const fs::path& deviceDir)
{
	fs::path driver = deviceDir / "driver";
	std::error_code ec;
	if (fs::is_symlink(driver, ec)) {
		fs::path target = fs::read_symlink(driver, ec);
		if (ec)
			return "unknown";
		std::string name = target.filename().string();
		if (name.empty() || name == "." || name == "..")
			return "unknown";
		return name;
	}
	if (fs::is_regular_file(driver, ec)) {
		std::string text = read_text(driver);
		if (!text.empty())
			return text;
	}
	return "unknown";
}

std::string
parent_from_link(const std::string& deviceName, const fs::path& link)
{
	std::string parent;
	for (const fs::path& part : link) {
		std::string name = part.string();
		if (!is_bdf(name))
			continue;
		if (name == deviceName)
			break;
		parent = name;
	}
	return parent;
}

int
pci_category(uint32_t classCode)
{
	uint32_t base = (classCode >> 16) & 0xff;
	if (base <= 0x11)
		return static_cast<int>(base);
	return kSysfsCatGeneric;
}

int
usb_category(uint32_t deviceClass)
{
	switch (deviceClass) {
		case 0x01:
		case 0x0e:
			return kSysfsCatMultimedia;
		case 0x02:
			return kSysfsCatComm;
		case 0x03:
			return kSysfsCatInput;
		case 0x08:
			return kSysfsCatMass;
		case 0x09:
			return kSysfsCatBus;
		case 0xe0:
			return kSysfsCatWireless;
		case 0x00:
		default:
			return kSysfsCatGeneric;
	}
}

std::string
usb_parent(const std::string& name)
{
	if (name.compare(0, 3, "usb") == 0)
		return std::string();
	auto dash = name.find('-');
	if (dash == std::string::npos || dash == 0)
		return std::string();
	auto dot = name.rfind('.');
	if (dot != std::string::npos && dot > dash)
		return name.substr(0, dot);
	return "usb" + name.substr(0, dash);
}

void
add_pci(const fs::path& sysRoot, const IdTable& ids, std::vector<SysfsDevice>& out)
{
	fs::path dir = sysRoot / "bus" / "pci" / "devices";
	std::error_code ec;
	if (!fs::is_directory(dir, ec))
		return;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		std::string key = it->path().filename().string();
		std::error_code follow;
		if (!fs::is_directory(it->path(), follow))
			continue;
		uint32_t vendor = 0;
		uint32_t device = 0;
		uint32_t classCode = 0;
		if (!parse_hex(read_text(it->path() / "vendor"), vendor))
			continue;
		parse_hex(read_text(it->path() / "device"), device);
		parse_hex(read_text(it->path() / "class"), classCode);

		std::string manufacturer = vendor_name(ids, vendor);
		if (manufacturer.empty())
			manufacturer = hex4(vendor);
		std::string product = device_name(ids, vendor, device);
		if (product.empty())
			product = hex4(device);

		SysfsDevice item;
		item.key = key;
		item.name = manufacturer + " " + product;
		item.manufacturer = manufacturer;
		item.driver = driver_name(it->path());
		item.devPath = it->path().string();
		item.bus = kSysfsBusPci;
		item.category = pci_category(classCode);

		std::string parentFile = trim(read_text(it->path() / "parent"));
		if (!parentFile.empty())
			item.parentKey = parentFile;
		else if (fs::is_symlink(it->path(), follow)) {
			fs::path link = fs::read_symlink(it->path(), follow);
			if (!follow)
				item.parentKey = parent_from_link(key, link);
		}
		out.push_back(item);
	}
}

void
add_usb(const fs::path& sysRoot, const IdTable& ids, std::vector<SysfsDevice>& out)
{
	fs::path dir = sysRoot / "bus" / "usb" / "devices";
	std::error_code ec;
	if (!fs::is_directory(dir, ec))
		return;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		std::string key = it->path().filename().string();
		if (key.find(':') != std::string::npos)
			continue;
		std::error_code follow;
		if (!fs::is_directory(it->path(), follow))
			continue;
		uint32_t vendor = 0;
		uint32_t productId = 0;
		uint32_t deviceClass = 0;
		if (!parse_hex(read_text(it->path() / "idVendor"), vendor))
			continue;
		parse_hex(read_text(it->path() / "idProduct"), productId);
		parse_hex(read_text(it->path() / "bDeviceClass"), deviceClass);

		std::string sysManu = read_text(it->path() / "manufacturer");
		std::string sysProd = read_text(it->path() / "product");
		std::string manufacturer = sysManu;
		if (manufacturer.empty())
			manufacturer = vendor_name(ids, vendor);
		if (manufacturer.empty())
			manufacturer = hex4(vendor);
		std::string product = sysProd;
		if (product.empty())
			product = device_name(ids, vendor, productId);
		if (product.empty())
			product = hex4(productId);

		SysfsDevice item;
		item.key = key;
		if (!sysManu.empty() && !sysProd.empty())
			item.name = sysManu + " " + sysProd;
		else if (!sysProd.empty())
			item.name = sysProd;
		else if (!vendor_name(ids, vendor).empty()
			&& !device_name(ids, vendor, productId).empty())
			item.name = vendor_name(ids, vendor) + " "
				+ device_name(ids, vendor, productId);
		else
			item.name = manufacturer + " " + product;
		item.manufacturer = manufacturer;
		item.driver = driver_name(it->path());
		item.devPath = it->path().string();
		item.bus = kSysfsBusUsb;
		item.category = usb_category(deviceClass);
		item.parentKey = usb_parent(key);
		out.push_back(item);
	}
}

void
add_acpi(const fs::path& sysRoot, std::vector<SysfsDevice>& out)
{
	fs::path dir = sysRoot / "bus" / "acpi" / "devices";
	std::error_code ec;
	if (!fs::is_directory(dir, ec))
		return;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code follow;
		if (!fs::is_directory(it->path(), follow))
			continue;
		std::string key = it->path().filename().string();
		std::string hid = read_text(it->path() / "hid");
		SysfsDevice item;
		item.key = key;
		item.name = hid.empty() ? key : hid;
		item.manufacturer = "ACPI";
		item.driver = driver_name(it->path());
		item.devPath = it->path().string();
		item.bus = kSysfsBusAcpi;
		item.category = kSysfsCatAcpi;
		item.parentKey = read_text(it->path() / "parent");
		out.push_back(item);
	}
}

void
add_platform(const fs::path& sysRoot, std::vector<SysfsDevice>& out)
{
	fs::path dir = sysRoot / "bus" / "platform" / "devices";
	std::error_code ec;
	if (!fs::is_directory(dir, ec))
		return;
	for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
		std::error_code follow;
		if (!fs::is_directory(it->path(), follow))
			continue;
		SysfsDevice item;
		item.key = it->path().filename().string();
		item.name = item.key;
		item.manufacturer = "platform";
		item.driver = driver_name(it->path());
		item.devPath = it->path().string();
		std::string modalias = read_text(it->path() / "modalias");
		if (!modalias.empty())
			item.devPath += " " + modalias;
		item.bus = kSysfsBusPlatform;
		item.category = kSysfsCatGeneric;
		out.push_back(item);
	}
}

}  // namespace

std::vector<SysfsDevice>
parse_sysfs_devices(const std::string& sysRoot, const std::string& pciIdsPath,
	const std::string& usbIdsPath)
{
	std::vector<SysfsDevice> out;
	std::error_code ec;
	if (sysRoot.empty() || !fs::is_directory(sysRoot, ec))
		return out;
	IdTable pciIds;
	IdTable usbIds;
	load_ids(pciIdsPath, pciIds);
	load_ids(usbIdsPath, usbIds);
	add_pci(sysRoot, pciIds, out);
	add_usb(sysRoot, usbIds, out);
	add_acpi(sysRoot, out);
	add_platform(sysRoot, out);
	return out;
}
