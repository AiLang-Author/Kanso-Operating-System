#include "UsbIds.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <fstream>
#include <map>
#include <string>

namespace kanso {
namespace camera {

namespace {

const char* kUsbIds[] = {
	"/usr/share/hwdata/usb.ids",
	"/usr/share/misc/usb.ids",
	"/usr/share/usb.ids",
	nullptr
};

struct Table {
	bool loaded = false;
	std::map<uint32_t, std::string> vendors;
	std::map<uint32_t, std::string> products;
};

bool
split_id(const std::string& line, uint32_t* id, std::string* name)
{
	size_t i = 0;
	while (i < line.size()
		&& isxdigit(static_cast<unsigned char>(line[i])))
		i++;
	if (i == 0)
		return false;
	char* end = nullptr;
	unsigned long value = strtoul(line.c_str(), &end, 16);
	if (end != line.c_str() + i)
		return false;
	*id = static_cast<uint32_t>(value);
	while (i < line.size()
		&& isspace(static_cast<unsigned char>(line[i])))
		i++;
	*name = line.substr(i);
	return !name->empty();
}

void
load_file(const char* path, Table* table)
{
	std::ifstream in(path);
	if (!in)
		return;
	std::string line;
	uint32_t vendor = 0;
	bool haveVendor = false;
	while (std::getline(in, line)) {
		if (!line.empty() && line.back() == '\r')
			line.pop_back();
		if (line.empty() || line[0] == '#')
			continue;
		// An interface name is indented twice. The product is one tab.
		if (line[0] == '\t' && line.size() > 1 && line[1] == '\t')
			continue;
		uint32_t id = 0;
		std::string name;
		if (line[0] == '\t') {
			if (!haveVendor || !split_id(line.substr(1), &id, &name))
				continue;
			table->products[(vendor << 16) | (id & 0xffff)] = name;
			continue;
		}
		if (!split_id(line, &id, &name))
			continue;
		vendor = id & 0xffff;
		haveVendor = true;
		table->vendors[vendor] = name;
	}
}

Table&
ids()
{
	static Table table;
	if (table.loaded)
		return table;
	table.loaded = true;
	for (int i = 0; kUsbIds[i] != nullptr; i++) {
		load_file(kUsbIds[i], &table);
		if (!table.vendors.empty())
			break;
	}
	return table;
}

bool
read_line(const std::string& path, std::string* out)
{
	FILE* file = fopen(path.c_str(), "r");
	if (file == nullptr)
		return false;
	char buf[256];
	if (fgets(buf, sizeof(buf), file) == nullptr) {
		fclose(file);
		return false;
	}
	fclose(file);
	size_t n = strlen(buf);
	while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r'
			|| buf[n - 1] == ' ' || buf[n - 1] == '\t'))
		n--;
	out->assign(buf, n);
	return !out->empty();
}

bool
parse_hex(const std::string& text, uint32_t* out)
{
	if (text.empty())
		return false;
	char* end = nullptr;
	unsigned long value = strtoul(text.c_str(), &end, 16);
	if (end == text.c_str())
		return false;
	*out = static_cast<uint32_t>(value);
	return true;
}

void
keep_serial(const std::string& raw, std::string* serial)
{
	serial->clear();
	for (size_t i = 0; i < raw.size() && serial->size() < 32; i++) {
		unsigned char c = static_cast<unsigned char>(raw[i]);
		if (isalnum(c) || c == '-' || c == '_')
			serial->push_back(static_cast<char>(c));
	}
}

std::string
parent_dir(const std::string& path)
{
	size_t slash = path.rfind('/');
	if (slash == std::string::npos || slash == 0)
		return std::string();
	return path.substr(0, slash);
}

std::string
base_name(const std::string& path)
{
	size_t slash = path.rfind('/');
	if (slash == std::string::npos)
		return path;
	return path.substr(slash + 1);
}

bool
has_video_interface(const std::string& usbDir)
{
	DIR* dir = opendir(usbDir.c_str());
	if (dir == nullptr)
		return false;
	bool found = false;
	while (dirent* ent = readdir(dir)) {
		if (strchr(ent->d_name, ':') == nullptr)
			continue;
		std::string cls;
		if (!read_line(usbDir + "/" + ent->d_name + "/bInterfaceClass", &cls))
			continue;
		if (cls == "0e" || cls == "0E") {
			found = true;
			break;
		}
	}
	closedir(dir);
	return found;
}

void
fill_bus_id(const std::string& usbDir, std::string* busId, bool* cameraMic)
{
	if (cameraMic != nullptr)
		*cameraMic = has_video_interface(usbDir);
	if (busId == nullptr)
		return;
	busId->clear();
	std::string devpath;
	if (!read_line(usbDir + "/devpath", &devpath))
		return;
	std::string port;
	for (size_t i = 0; i < devpath.size() && port.size() < 32; i++) {
		unsigned char c = static_cast<unsigned char>(devpath[i]);
		if ((c >= '0' && c <= '9') || c == '.')
			port.push_back(static_cast<char>(c));
	}
	std::string controller = base_name(parent_dir(parent_dir(usbDir)));
	if (controller.empty() || port.empty())
		return;
	*busId = "usb-" + controller + "-" + port;
}

}  // namespace

std::string
usb_device_name(uint32_t vendor, uint32_t product)
{
	Table& table = ids();
	auto vendorIt = table.vendors.find(vendor & 0xffff);
	auto productIt = table.products.find(
		((vendor & 0xffff) << 16) | (product & 0xffff));
	if (vendorIt == table.vendors.end() || productIt == table.products.end())
		return std::string();
	std::string name = vendorIt->second + " " + productIt->second;
	if (name.size() > 120)
		name.resize(120);
	return name;
}

bool
usb_identity_from(const std::string& sysfsDir, uint32_t* vendor,
	uint32_t* product, std::string* serial, std::string* busId,
	bool* cameraMic)
{
	if (vendor == nullptr || product == nullptr || serial == nullptr)
		return false;
	std::string dir = sysfsDir;
	for (int hop = 0; hop < 8 && !dir.empty(); hop++) {
		std::string vendorText;
		std::string productText;
		if (read_line(dir + "/idVendor", &vendorText)
			&& read_line(dir + "/idProduct", &productText)
			&& parse_hex(vendorText, vendor)
			&& parse_hex(productText, product)) {
			std::string raw;
			if (!read_line(dir + "/serial", &raw))
				raw.clear();
			keep_serial(raw, serial);
			fill_bus_id(dir, busId, cameraMic);
			return true;
		}
		dir = parent_dir(dir);
	}
	return false;
}

bool
usb_identity(const std::string& videoNode, uint32_t* vendor,
	uint32_t* product, std::string* serial)
{
	const char* base = strrchr(videoNode.c_str(), '/');
	base = base == nullptr ? videoNode.c_str() : base + 1;
	if (base[0] == '\0')
		return false;
	std::string link = std::string("/sys/class/video4linux/") + base
		+ "/device";
	char* resolved = realpath(link.c_str(), nullptr);
	if (resolved == nullptr)
		return false;
	std::string dir(resolved);
	free(resolved);
	return usb_identity_from(dir, vendor, product, serial, nullptr, nullptr);
}

}  // namespace camera
}  // namespace kanso
