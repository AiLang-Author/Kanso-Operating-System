/*
 * The settings of one network interface as text for the settings database,
 * and the name servers chosen by hand. A node is a list of lines:
 *
 *	interface 1
 *	address=inet auto
 *	address=inet 192.168.1.5 255.255.255.0 gateway=192.168.1.1
 *	nameserver=9.9.9.9
 *	domain=home.example
 */
#ifndef KANSO_INTERFACE_NODE_H
#define KANSO_INTERFACE_NODE_H

#include <string>
#include <vector>

#include <Message.h>

namespace kanso {

// Name servers in an interface's settings. None means automatic.
struct FixedDns {
	std::vector<std::string>	servers;
	std::string					domain;
};

// An IPv4 or IPv6 address and nothing else.
bool		ValidNameServer(const std::string& text);
// One name, as a search domain. Empty is valid: none.
bool		ValidDomain(const std::string& text);

FixedDns	DnsOf(const BMessage& settings);
void		SetDns(BMessage& settings, const FixedDns& dns);

std::string	InterfaceNode(const BMessage& settings);
// False when a line is not known. A newer Kanso may have written it.
bool		ReadInterfaceNode(const std::string& text, const char* device,
				BMessage* settings);

} // namespace kanso

#endif
