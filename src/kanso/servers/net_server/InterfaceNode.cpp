#include "InterfaceNode.h"

#include <arpa/inet.h>
#include <stdlib.h>
#include <string.h>

#include <sstream>

namespace kanso {
namespace {

const char* kHead = "interface 1";
const char* kNumbers[] = {"flags", "metric", "mtu"};
const char* kExtras[] = {"peer", "broadcast", "gateway"};


bool
IsAddress(const std::string& text)
{
	unsigned char bytes[16];
	return inet_pton(AF_INET, text.c_str(), bytes) == 1
		|| inet_pton(AF_INET6, text.c_str(), bytes) == 1;
}


// The family is a number in a message and a word in the settings file.
int
FamilyOf(const BMessage& address)
{
	int32 number = 0;
	const char* word = NULL;
	if (address.FindInt32("family", &number) == B_OK)
		return number;
	if (address.FindString("family", &word) == B_OK)
		return strcmp(word, "inet6") == 0 ? AF_INET6 : AF_INET;
	return AF_INET;
}

} // namespace


bool
ValidNameServer(const std::string& text)
{
	unsigned char bytes[16];
	if (inet_pton(AF_INET, text.c_str(), bytes) == 1)
		return bytes[0] != 0 && bytes[0] < 224;
	static const unsigned char kNone[16] = {};
	return inet_pton(AF_INET6, text.c_str(), bytes) == 1 && bytes[0] != 0xff
		&& memcmp(bytes, kNone, sizeof(kNone)) != 0;
}


bool
ValidDomain(const std::string& text)
{
	if (text.empty())
		return true;
	if (text.size() > 253 || text.front() == '.' || text.front() == '-'
		|| text.find("..") != std::string::npos)
		return false;
	return text.find_first_not_of("abcdefghijklmnopqrstuvwxyz"
		"ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789.-") == std::string::npos;
}


FixedDns
DnsOf(const BMessage& settings)
{
	FixedDns dns;
	const char* text = NULL;
	for (int32 i = 0; settings.FindString("nameserver", i, &text) == B_OK;
			i++) {
		if (ValidNameServer(text) && dns.servers.size() < 3)
			dns.servers.push_back(text);
	}
	if (!dns.servers.empty() && settings.FindString("domain", &text) == B_OK
		&& ValidDomain(text))
		dns.domain = text;
	return dns;
}


void
SetDns(BMessage& settings, const FixedDns& dns)
{
	settings.RemoveName("nameserver");
	settings.RemoveName("domain");
	for (const std::string& server : dns.servers)
		settings.AddString("nameserver", server.c_str());
	if (!dns.servers.empty() && !dns.domain.empty())
		settings.AddString("domain", dns.domain.c_str());
}


std::string
InterfaceNode(const BMessage& settings)
{
	std::string text = std::string(kHead) + "\n";
	bool disabled = false;
	if (settings.FindBool("disabled", &disabled) == B_OK && disabled)
		text += "disabled=1\n";
	for (const char* name : kNumbers) {
		int32 number = 0;
		if (settings.FindInt32(name, &number) == B_OK)
			text += std::string(name) + "=" + std::to_string(number) + "\n";
	}
	BMessage address;
	for (int32 i = 0; settings.FindMessage("address", i, &address) == B_OK;
			i++) {
		text += FamilyOf(address) == AF_INET6 ? "address=inet6"
			: "address=inet";
		bool automatic = false;
		address.FindBool("auto_config", &automatic);
		const char* value = NULL;
		if (automatic)
			text += " auto";
		else if (address.FindString("address", &value) == B_OK) {
			text += std::string(" ") + value;
			if (address.FindString("mask", &value) == B_OK)
				text += std::string(" ") + value;
			for (const char* name : kExtras) {
				if (address.FindString(name, &value) == B_OK)
					text += std::string(" ") + name + "=" + value;
			}
		} else
			text += " off";
		text += "\n";
	}
	FixedDns dns = DnsOf(settings);
	for (const std::string& server : dns.servers)
		text += "nameserver=" + server + "\n";
	if (!dns.domain.empty())
		text += "domain=" + dns.domain + "\n";
	return text;
}


bool
ReadInterfaceNode(const std::string& text, const char* device,
	BMessage* settings)
{
	std::istringstream lines(text);
	std::string line;
	if (!std::getline(lines, line) || line != kHead)
		return false;
	BMessage read;
	FixedDns dns;
	read.AddString("device", device);
	while (std::getline(lines, line)) {
		size_t equals = line.find('=');
		if (equals == std::string::npos)
			return false;
		std::string key = line.substr(0, equals);
		std::string value = line.substr(equals + 1);
		if (key == "address") {
			std::istringstream words(value);
			std::string family, first, word;
			words >> family >> first;
			if ((family != "inet" && family != "inet6") || first.empty())
				return false;
			BMessage address;
			address.AddInt32("family", family == "inet" ? AF_INET : AF_INET6);
			if (first == "auto")
				address.AddBool("auto_config", true);
			else if (first != "off") {
				if (!IsAddress(first))
					return false;
				address.AddString("address", first.c_str());
				bool mask = false;
				while (words >> word) {
					size_t at = word.find('=');
					if (at == std::string::npos) {
						if (mask)
							return false;
						mask = true;
						address.AddString("mask", word.c_str());
						continue;
					}
					std::string name = word.substr(0, at);
					if ((name != "peer" && name != "broadcast"
							&& name != "gateway")
						|| !IsAddress(word.substr(at + 1)))
						return false;
					address.AddString(name.c_str(),
						word.substr(at + 1).c_str());
				}
			}
			read.AddMessage("address", &address);
		} else if (key == "nameserver") {
			if (!ValidNameServer(value) || dns.servers.size() == 3)
				return false;
			dns.servers.push_back(value);
		} else if (key == "domain") {
			if (!ValidDomain(value))
				return false;
			dns.domain = value;
		} else if (key == "disabled")
			read.AddBool("disabled", value == "1");
		else if (key == "flags" || key == "metric" || key == "mtu")
			read.AddInt32(key.c_str(), atoi(value.c_str()));
		else
			return false;
	}
	SetDns(read, dns);
	*settings = read;
	return true;
}

} // namespace kanso
