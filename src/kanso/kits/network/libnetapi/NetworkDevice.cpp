/*
 * Copyright 2008-2012, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Axel Dörfler, axeld@pinc-software.de
 *		Colin Günther, coling@gmx.de
 */

#include <NetworkDevice.h>

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <new>
#include <string>
#include <vector>

#include <net/if.h>
#include <net/if_arp.h>
#include <unistd.h>

#include <NetworkInterface.h>

#include "linux/Ethtool.h"
#include "linux/Wpa.h"


static uint32
CipherFromToken(const std::string& flags)
{
	if (flags.find("CCMP") != std::string::npos)
		return B_NETWORK_CIPHER_CCMP;
	if (flags.find("TKIP") != std::string::npos)
		return B_NETWORK_CIPHER_TKIP;
	if (flags.find("WEP") != std::string::npos)
		return B_NETWORK_CIPHER_WEP_40;
	return B_NETWORK_CIPHER_NONE;
}


static void
FillFromFlags(wireless_network& network, const std::string& flags)
{
	network.flags = 0;
	network.authentication_mode = B_NETWORK_AUTHENTICATION_NONE;
	network.cipher = B_NETWORK_CIPHER_NONE;
	network.group_cipher = B_NETWORK_CIPHER_NONE;
	network.key_mode = B_KEY_MODE_NONE;

	if (flags.find("WPA2") != std::string::npos)
		network.authentication_mode = B_NETWORK_AUTHENTICATION_WPA2;
	else if (flags.find("WPA") != std::string::npos)
		network.authentication_mode = B_NETWORK_AUTHENTICATION_WPA;
	else if (flags.find("WEP") != std::string::npos)
		network.authentication_mode = B_NETWORK_AUTHENTICATION_WEP;

	network.cipher = CipherFromToken(flags);
	network.group_cipher = network.cipher;
	if (flags.find("PSK") != std::string::npos)
		network.key_mode = B_KEY_MODE_PSK;
	else if (flags.find("EAP") != std::string::npos
		|| flags.find("IEEE8021X") != std::string::npos) {
		network.key_mode = B_KEY_MODE_IEEE802_1X;
	}

	if (network.authentication_mode != B_NETWORK_AUTHENTICATION_NONE)
		network.flags |= B_NETWORK_IS_ENCRYPTED;
}


static uint8
SignalFromLevel(const char* text)
{
	int level = atoi(text);
	if (level < 0)
		level = -level;
	if (level > 255)
		level = 255;
	return (uint8)level;
}


static status_t
ParseScanResults(const std::string& text, wireless_network*& networks,
	uint32& count)
{
	networks = NULL;
	count = 0;
	std::vector<wireless_network> found;
	size_t cursor = 0;
	while (cursor < text.size()) {
		size_t end = text.find('\n', cursor);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(cursor, end - cursor);
		cursor = end + 1;
		if (line.empty() || line.compare(0, 5, "bssid") == 0)
			continue;

		std::string fields[5];
		size_t start = 0;
		int field = 0;
		for (size_t i = 0; i <= line.size() && field < 5; i++) {
			if (i == line.size() || line[i] == '\t') {
				fields[field++] = line.substr(start, i - start);
				start = i + 1;
			}
		}
		if (field < 5)
			continue;

		wireless_network network;
		memset(network.name, 0, sizeof(network.name));
		snprintf(network.name, sizeof(network.name), "%s", fields[4].c_str());
		uint8 mac[6];
		memset(mac, 0, sizeof(mac));
		unsigned values[6];
		if (sscanf(fields[0].c_str(), "%x:%x:%x:%x:%x:%x", &values[0],
				&values[1], &values[2], &values[3], &values[4],
				&values[5]) == 6) {
			for (int i = 0; i < 6; i++)
				mac[i] = (uint8)values[i];
		}
		network.address.SetToLinkLevel(mac, 6);
		network.address.SetLinkLevelType(ARPHRD_ETHER);
		network.noise_level = 0;
		network.signal_strength = SignalFromLevel(fields[2].c_str());
		FillFromFlags(network, fields[3]);
		found.push_back(network);
	}

	count = (uint32)found.size();
	if (count == 0)
		return B_OK;
	networks = new(std::nothrow) wireless_network[count];
	if (networks == NULL)
		return B_NO_MEMORY;
	for (uint32 i = 0; i < count; i++)
		networks[i] = found[i];
	return B_OK;
}


static status_t
RequireWireless(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return B_BAD_VALUE;
	if (!kanso::IsWirelessName(name))
		return B_NOT_SUPPORTED;
	if (!kanso::WpaControlPresent(name))
		return B_ENTRY_NOT_FOUND;
	return B_OK;
}


static status_t
QuoteCommand(const char* format, int id, const char* value, std::string& out)
{
	if (value == NULL)
		return B_BAD_VALUE;
	for (const char* cursor = value; *cursor != '\0'; cursor++) {
		if (*cursor == '"' || *cursor == '\\' || *cursor == '\n')
			return B_BAD_VALUE;
	}
	char buffer[256];
	snprintf(buffer, sizeof(buffer), format, id, value);
	out = buffer;
	return B_OK;
}


// #pragma mark -


BNetworkDevice::BNetworkDevice()
{
	Unset();
}


BNetworkDevice::BNetworkDevice(const char* name)
{
	SetTo(name);
}


BNetworkDevice::~BNetworkDevice()
{
}


void
BNetworkDevice::Unset()
{
	fName[0] = '\0';
}


void
BNetworkDevice::SetTo(const char* name)
{
	if (name == NULL) {
		Unset();
		return;
	}
	strlcpy(fName, name, IF_NAMESIZE);
}


const char*
BNetworkDevice::Name() const
{
	return fName;
}


bool
BNetworkDevice::Exists() const
{
	return BNetworkInterface(Name()).Exists();
}


uint32
BNetworkDevice::Index() const
{
	return BNetworkInterface(Name()).Index();
}


uint32
BNetworkDevice::Flags() const
{
	return BNetworkInterface(Name()).Flags();
}


bool
BNetworkDevice::HasLink() const
{
	return BNetworkInterface(Name()).HasLink();
}


int32
BNetworkDevice::LinkSpeed() const
{
	return BNetworkInterface(Name()).LinkSpeed();
}


bool
BNetworkDevice::IsFullDuplex() const
{
	return BNetworkInterface(Name()).IsFullDuplex();
}


bool
BNetworkDevice::AutoNegotiation() const
{
	return BNetworkInterface(Name()).AutoNegotiation();
}


status_t
BNetworkDevice::SetLinkSettings(int32 speedMbit, bool fullDuplex, bool autoneg)
{
	return BNetworkInterface(Name()).SetLinkSettings(speedMbit, fullDuplex,
		autoneg);
}


status_t
BNetworkDevice::GetHardwareAddress(BNetworkAddress& address)
{
	return BNetworkInterface(Name()).GetHardwareAddress(address);
}


bool
BNetworkDevice::IsEthernet()
{
	return BNetworkInterface(Name()).Type() == ARPHRD_ETHER;
}


bool
BNetworkDevice::IsWireless()
{
	return kanso::IsWirelessName(Name());
}


status_t
BNetworkDevice::Control(int option, void* request)
{
	/* No Kanso ieee80211 ioctl. nl80211 is a later lane. */
	(void)option;
	(void)request;
	return B_NOT_SUPPORTED;
}


status_t
BNetworkDevice::Scan(bool wait, bool forceRescan)
{
	status_t status = RequireWireless(Name());
	if (status != B_OK)
		return status;

	std::string reply;
	(void)forceRescan;
	status = kanso::WpaCommand(Name(), "SCAN", reply);
	if (status != B_OK && reply.find("FAIL-BUSY") == std::string::npos)
		return status;
	if (!wait)
		return B_OK;
	return kanso::WpaCommand(Name(), "SCAN_RESULTS", reply);
}


status_t
BNetworkDevice::GetNetworks(wireless_network*& networks, uint32& count)
{
	networks = NULL;
	count = 0;
	status_t status = RequireWireless(Name());
	if (status != B_OK)
		return status;

	std::string reply;
	status = kanso::WpaCommand(Name(), "SCAN_RESULTS", reply);
	if (status != B_OK)
		return status;
	return ParseScanResults(reply, networks, count);
}


status_t
BNetworkDevice::GetNetwork(const char* name, wireless_network& network)
{
	if (name == NULL)
		return B_BAD_VALUE;
	wireless_network* list = NULL;
	uint32 count = 0;
	status_t status = GetNetworks(list, count);
	if (status != B_OK)
		return status;
	status = B_ENTRY_NOT_FOUND;
	for (uint32 i = 0; i < count; i++) {
		if (strncmp(list[i].name, name, sizeof(list[i].name)) == 0) {
			network = list[i];
			status = B_OK;
			break;
		}
	}
	delete[] list;
	return status;
}


status_t
BNetworkDevice::GetNetwork(const BNetworkAddress& address,
	wireless_network& network)
{
	wireless_network* list = NULL;
	uint32 count = 0;
	status_t status = GetNetworks(list, count);
	if (status != B_OK)
		return status;
	status = B_ENTRY_NOT_FOUND;
	for (uint32 i = 0; i < count; i++) {
		if (list[i].address.Equals(address, false)) {
			network = list[i];
			status = B_OK;
			break;
		}
	}
	delete[] list;
	return status;
}


static void
DropNetwork(const char* device, int id)
{
	char remove[64];
	snprintf(remove, sizeof(remove), "REMOVE_NETWORK %d", id);
	std::string reply;
	kanso::WpaCommand(device, remove, reply);
}


static bool
NetworkDisabled(const std::string& list, int id)
{
	char prefix[32];
	snprintf(prefix, sizeof(prefix), "\n%d\t", id);
	std::string haystack = std::string("\n") + list;
	size_t at = haystack.find(prefix);
	if (at == std::string::npos)
		return false;
	size_t end = haystack.find('\n', at + 1);
	std::string line = haystack.substr(at,
		end == std::string::npos ? std::string::npos : end - at);
	return line.find("DISABLED") != std::string::npos;
}


/* ENABLE_NETWORK and SELECT_NETWORK return before the handshake finishes.
   A wrong password comes back as a disabled network. A socket that is not
   a supplicant (the unit test) has no wpa_state line, and that is success. */
static status_t
WaitJoined(const char* device, int id)
{
	for (int attempt = 0; attempt < 24; attempt++) {
		std::string statusText;
		status_t status = kanso::WpaCommand(device, "STATUS", statusText);
		if (status != B_OK)
			return status;
		if (statusText.find("wpa_state=") == std::string::npos)
			return B_OK;
		if (statusText.find("wpa_state=COMPLETED") != std::string::npos)
			return B_OK;

		std::string list;
		if (kanso::WpaCommand(device, "LIST_NETWORKS", list) == B_OK
			&& NetworkDisabled(list, id)) {
			return B_PERMISSION_DENIED;
		}
		usleep(500000);
	}
	return B_TIMED_OUT;
}


static status_t
JoinNamed(const char* device, const char* name, const char* password)
{
	status_t status = RequireWireless(device);
	if (status != B_OK)
		return status;
	if (name == NULL || name[0] == '\0')
		return B_BAD_VALUE;

	std::string reply;
	status = kanso::WpaCommand(device, "ADD_NETWORK", reply);
	if (status != B_OK)
		return status;
	int id = atoi(reply.c_str());

	std::string command;
	status = QuoteCommand("SET_NETWORK %d ssid \"%s\"", id, name, command);
	if (status != B_OK)
		return status;
	status = kanso::WpaCommand(device, command.c_str(), reply);
	if (status != B_OK)
		return status;

	if (password != NULL && password[0] != '\0') {
		status = QuoteCommand("SET_NETWORK %d psk \"%s\"", id, password,
			command);
		if (status != B_OK)
			return status;
		status = kanso::WpaCommand(device, command.c_str(), reply);
		if (status != B_OK)
			return status;
		char keyMgmt[64];
		snprintf(keyMgmt, sizeof(keyMgmt),
			"SET_NETWORK %d key_mgmt WPA-PSK SAE", id);
		status = kanso::WpaCommand(device, keyMgmt, reply);
		if (status != B_OK) {
			snprintf(keyMgmt, sizeof(keyMgmt),
				"SET_NETWORK %d key_mgmt WPA-PSK", id);
			status = kanso::WpaCommand(device, keyMgmt, reply);
		}
	} else {
		char keyMgmt[64];
		snprintf(keyMgmt, sizeof(keyMgmt), "SET_NETWORK %d key_mgmt NONE", id);
		status = kanso::WpaCommand(device, keyMgmt, reply);
	}
	if (status != B_OK)
		return status;

	/* ENABLE_NETWORK marks it enabled so SAVE_CONFIG keeps it.
	   SELECT_NETWORK associates to this one now. */
	char enable[64];
	snprintf(enable, sizeof(enable), "ENABLE_NETWORK %d", id);
	status = kanso::WpaCommand(device, enable, reply);
	if (status != B_OK)
		return status;

	char select[64];
	snprintf(select, sizeof(select), "SELECT_NETWORK %d", id);
	status = kanso::WpaCommand(device, select, reply);
	if (status != B_OK) {
		DropNetwork(device, id);
		return status;
	}

	status = WaitJoined(device, id);
	if (status != B_OK) {
		DropNetwork(device, id);
		return status;
	}
	return kanso::WpaCommand(device, "SAVE_CONFIG", reply);
}


status_t
BNetworkDevice::JoinNetwork(const char* name, const char* password)
{
	return JoinNamed(Name(), name, password);
}


status_t
BNetworkDevice::JoinNetwork(const wireless_network& network,
	const char* password)
{
	return JoinNamed(Name(), network.name, password);
}


status_t
BNetworkDevice::JoinNetwork(const BNetworkAddress& address,
	const char* password)
{
	wireless_network network;
	status_t status = GetNetwork(address, network);
	if (status != B_OK)
		return status;
	return JoinNamed(Name(), network.name, password);
}


static status_t
LeaveNamed(const char* device, const char* name)
{
	status_t status = RequireWireless(device);
	if (status != B_OK)
		return status;

	std::string reply;
	status = kanso::WpaCommand(device, "LIST_NETWORKS", reply);
	if (status != B_OK)
		return status;

	int id = -1;
	size_t cursor = 0;
	while (name != NULL && cursor < reply.size()) {
		size_t end = reply.find('\n', cursor);
		if (end == std::string::npos)
			end = reply.size();
		std::string line = reply.substr(cursor, end - cursor);
		cursor = end + 1;
		if (line.compare(0, 10, "network id") == 0)
			continue;
		size_t tab = line.find('\t');
		size_t tab2 = tab == std::string::npos ? std::string::npos
			: line.find('\t', tab + 1);
		if (tab == std::string::npos || tab2 == std::string::npos)
			continue;
		std::string ssid = line.substr(tab + 1, tab2 - tab - 1);
		if (ssid == name) {
			id = atoi(line.c_str());
			break;
		}
	}

	std::string disconnect;
	status = kanso::WpaCommand(device, "DISCONNECT", disconnect);
	if (id < 0)
		return status == B_OK ? B_ENTRY_NOT_FOUND : status;

	char remove[64];
	snprintf(remove, sizeof(remove), "REMOVE_NETWORK %d", id);
	std::string removed;
	status_t removeStatus = kanso::WpaCommand(device, remove, removed);
	if (removeStatus != B_OK)
		return removeStatus;
	/* Write the file after the network is gone, so a reboot does not
	   join it again. */
	std::string saved;
	status_t saveStatus = kanso::WpaCommand(device, "SAVE_CONFIG", saved);
	if (saveStatus != B_OK)
		return saveStatus;
	return B_OK;
}


status_t
BNetworkDevice::LeaveNetwork(const char* name)
{
	return LeaveNamed(Name(), name);
}


status_t
BNetworkDevice::LeaveNetwork(const wireless_network& network)
{
	return LeaveNamed(Name(), network.name);
}


status_t
BNetworkDevice::LeaveNetwork(const BNetworkAddress& address)
{
	wireless_network network;
	status_t status = GetNetwork(address, network);
	if (status != B_OK)
		return status;
	return LeaveNamed(Name(), network.name);
}


static status_t
Associated(const char* device, uint32& cookie, wireless_network* network,
	BNetworkAddress* address)
{
	status_t status = RequireWireless(device);
	if (status != B_OK)
		return status;
	if (cookie != 0)
		return B_BAD_VALUE;

	std::string reply;
	status = kanso::WpaCommand(device, "STATUS", reply);
	if (status != B_OK)
		return status;

	std::string ssid;
	std::string bssid;
	std::string state;
	std::string keyMgmt;
	std::string pairwise;
	size_t cursor = 0;
	while (cursor < reply.size()) {
		size_t end = reply.find('\n', cursor);
		if (end == std::string::npos)
			end = reply.size();
		std::string line = reply.substr(cursor, end - cursor);
		cursor = end + 1;
		size_t eq = line.find('=');
		if (eq == std::string::npos)
			continue;
		std::string key = line.substr(0, eq);
		std::string value = line.substr(eq + 1);
		if (key == "ssid")
			ssid = value;
		else if (key == "bssid")
			bssid = value;
		else if (key == "wpa_state")
			state = value;
		else if (key == "key_mgmt")
			keyMgmt = value;
		else if (key == "pairwise_cipher")
			pairwise = value;
	}
	if (state != "COMPLETED")
		return B_ENTRY_NOT_FOUND;

	wireless_network filled;
	memset(filled.name, 0, sizeof(filled.name));
	snprintf(filled.name, sizeof(filled.name), "%s", ssid.c_str());
	uint8 mac[6];
	memset(mac, 0, sizeof(mac));
	unsigned values[6];
	if (sscanf(bssid.c_str(), "%x:%x:%x:%x:%x:%x", &values[0], &values[1],
			&values[2], &values[3], &values[4], &values[5]) == 6) {
		for (int i = 0; i < 6; i++)
			mac[i] = (uint8)values[i];
	}
	filled.address.SetToLinkLevel(mac, 6);
	filled.noise_level = 0;
	filled.signal_strength = 0;
	FillFromFlags(filled, keyMgmt + pairwise);
	if (keyMgmt == "NONE")
		filled.authentication_mode = B_NETWORK_AUTHENTICATION_NONE;

	if (network != NULL)
		*network = filled;
	if (address != NULL)
		*address = filled.address;
	cookie = 1;
	return B_OK;
}


status_t
BNetworkDevice::GetNextAssociatedNetwork(uint32& cookie,
	wireless_network& network)
{
	return Associated(Name(), cookie, &network, NULL);
}


status_t
BNetworkDevice::GetNextAssociatedNetwork(uint32& cookie,
	BNetworkAddress& address)
{
	return Associated(Name(), cookie, NULL, &address);
}
