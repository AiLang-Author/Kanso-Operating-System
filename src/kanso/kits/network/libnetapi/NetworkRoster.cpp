/*
 * Copyright 2010, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */


#include <NetworkRoster.h>

#include <errno.h>
#include <net/if.h>

#include <NetworkDevice.h>
#include <NetworkInterface.h>

#include <NetServer.h>

#include "linux/NetServerClient.h"
#include "linux/Netlink.h"

#include <vector>


BNetworkRoster BNetworkRoster::sDefault;


/*static*/ BNetworkRoster&
BNetworkRoster::Default()
{
	return sDefault;
}


size_t
BNetworkRoster::CountInterfaces() const
{
	std::vector<kanso::LinkSnapshot> links;
	if (kanso::ListLinks(links) != B_OK)
		return 0;
	return links.size();
}


status_t
BNetworkRoster::GetNextInterface(uint32* cookie,
	BNetworkInterface& interface) const
{
	if (cookie == NULL)
		return B_BAD_VALUE;

	std::vector<kanso::LinkSnapshot> links;
	status_t status = kanso::ListLinks(links);
	if (status != B_OK)
		return status;
	if (*cookie >= links.size())
		return B_BAD_VALUE;

	interface.SetTo(links[*cookie].name);
	(*cookie)++;
	return B_OK;
}


status_t
BNetworkRoster::AddInterface(const char* name)
{
	/* Bring an existing link up. This does not invent a device. */
	kanso::LinkSnapshot link;
	status_t status = kanso::FindLink(name, link);
	if (status != B_OK)
		return status;
	return kanso::SetLinkFlags(link.index, IFF_UP, IFF_UP);
}


status_t
BNetworkRoster::AddInterface(const BNetworkInterface& interface)
{
	return AddInterface(interface.Name());
}


status_t
BNetworkRoster::RemoveInterface(const char* name)
{
	/* Clear IFF_UP. The link stays; this is not a device delete. */
	kanso::LinkSnapshot link;
	status_t status = kanso::FindLink(name, link);
	if (status != B_OK)
		return status;
	return kanso::SetLinkFlags(link.index, 0, IFF_UP);
}


status_t
BNetworkRoster::RemoveInterface(const BNetworkInterface& interface)
{
	return RemoveInterface(interface.Name());
}


int32
BNetworkRoster::CountPersistentNetworks() const
{
	BMessage message(kMsgCountPersistentNetworks);
	BMessage reply;
	if (kanso::SendToNetServer(message, &reply) != B_OK)
		return 0;

	int32 count = 0;
	if (reply.FindInt32("count", &count) != B_OK)
		return 0;

	return count;
}


status_t
BNetworkRoster::GetNextPersistentNetwork(uint32* cookie,
	wireless_network& network) const
{
	BMessage message(kMsgGetPersistentNetwork);
	message.AddInt32("index", (int32)*cookie);

	BMessage reply;
	status_t result = kanso::SendToNetServer(message, &reply);
	if (result != B_OK)
		return result;

	status_t status;
	if (reply.FindInt32("status", &status) != B_OK)
		return B_ERROR;
	if (status != B_OK)
		return status;

	BMessage networkMessage;
	if (reply.FindMessage("network", &networkMessage) != B_OK)
		return B_ERROR;

	BString networkName;
	if (networkMessage.FindString("name", &networkName) != B_OK)
		return B_ERROR;

	memset(network.name, 0, sizeof(network.name));
	strlcpy(network.name, networkName.String(), sizeof(network.name));

	BNetworkAddress address;
	if (networkMessage.FindFlat("address", &network.address) != B_OK)
		network.address.Unset();

	if (networkMessage.FindUInt32("flags", &network.flags) != B_OK)
		network.flags = 0;

	if (networkMessage.FindUInt32("authentication_mode",
			&network.authentication_mode) != B_OK) {
		network.authentication_mode = B_NETWORK_AUTHENTICATION_NONE;
	}

	if (networkMessage.FindUInt32("cipher", &network.cipher) != B_OK)
		network.cipher = B_NETWORK_CIPHER_NONE;

	if (networkMessage.FindUInt32("group_cipher", &network.group_cipher)
			!= B_OK) {
		network.group_cipher = B_NETWORK_CIPHER_NONE;
	}

	if (networkMessage.FindUInt32("key_mode", &network.key_mode) != B_OK)
		network.key_mode = B_KEY_MODE_NONE;

	return B_OK;
}


status_t
BNetworkRoster::AddPersistentNetwork(const wireless_network& network)
{
	BMessage message(kMsgAddPersistentNetwork);
	BString networkName;
	networkName.SetTo(network.name, sizeof(network.name));
	status_t status = message.AddString("name", networkName);
	if (status == B_OK) {
		BNetworkAddress address = network.address;
		status = message.AddFlat("address", &address);
	}

	if (status == B_OK)
		status = message.AddUInt32("flags", network.flags);
	if (status == B_OK) {
		status = message.AddUInt32("authentication_mode",
			network.authentication_mode);
	}
	if (status == B_OK)
		status = message.AddUInt32("cipher", network.cipher);
	if (status == B_OK)
		status = message.AddUInt32("group_cipher", network.group_cipher);
	if (status == B_OK)
		status = message.AddUInt32("key_mode", network.key_mode);

	if (status != B_OK)
		return status;

	BMessage reply;
	status = kanso::SendToNetServer(message, &reply);
	if (status == B_OK)
		reply.FindInt32("status", &status);

	return status;
}


/*!	Hands one interface's settings to net_server, which stores them in the
	system settings and applies them. The settings folder belongs to root,
	so a panel run by a user saves through the server.
*/
status_t
BNetworkRoster::SetInterfaceSettings(const BMessage& interface)
{
	BMessage message(interface);
	message.what = kMsgSetInterfaceSettings;

	BMessage reply;
	status_t status = kanso::SendToNetServer(message, &reply);
	if (status == B_OK)
		reply.FindInt32("status", &status);

	return status;
}


status_t
BNetworkRoster::RemovePersistentNetwork(const char* name)
{
	BMessage message(kMsgRemovePersistentNetwork);
	status_t status = message.AddString("name", name);
	if (status != B_OK)
		return status;

	BMessage reply;
	status = kanso::SendToNetServer(message, &reply);
	if (status == B_OK)
		reply.FindInt32("status", &status);

	return status;
}


status_t
BNetworkRoster::StartWatching(const BMessenger& target, uint32 eventMask)
{
	return start_watching_network(eventMask, target);
}


void
BNetworkRoster::StopWatching(const BMessenger& target)
{
	stop_watching_network(target);
}


// #pragma mark - private


BNetworkRoster::BNetworkRoster()
{
}


BNetworkRoster::~BNetworkRoster()
{
}
