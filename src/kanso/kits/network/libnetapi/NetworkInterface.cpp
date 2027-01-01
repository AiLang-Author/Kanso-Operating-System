/*
 * Copyright 2010, Axel Dörfler, axeld@pinc-software.de.
 * Distributed under the terms of the MIT License.
 */

#include <NetworkInterface.h>

#include <errno.h>
#include <net/if.h>
#include <netinet/in.h>
#include <string.h>

#include <Messenger.h>
#include <NetServer.h>
#include <NetworkRoute.h>

#include "linux/Ethtool.h"
#include "linux/NetServerClient.h"
#include "linux/Netlink.h"

#include <vector>


static const unsigned kChangeableFlags = IFF_UP | IFF_DEBUG | IFF_NOARP
	| IFF_PROMISC | IFF_ALLMULTI | IFF_MULTICAST;


static int
family_from_interface_address(const BNetworkInterfaceAddress& address)
{
	if (address.Address().Family() != AF_UNSPEC)
		return address.Address().Family();
	if (address.Mask().Family() != AF_UNSPEC)
		return address.Mask().Family();
	if (address.Destination().Family() != AF_UNSPEC)
		return address.Destination().Family();
	return AF_INET;
}


static uint32
Saturate(uint64 value)
{
	if (value > 0xffffffffu)
		return 0xffffffffu;
	return (uint32)value;
}


static status_t
LoadLink(const char* name, kanso::LinkSnapshot& link)
{
	return kanso::FindLink(name, link);
}


static status_t
CollectAddresses(const char* name, std::vector<kanso::AddrSnapshot>& out)
{
	out.clear();
	kanso::LinkSnapshot link;
	status_t status = LoadLink(name, link);
	if (status != B_OK)
		return status;
	std::vector<kanso::AddrSnapshot> all;
	status = kanso::ListAddresses(all);
	if (status != B_OK)
		return status;
	for (size_t i = 0; i < all.size(); i++) {
		if (all[i].ifindex != link.index)
			continue;
		if (all[i].family != AF_INET && all[i].family != AF_INET6)
			continue;
		out.push_back(all[i]);
	}
	return B_OK;
}


static void
AddressFromBytes(BNetworkAddress& target, int family, const uint8* bytes,
	int length)
{
	target.Unset();
	if (bytes == NULL || length <= 0)
		return;
	if (family == AF_INET && length >= 4) {
		in_addr addr;
		memcpy(&addr, bytes, 4);
		target.SetTo(addr.s_addr);
		return;
	}
	if (family == AF_INET6 && length >= 16) {
		in6_addr addr;
		memcpy(&addr, bytes, 16);
		target.SetTo(addr);
	}
}


static const uint8*
BytesFromAddress(const sockaddr* address, int family, size_t& length)
{
	length = 0;
	if (address == NULL || address->sa_family == AF_UNSPEC)
		return NULL;
	if (family == AF_INET && address->sa_family == AF_INET) {
		length = 4;
		return reinterpret_cast<const uint8*>(
			&reinterpret_cast<const sockaddr_in*>(address)->sin_addr);
	}
	if (family == AF_INET6 && address->sa_family == AF_INET6) {
		length = 16;
		return reinterpret_cast<const uint8*>(
			&reinterpret_cast<const sockaddr_in6*>(address)->sin6_addr);
	}
	return NULL;
}


static int
PrefixOf(const BNetworkInterfaceAddress& address, int family)
{
	if (address.Mask().Family() == AF_INET
		|| address.Mask().Family() == AF_INET6) {
		ssize_t bits = address.Mask().PrefixLength();
		if (bits >= 0)
			return (int)bits;
	}
	return family == AF_INET6 ? 128 : 32;
}


static int
RoutePrefix(const BNetworkRoute& route, int family)
{
	const sockaddr* mask = route.Mask();
	if (mask != NULL && mask->sa_family != AF_UNSPEC) {
		BNetworkAddress parsed;
		parsed.SetTo(*mask);
		ssize_t bits = parsed.PrefixLength();
		if (bits >= 0)
			return (int)bits;
	}
	const sockaddr* destination = route.Destination();
	if (destination == NULL || destination->sa_family == AF_UNSPEC)
		return 0;
	BNetworkAddress parsed;
	parsed.SetTo(*destination);
	if (parsed.IsEmpty() || parsed.IsWildcard())
		return 0;
	return family == AF_INET6 ? 128 : 32;
}


static status_t
ApplyRoute(bool add, const char* name, int family, const BNetworkRoute& route)
{
	if (family != AF_INET && family != AF_INET6)
		return B_BAD_VALUE;
	kanso::LinkSnapshot link;
	status_t status = LoadLink(name, link);
	if (status != B_OK)
		return status;

	int prefix = RoutePrefix(route, family);
	size_t destinationLength = 0;
	const uint8* destination = NULL;
	if (prefix > 0) {
		destination = BytesFromAddress(route.Destination(), family,
			destinationLength);
	}
	size_t gatewayLength = 0;
	const uint8* gateway = BytesFromAddress(route.Gateway(), family,
		gatewayLength);
	size_t sourceLength = 0;
	const uint8* source = BytesFromAddress(route.Source(), family,
		sourceLength);
	/* A phone's internet over Bluetooth is slow and often metered. Its
	   default route stays behind the others, and takes over without them. */
	unsigned priority = 0;
	if (add && prefix == 0 && strncmp(link.name, "bnep", 4) == 0)
		priority = 750;
	return kanso::ChangeRoute(add, family, link.index, prefix, destination,
		destinationLength, gateway, gatewayLength, source, sourceLength,
		route.MTU(), priority);
}


static bool
SameAddress(const kanso::AddrSnapshot& item, const BNetworkAddress& address)
{
	if (item.family != address.Family() || item.localLen <= 0)
		return false;
	BNetworkAddress local;
	AddressFromBytes(local, item.family, item.local, item.localLen);
	return local.Equals(address, false);
}


// #pragma mark -


BNetworkInterfaceAddress::BNetworkInterfaceAddress()
	:
	fIndex(-1),
	fFlags(0)
{
}


BNetworkInterfaceAddress::~BNetworkInterfaceAddress()
{
}


status_t
BNetworkInterfaceAddress::SetTo(const BNetworkInterface& interface, int32 index)
{
	std::vector<kanso::AddrSnapshot> addresses;
	status_t status = CollectAddresses(interface.Name(), addresses);
	if (status != B_OK)
		return status;
	if (index < 0 || (size_t)index >= addresses.size())
		return B_BAD_VALUE;

	const kanso::AddrSnapshot& item = addresses[index];
	AddressFromBytes(fAddress, item.family, item.local, item.localLen);
	BNetworkAddress mask;
	mask.SetToMask(item.family, item.prefix);
	fMask = mask;
	if (item.broadcastLen > 0)
		AddressFromBytes(fBroadcast, item.family, item.broadcast,
			item.broadcastLen);
	else
		fBroadcast.Unset();
	fFlags = item.flags;
	fIndex = index;
	return B_OK;
}


void
BNetworkInterfaceAddress::SetAddress(const BNetworkAddress& address)
{
	fAddress = address;
}


void
BNetworkInterfaceAddress::SetMask(const BNetworkAddress& mask)
{
	fMask = mask;
}


void
BNetworkInterfaceAddress::SetBroadcast(const BNetworkAddress& broadcast)
{
	fBroadcast = broadcast;
}


void
BNetworkInterfaceAddress::SetDestination(const BNetworkAddress& destination)
{
	fBroadcast = destination;
}


void
BNetworkInterfaceAddress::SetFlags(uint32 flags)
{
	fFlags = flags;
}


// #pragma mark -


BNetworkInterface::BNetworkInterface()
{
	Unset();
}


BNetworkInterface::BNetworkInterface(const char* name)
{
	SetTo(name);
}


BNetworkInterface::BNetworkInterface(uint32 index)
{
	Unset();
	SetTo(index);
}


BNetworkInterface::~BNetworkInterface()
{
}


void
BNetworkInterface::Unset()
{
	fName[0] = '\0';
}


void
BNetworkInterface::SetTo(const char* name)
{
	if (name == NULL) {
		Unset();
		return;
	}
	strlcpy(fName, name, IF_NAMESIZE);
}


status_t
BNetworkInterface::SetTo(uint32 index)
{
	kanso::LinkSnapshot link;
	status_t status = kanso::FindLinkByIndex(index, link);
	if (status != B_OK)
		return status;
	strlcpy(fName, link.name, IF_NAMESIZE);
	return B_OK;
}


bool
BNetworkInterface::Exists() const
{
	kanso::LinkSnapshot link;
	return LoadLink(Name(), link) == B_OK;
}


const char*
BNetworkInterface::Name() const
{
	return fName;
}


uint32
BNetworkInterface::Index() const
{
	kanso::LinkSnapshot link;
	if (LoadLink(Name(), link) != B_OK)
		return 0;
	return (uint32)link.index;
}


uint32
BNetworkInterface::Flags() const
{
	kanso::LinkSnapshot link;
	if (LoadLink(Name(), link) != B_OK)
		return 0;
	return link.flags;
}


uint32
BNetworkInterface::MTU() const
{
	kanso::LinkSnapshot link;
	if (LoadLink(Name(), link) != B_OK)
		return 0;
	return link.mtu;
}


int32
BNetworkInterface::LinkSpeed() const
{
	kanso::LinkMedia media;
	if (kanso::GetLinkMedia(Name(), media) != B_OK)
		return -1;
	return media.speedMbit;
}


bool
BNetworkInterface::IsFullDuplex() const
{
	kanso::LinkMedia media;
	if (kanso::GetLinkMedia(Name(), media) != B_OK)
		return false;
	return media.fullDuplex;
}


bool
BNetworkInterface::AutoNegotiation() const
{
	kanso::LinkMedia media;
	if (kanso::GetLinkMedia(Name(), media) != B_OK)
		return false;
	return media.autoneg;
}


uint32
BNetworkInterface::Metric() const
{
	/* Linux has no per-interface metric. Route metric is RTA_PRIORITY. */
	return 0;
}


uint32
BNetworkInterface::Type() const
{
	kanso::LinkSnapshot link;
	if (LoadLink(Name(), link) != B_OK)
		return 0;
	return link.type;
}


status_t
BNetworkInterface::GetStats(ifreq_stats& stats)
{
	memset(&stats, 0, sizeof(stats));
	kanso::LinkSnapshot link;
	status_t status = LoadLink(Name(), link);
	if (status != B_OK)
		return status;
	if (!link.hasStats)
		return B_NOT_SUPPORTED;

	stats.receive.packets = Saturate(link.stats.rx_packets);
	stats.receive.errors = Saturate(link.stats.rx_errors);
	stats.receive.bytes = link.stats.rx_bytes;
	stats.receive.multicast_packets = Saturate(link.stats.multicast);
	stats.receive.dropped = Saturate(link.stats.rx_dropped);
	stats.send.packets = Saturate(link.stats.tx_packets);
	stats.send.errors = Saturate(link.stats.tx_errors);
	stats.send.bytes = link.stats.tx_bytes;
	/* Linux does not count transmitted multicast. The constant is not
	   a packet count of zero. A saturated counter has the same value, but
	   this field is never a count. */
	stats.send.multicast_packets = kIfreqStatsUnavailable;
	stats.send.dropped = Saturate(link.stats.tx_dropped);
	stats.collisions = Saturate(link.stats.collisions);
	return B_OK;
}


bool
BNetworkInterface::HasLink() const
{
	return (Flags() & kanso::kIffLowerUp) != 0;
}


status_t
BNetworkInterface::SetFlags(uint32 flags)
{
	kanso::LinkSnapshot link;
	status_t status = LoadLink(Name(), link);
	if (status != B_OK)
		return status;
	return kanso::SetLinkFlags(link.index, flags & kChangeableFlags,
		kChangeableFlags);
}


status_t
BNetworkInterface::SetMTU(uint32 mtu)
{
	kanso::LinkSnapshot link;
	status_t status = LoadLink(Name(), link);
	if (status != B_OK)
		return status;
	return kanso::SetLinkMtu(link.index, mtu);
}


status_t
BNetworkInterface::SetLinkSettings(int32 speedMbit, bool fullDuplex,
	bool autoneg)
{
	return kanso::SetLinkMedia(Name(), speedMbit, fullDuplex, autoneg);
}


status_t
BNetworkInterface::SetMetric(uint32 metric)
{
	/* Linux has no per-interface metric. */
	(void)metric;
	return B_NOT_SUPPORTED;
}


int32
BNetworkInterface::CountAddresses() const
{
	std::vector<kanso::AddrSnapshot> addresses;
	if (CollectAddresses(Name(), addresses) != B_OK)
		return 0;
	return (int32)addresses.size();
}


status_t
BNetworkInterface::GetAddressAt(int32 index, BNetworkInterfaceAddress& address)
{
	return address.SetTo(*this, index);
}


int32
BNetworkInterface::FindAddress(const BNetworkAddress& address)
{
	std::vector<kanso::AddrSnapshot> addresses;
	if (CollectAddresses(Name(), addresses) != B_OK)
		return -1;
	for (size_t i = 0; i < addresses.size(); i++) {
		if (SameAddress(addresses[i], address))
			return (int32)i;
	}
	return -1;
}


int32
BNetworkInterface::FindFirstAddress(int family)
{
	std::vector<kanso::AddrSnapshot> addresses;
	if (CollectAddresses(Name(), addresses) != B_OK)
		return -1;
	for (size_t i = 0; i < addresses.size(); i++) {
		if (addresses[i].family == family)
			return (int32)i;
	}
	return -1;
}


status_t
BNetworkInterface::AddAddress(const BNetworkInterfaceAddress& address)
{
	kanso::LinkSnapshot link;
	status_t status = LoadLink(Name(), link);
	if (status != B_OK)
		return status;

	int family = family_from_interface_address(address);
	size_t length = 0;
	const uint8* bytes = BytesFromAddress(&address.Address().SockAddr(),
		family, length);
	if (bytes == NULL)
		return B_BAD_VALUE;

	int prefix = PrefixOf(address, family);
	size_t broadcastLength = 0;
	const uint8* broadcast = BytesFromAddress(&address.Broadcast().SockAddr(),
		family, broadcastLength);
	return kanso::AddInterfaceAddress(link.index, family, bytes, length,
		prefix, broadcast, broadcastLength);
}


status_t
BNetworkInterface::AddAddress(const BNetworkAddress& local)
{
	BNetworkInterfaceAddress address;
	address.SetAddress(local);
	return AddAddress(address);
}


status_t
BNetworkInterface::SetAddress(const BNetworkInterfaceAddress& address)
{
	if (address.Index() >= 0) {
		BNetworkInterfaceAddress existing;
		if (GetAddressAt(address.Index(), existing) == B_OK)
			RemoveAddress(existing.Address());
	}
	return AddAddress(address);
}


status_t
BNetworkInterface::RemoveAddress(const BNetworkInterfaceAddress& address)
{
	return RemoveAddress(address.Address());
}


status_t
BNetworkInterface::RemoveAddress(const BNetworkAddress& address)
{
	std::vector<kanso::AddrSnapshot> addresses;
	status_t status = CollectAddresses(Name(), addresses);
	if (status != B_OK)
		return status;
	for (size_t i = 0; i < addresses.size(); i++) {
		if (!SameAddress(addresses[i], address))
			continue;
		return kanso::DeleteInterfaceAddress(addresses[i].ifindex,
			addresses[i].family, addresses[i].local, addresses[i].localLen,
			addresses[i].prefix);
	}
	return B_ENTRY_NOT_FOUND;
}


status_t
BNetworkInterface::RemoveAddressAt(int32 index)
{
	BNetworkInterfaceAddress address;
	status_t status = GetAddressAt(index, address);
	if (status != B_OK)
		return status;
	return RemoveAddress(address);
}


status_t
BNetworkInterface::GetHardwareAddress(BNetworkAddress& address)
{
	kanso::LinkSnapshot link;
	status_t status = LoadLink(Name(), link);
	if (status != B_OK)
		return status;
	address.SetToLinkLevel(link.hw, link.hwLen);
	address.SetLinkLevelIndex((uint32)link.index);
	address.SetLinkLevelType((uint16)link.type);
	return address.InitCheck();
}


status_t
BNetworkInterface::AddRoute(const BNetworkRoute& route)
{
	int family = route.AddressFamily();
	if (family == AF_UNSPEC)
		return B_BAD_VALUE;
	return ApplyRoute(true, Name(), family, route);
}


status_t
BNetworkInterface::AddDefaultRoute(const BNetworkAddress& gateway)
{
	BNetworkRoute route;
	status_t result = route.SetGateway(gateway);
	if (result != B_OK)
		return result;
	/* Prefix length 0 plus the gateway. Linux rtm_flags stay 0 on the
	   netlink message; a default route is not a Kanso RTF_DEFAULT bit. */
	return AddRoute(route);
}


status_t
BNetworkInterface::RemoveRoute(const BNetworkRoute& route)
{
	int family = route.AddressFamily();
	if (family == AF_UNSPEC)
		return B_BAD_VALUE;
	return RemoveRoute(family, route);
}


status_t
BNetworkInterface::RemoveRoute(int family, const BNetworkRoute& route)
{
	return ApplyRoute(false, Name(), family, route);
}


status_t
BNetworkInterface::RemoveDefaultRoute(int family)
{
	BNetworkRoute route;
	status_t status = GetDefaultRoute(family, route);
	if (status != B_OK)
		return status;
	return RemoveRoute(family, route);
}


status_t
BNetworkInterface::GetRoutes(int family,
	BObjectList<BNetworkRoute, true>& routes) const
{
	return BNetworkRoute::GetRoutes(family, Name(), routes);
}


status_t
BNetworkInterface::GetDefaultRoute(int family, BNetworkRoute& route) const
{
	return BNetworkRoute::GetDefaultRoute(family, Name(), route);
}


status_t
BNetworkInterface::GetDefaultGateway(int family, BNetworkAddress& gateway) const
{
	return BNetworkRoute::GetDefaultGateway(family, Name(), gateway);
}


status_t
BNetworkInterface::AutoConfigure(int family)
{
	BMessage message(kMsgConfigureInterface);
	message.AddString("device", Name());

	BMessage address;
	address.AddInt32("family", family);
	address.AddBool("auto_config", true);
	message.AddMessage("address", &address);

	BMessage reply;
	status_t status = kanso::SendToNetServer(message, &reply);
	if (status == B_OK)
		reply.FindInt32("status", &status);

	return status;
}
