#include "PrinterFinder.h"

#include <arpa/inet.h>
#include <dirent.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <utility>

namespace {

const int kTypeA = 1;
const int kTypePtr = 12;
const int kTypeTxt = 16;
const int kTypeSrv = 33;
const char* const kIpp = "_ipp._tcp.local";
const char* const kIpps = "_ipps._tcp.local";
// Port 9100 of older printers, which want data from their own driver.
const char* const kRaw = "_pdl-datastream._tcp.local";
const size_t kMostServices = 64;
const size_t kMostText = 64;


int
Get16(const unsigned char* data)
{
	return data[0] << 8 | data[1];
}


// Reads a name at offset and moves offset past it. The first label keeps its
// dots: an instance may be called "Brother HL-2.1". Pointers may only go
// back, so a hostile packet cannot loop.
bool
ReadName(const unsigned char* data, size_t size, size_t& offset,
	std::string& out)
{
	out.clear();
	size_t at = offset;
	size_t lowest = offset;
	bool jumped = false;
	while (at < size) {
		unsigned char length = data[at];
		if (length == 0) {
			if (!jumped)
				offset = at + 1;
			return true;
		}
		if ((length & 0xc0) == 0xc0) {
			if (at + 1 >= size)
				return false;
			size_t target = (size_t)(length & 0x3f) << 8 | data[at + 1];
			if (target >= lowest)
				return false;
			if (!jumped)
				offset = at + 2;
			jumped = true;
			lowest = target;
			at = target;
			continue;
		}
		if ((length & 0xc0) != 0 || at + 1 + length > size
			|| out.size() + length > 255)
			return false;
		if (!out.empty())
			out += '.';
		out.append((const char*)data + at + 1, length);
		at += 1 + length;
	}
	return false;
}


bool
Same(const std::string& a, const std::string& b)
{
	return strcasecmp(a.c_str(), b.c_str()) == 0;
}


// "Brother._ipp._tcp.local" belongs to service "_ipp._tcp.local".
bool
EndsWith(const std::string& name, const char* service)
{
	size_t length = strlen(service);
	return name.size() > length + 1
		&& name[name.size() - length - 1] == '.'
		&& strcasecmp(name.c_str() + name.size() - length, service) == 0;
}


std::string
TextValue(const std::vector<std::string>& text, const char* key)
{
	size_t length = strlen(key);
	for (size_t i = 0; i < text.size(); i++) {
		if (text[i].size() > length && text[i][length] == '='
			&& strncasecmp(text[i].c_str(), key, length) == 0)
			return text[i].substr(length + 1);
	}
	return std::string();
}


// The name and place are shown on the screen and kept in files.
std::string
Clean(const std::string& in)
{
	std::string out;
	for (size_t i = 0; i < in.size(); i++) {
		unsigned char c = (unsigned char)in[i];
		if (c >= 0x20 && c != 0x7f)
			out += in[i];
	}
	return out;
}


// The path goes into a URI that is handed to CUPS.
bool
PathOk(const std::string& path)
{
	if (path.empty() || path.size() > 200)
		return false;
	for (size_t i = 0; i < path.size(); i++) {
		unsigned char c = (unsigned char)path[i];
		bool plain = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || strchr("/_-.", c) != NULL;
		if (!plain)
			return false;
	}
	return path.find("..") == std::string::npos;
}


// MFG and MDL as the printer would say them on a cable. The text may come
// from anybody on the network.
std::string
DeviceId(const std::vector<std::string>& text)
{
	std::string maker = TextValue(text, "usb_MFG");
	std::string model = TextValue(text, "usb_MDL");
	if (maker.empty() || model.empty()) {
		// "Brother HL-2270DW series"
		std::string full = TextValue(text, "ty");
		size_t space = full.find(' ');
		if (space == std::string::npos)
			return std::string();
		maker = full.substr(0, space);
		model = full.substr(space + 1);
	}
	std::string commands = TextValue(text, "usb_CMD");
	std::string id = "MFG:" + maker + "\nMDL:" + model + "\n";
	if (!commands.empty())
		id += "CMD:" + commands + "\n";
	std::string out;
	for (size_t i = 0; i < id.size() && out.size() < 300; i++) {
		unsigned char c = (unsigned char)id[i];
		if (c == '\n')
			out += ';';
		else if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || (c != 0 && strchr(" ,-_.:+/()", c)))
			out += (char)c;
	}
	return out;
}


bool
Driverless(const std::vector<std::string>& text)
{
	std::string formats = TextValue(text, "pdl");
	return formats.find("image/urf") != std::string::npos
		|| formats.find("image/pwg-raster") != std::string::npos
		|| formats.find("application/pdf") != std::string::npos;
}


void
Describe(FoundPrinter& printer, const std::string& name,
	const std::vector<std::string>& text)
{
	printer.name = Clean(name);
	printer.model = Clean(TextValue(text, "ty"));
	if (printer.model.empty())
		printer.model = printer.name;
	printer.uuid = Clean(TextValue(text, "UUID"));
	printer.place = Clean(TextValue(text, "note"));
	printer.color = Same(TextValue(text, "Color"), "T");
	printer.deviceId = DeviceId(text);
}


int
Rank(const FoundPrinter& printer)
{
	return (printer.driverless ? 8 : 0) + (printer.cable ? 4 : 0)
		+ (printer.uri.compare(0, 5, "ipps:") == 0 ? 2 : 0)
		+ (printer.uri.compare(0, 7, "socket:") == 0 ? 1 : 0);
}


void
AddQuestion(std::string& packet, const char* name)
{
	const char* at = name;
	while (*at != '\0') {
		const char* dot = strchr(at, '.');
		size_t length = dot != NULL ? (size_t)(dot - at) : strlen(at);
		packet += (char)length;
		packet.append(at, length);
		at += length + (dot != NULL ? 1 : 0);
	}
	packet += '\0';
	packet += '\0';
	packet += (char)kTypePtr;
	// The top bit asks for an answer to this socket alone.
	packet += (char)0x80;
	packet += (char)1;
}


int64_t
Now()
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64_t)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}

}  // namespace


PrinterFinder::Service&
PrinterFinder::ServiceFor(const std::string& instance)
{
	for (size_t i = 0; i < fServices.size(); i++) {
		if (Same(fServices[i].instance, instance))
			return fServices[i];
	}
	Service service;
	service.instance = instance;
	service.port = 0;
	service.type = EndsWith(instance, kIpps) ? kIpps
		: EndsWith(instance, kRaw) ? kRaw : kIpp;
	fServices.push_back(service);
	return fServices.back();
}


void
PrinterFinder::Read(const unsigned char* data, size_t size)
{
	if (size < 12 || (data[2] & 0x80) == 0)
		return;
	int questions = Get16(data + 4);
	int records = Get16(data + 6) + Get16(data + 8) + Get16(data + 10);
	size_t offset = 12;
	std::string name;
	for (int i = 0; i < questions; i++) {
		if (!ReadName(data, size, offset, name) || offset + 4 > size)
			return;
		offset += 4;
	}
	for (int i = 0; i < records; i++) {
		if (!ReadName(data, size, offset, name) || offset + 10 > size)
			return;
		int type = Get16(data + offset);
		size_t length = (size_t)Get16(data + offset + 8);
		offset += 10;
		if (offset + length > size)
			return;
		size_t body = offset;
		size_t end = offset + length;
		offset = end;

		if (type == kTypeA && length == 4) {
			char ip[INET_ADDRSTRLEN];
			if (inet_ntop(AF_INET, data + body, ip, sizeof(ip)) == NULL)
				continue;
			bool known = false;
			for (size_t j = 0; j < fAddresses.size() && !known; j++)
				known = Same(fAddresses[j].host, name);
			if (!known && fAddresses.size() < kMostServices) {
				Address address;
				address.host = name;
				address.ip = ip;
				fAddresses.push_back(address);
			}
			continue;
		}
		if (type != kTypeSrv && type != kTypeTxt)
			continue;
		if ((!EndsWith(name, kIpp) && !EndsWith(name, kIpps)
				&& !EndsWith(name, kRaw))
			|| fServices.size() >= kMostServices)
			continue;
		if (type == kTypeSrv && length > 6) {
			std::string host;
			size_t at = body + 6;
			if (!ReadName(data, size, at, host))
				continue;
			Service& service = ServiceFor(name);
			service.port = Get16(data + body + 4);
			service.host = host;
		} else if (type == kTypeTxt) {
			std::vector<std::string> text;
			size_t at = body;
			while (at < end && text.size() < kMostText) {
				size_t part = data[at++];
				if (at + part > end)
					break;
				text.push_back(std::string((const char*)data + at, part));
				at += part;
			}
			ServiceFor(name).text = text;
		}
	}
}


std::vector<FoundPrinter>
PrinterFinder::Printers() const
{
	std::vector<FoundPrinter> found;
	for (size_t i = 0; i < fServices.size(); i++) {
		const Service& service = fServices[i];
		if (service.port <= 0)
			continue;
		std::string ip;
		for (size_t j = 0; j < fAddresses.size(); j++) {
			if (Same(fAddresses[j].host, service.host))
				ip = fAddresses[j].ip;
		}
		if (ip.empty())
			continue;
		FoundPrinter printer;
		printer.cable = false;
		Describe(printer, service.instance.substr(0,
			service.instance.size() - service.type.size() - 1), service.text);
		std::string address = ip + ":" + std::to_string(service.port);
		if (service.type == kRaw) {
			printer.driverless = false;
			printer.uri = "socket://" + address;
		} else {
			std::string path = TextValue(service.text, "rp");
			if (path.empty())
				path = "ipp/print";
			if (path[0] == '/')
				path.erase(0, 1);
			if (!PathOk(path))
				continue;
			printer.driverless = Driverless(service.text);
			printer.uri = (service.type == kIpps ? "ipps://" : "ipp://")
				+ address + "/" + path;
		}
		found.push_back(printer);
	}
	return Merge(found);
}


// Printers add their network address to the name they announce, "Brother
// HL-L2350DW series [3c2af4000001]". Over USB they leave it out.
static std::string
PlainName(const std::string& name)
{
	size_t bracket = name.rfind(" [");
	return bracket != std::string::npos && bracket > 0 && name.back() == ']'
		? name.substr(0, bracket) : name;
}


std::vector<FoundPrinter>
PrinterFinder::Merge(const std::vector<FoundPrinter>& all)
{
	std::vector<FoundPrinter> merged;
	for (size_t i = 0; i < all.size(); i++) {
		const FoundPrinter& printer = all[i];
		FoundPrinter* known = NULL;
		for (size_t j = 0; j < merged.size() && known == NULL; j++) {
			bool same = !printer.uuid.empty() && !merged[j].uuid.empty()
				? Same(merged[j].uuid, printer.uuid)
				: merged[j].cable != printer.cable
					? Same(PlainName(merged[j].name), PlainName(printer.name))
					: Same(merged[j].name, printer.name);
			if (same)
				known = &merged[j];
		}
		if (known == NULL) {
			merged.push_back(printer);
			continue;
		}
		FoundPrinter other = printer;
		if (Rank(printer) > Rank(*known))
			std::swap(*known, other);
		// The other way may know more.
		if (known->uuid.empty())
			known->uuid = other.uuid;
		if (known->place.empty())
			known->place = other.place;
	}
	return merged;
}


std::vector<FoundPrinter>
PrinterFinder::ReadCable(const char* folder)
{
	std::vector<FoundPrinter> found;
	DIR* directory = opendir(folder);
	if (directory == NULL)
		return found;
	while (struct dirent* entry = readdir(directory)) {
		if (entry->d_name[0] == '.' || found.size() >= kMostServices)
			continue;
		FILE* file = fopen((std::string(folder) + "/" + entry->d_name).c_str(),
			"re");
		if (file == NULL)
			continue;
		int port = 0;
		std::string name;
		std::vector<std::string> text;
		char line[1024];
		while (fgets(line, sizeof(line), file) != NULL) {
			line[strcspn(line, "\n")] = '\0';
			if (strncmp(line, "port=", 5) == 0)
				port = atoi(line + 5);
			else if (strncmp(line, "name=", 5) == 0)
				name = line + 5;
			else if (strncmp(line, "txt=", 4) == 0 && text.size() < kMostText)
				text.push_back(line + 4);
		}
		fclose(file);
		std::string path = TextValue(text, "rp");
		if (port <= 0 || port > 65535 || !PathOk(path))
			continue;
		// ipp-usb marks its names. The printer is the same one.
		size_t mark = name.rfind(" (USB");
		if (mark != std::string::npos && mark > 0)
			name.resize(mark);
		FoundPrinter printer;
		Describe(printer, name, text);
		printer.driverless = Driverless(text);
		printer.cable = true;
		printer.uri = "ipp://localhost:" + std::to_string(port) + "/" + path;
		found.push_back(printer);
	}
	closedir(directory);
	return Merge(found);
}


std::vector<FoundPrinter>
PrinterFinder::Find(int waitMs)
{
	PrinterFinder finder;
	std::vector<struct pollfd> sockets;
	struct sockaddr_in group;
	memset(&group, 0, sizeof(group));
	group.sin_family = AF_INET;
	group.sin_port = htons(5353);
	group.sin_addr.s_addr = inet_addr("224.0.0.251");

	std::string question(12, '\0');
	question[5] = 3;
	AddQuestion(question, kIpp);
	AddQuestion(question, kIpps);
	AddQuestion(question, kRaw);

	struct ifaddrs* list = NULL;
	if (getifaddrs(&list) != 0)
		return finder.Printers();
	for (struct ifaddrs* at = list; at != NULL; at = at->ifa_next) {
		if (at->ifa_addr == NULL || at->ifa_addr->sa_family != AF_INET
			|| (at->ifa_flags & IFF_UP) == 0
			|| (at->ifa_flags & IFF_MULTICAST) == 0)
			continue;
		int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		if (fd < 0)
			continue;
		struct sockaddr_in local = *(struct sockaddr_in*)at->ifa_addr;
		local.sin_port = 0;
		unsigned char hops = 255;
		setsockopt(fd, IPPROTO_IP, IP_MULTICAST_IF, &local.sin_addr,
			sizeof(local.sin_addr));
		setsockopt(fd, IPPROTO_IP, IP_MULTICAST_TTL, &hops, sizeof(hops));
		if (bind(fd, (struct sockaddr*)&local, sizeof(local)) != 0) {
			close(fd);
			continue;
		}
		struct pollfd entry;
		entry.fd = fd;
		entry.events = POLLIN;
		entry.revents = 0;
		sockets.push_back(entry);
	}
	freeifaddrs(list);

	// Wi-Fi drops multicast packets, so ask three times.
	int64_t start = Now();
	int asked = 0;
	for (;;) {
		int64_t passed = Now() - start;
		if (passed >= waitMs || sockets.empty())
			break;
		if (asked < 3 && passed >= asked * waitMs / 4) {
			for (size_t i = 0; i < sockets.size(); i++) {
				sendto(sockets[i].fd, question.data(), question.size(), 0,
					(struct sockaddr*)&group, sizeof(group));
			}
			asked++;
		}
		int64_t next = asked < 3 ? asked * waitMs / 4 : waitMs;
		int wait = (int)(next - passed);
		if (poll(&sockets[0], sockets.size(), wait > 0 ? wait : 0) <= 0)
			continue;
		for (size_t i = 0; i < sockets.size(); i++) {
			if ((sockets[i].revents & POLLIN) == 0)
				continue;
			unsigned char data[9000];
			ssize_t size = recv(sockets[i].fd, data, sizeof(data), 0);
			if (size > 0)
				finder.Read(data, (size_t)size);
		}
	}
	for (size_t i = 0; i < sockets.size(); i++)
		close(sockets[i].fd);
	return finder.Printers();
}
