#include "linux/Netlink.h"

#include <errno.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <linux/netlink.h>

#include <new>


namespace kanso {

static void
CopyName(char* destination, const char* source)
{
	size_t i = 0;
	if (source != NULL) {
		for (; i < 15 && source[i] != '\0'; i++)
			destination[i] = source[i];
	}
	destination[i] = '\0';
}


static status_t
ErrorFromNl(int error)
{
	if (error == 0)
		return B_OK;
	if (error > 0)
		error = -error;
	return B_FROM_POSIX_ERROR(-error);
}


NetlinkMessage::NetlinkMessage(uint16_t type, size_t headerLength)
	:
	fBuffer(NLMSG_LENGTH(headerLength), 0)
{
	nlmsghdr* header = Hdr();
	header->nlmsg_len = fBuffer.size();
	header->nlmsg_type = type;
}


void*
NetlinkMessage::Header()
{
	return NLMSG_DATA(fBuffer.data());
}


const nlmsghdr*
NetlinkMessage::Hdr() const
{
	return reinterpret_cast<const nlmsghdr*>(fBuffer.data());
}


nlmsghdr*
NetlinkMessage::Hdr()
{
	return reinterpret_cast<nlmsghdr*>(fBuffer.data());
}


void
NetlinkMessage::AddAttribute(uint16_t type, const void* data, size_t length)
{
	size_t aligned = RTA_ALIGN(fBuffer.size());
	fBuffer.resize(aligned);
	size_t at = fBuffer.size();
	fBuffer.resize(at + RTA_LENGTH(length));
	rtattr* attribute = reinterpret_cast<rtattr*>(&fBuffer[at]);
	attribute->rta_type = type;
	attribute->rta_len = RTA_LENGTH(length);
	if (length > 0 && data != NULL)
		memcpy(RTA_DATA(attribute), data, length);
	Hdr()->nlmsg_len = fBuffer.size();
}


size_t
NetlinkMessage::BeginNested(uint16_t type)
{
	size_t aligned = RTA_ALIGN(fBuffer.size());
	fBuffer.resize(aligned);
	size_t at = fBuffer.size();
	fBuffer.resize(at + RTA_LENGTH(0));
	rtattr* attribute = reinterpret_cast<rtattr*>(&fBuffer[at]);
	attribute->rta_type = type | NLA_F_NESTED;
	attribute->rta_len = RTA_LENGTH(0);
	Hdr()->nlmsg_len = fBuffer.size();
	return at;
}


void
NetlinkMessage::EndNested(size_t offset)
{
	rtattr* attribute = reinterpret_cast<rtattr*>(&fBuffer[offset]);
	attribute->rta_len = fBuffer.size() - offset;
	Hdr()->nlmsg_len = fBuffer.size();
}


NetlinkSocket::NetlinkSocket()
	:
	NetlinkSocket(0)
{
}


NetlinkSocket::NetlinkSocket(uint32_t groups)
	:
	fFD(-1),
	fSequence(0),
	fPort(0),
	fStatus(B_OK)
{
	fFD = ::socket(AF_NETLINK, SOCK_RAW | SOCK_CLOEXEC, NETLINK_ROUTE);
	if (fFD < 0) {
		fStatus = B_FROM_POSIX_ERROR(errno);
		return;
	}

	sockaddr_nl address;
	memset(&address, 0, sizeof(address));
	address.nl_family = AF_NETLINK;
	address.nl_groups = groups;
	if (bind(fFD, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0) {
		fStatus = B_FROM_POSIX_ERROR(errno);
		close(fFD);
		fFD = -1;
		return;
	}

	socklen_t length = sizeof(address);
	if (getsockname(fFD, reinterpret_cast<sockaddr*>(&address), &length) == 0)
		fPort = address.nl_pid;

	timeval timeout;
	timeout.tv_sec = 2;
	timeout.tv_usec = 0;
	setsockopt(fFD, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));
}


NetlinkSocket::~NetlinkSocket()
{
	if (fFD >= 0)
		close(fFD);
}


status_t
NetlinkSocket::Talk(NetlinkMessage& message, uint16_t extraFlags,
	const std::function<status_t(const nlmsghdr*)>& each)
{
	if (fFD < 0)
		return fStatus;

	nlmsghdr* header = message.Hdr();
	header->nlmsg_flags = NLM_F_REQUEST | NLM_F_ACK | extraFlags;
	header->nlmsg_seq = ++fSequence;
	header->nlmsg_pid = fPort;

	const uint8_t* bytes = message.Buffer().data();
	size_t left = header->nlmsg_len;
	while (left > 0) {
		ssize_t sent = ::send(fFD, bytes, left, 0);
		if (sent < 0) {
			if (errno == EINTR)
				continue;
			return B_FROM_POSIX_ERROR(errno);
		}
		bytes += sent;
		left -= sent;
	}

	std::vector<uint8_t> buffer(16384);
	bool sawDone = (extraFlags & NLM_F_DUMP) == 0;
	for (;;) {
		ssize_t got = ::recv(fFD, buffer.data(), buffer.size(), 0);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return B_FROM_POSIX_ERROR(errno);
		}
		if (got == 0)
			return B_ERROR;

		for (nlmsghdr* part = reinterpret_cast<nlmsghdr*>(buffer.data());
				NLMSG_OK(part, (unsigned)got);
				part = NLMSG_NEXT(part, got)) {
			if (part->nlmsg_seq != fSequence || part->nlmsg_pid != fPort)
				continue;
			if (part->nlmsg_type == NLMSG_ERROR) {
				if (part->nlmsg_len < NLMSG_LENGTH(sizeof(nlmsgerr)))
					return B_BAD_DATA;
				int error = reinterpret_cast<nlmsgerr*>(NLMSG_DATA(part))->error;
				if (error != 0)
					return ErrorFromNl(error);
				return B_OK;
			}
			if (part->nlmsg_type == NLMSG_DONE) {
				sawDone = true;
				continue;
			}
			if (each) {
				status_t status = each(part);
				if (status != B_OK)
					return status;
			}
		}
		if (sawDone)
			return B_OK;
	}
}


status_t
NetlinkSocket::Receive(std::vector<uint8_t>& buffer)
{
	if (fFD < 0)
		return fStatus;
	buffer.resize(16384);
	for (;;) {
		ssize_t got = ::recv(fFD, buffer.data(), buffer.size(), 0);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return B_FROM_POSIX_ERROR(errno);
		}
		buffer.resize(got);
		return B_OK;
	}
}


const rtattr*
FindAttribute(const nlmsghdr* header, int headerLength, unsigned type)
{
	int length = header->nlmsg_len - NLMSG_LENGTH(headerLength);
	const rtattr* attribute = reinterpret_cast<const rtattr*>(
		reinterpret_cast<const char*>(header) + NLMSG_LENGTH(headerLength));
	for (; RTA_OK(attribute, length); attribute = RTA_NEXT(attribute, length)) {
		unsigned bare = attribute->rta_type;
#ifdef NLA_TYPE_MASK
		bare &= NLA_TYPE_MASK;
#endif
		if (bare == type)
			return attribute;
	}
	return NULL;
}


status_t ReadLinkCounters(const nlmsghdr* header, rtnl_link_stats64& stats);

static LinkSnapshot
ParseLink(const nlmsghdr* header)
{
	LinkSnapshot link;
	memset(&link, 0, sizeof(link));
	const ifinfomsg* info = reinterpret_cast<const ifinfomsg*>(NLMSG_DATA(header));
	link.index = info->ifi_index;
	link.flags = info->ifi_flags;
	link.type = info->ifi_type;

	const rtattr* name = FindAttribute(header, sizeof(ifinfomsg), IFLA_IFNAME);
	if (name != NULL)
		CopyName(link.name, reinterpret_cast<const char*>(RTA_DATA(name)));

	const rtattr* mtu = FindAttribute(header, sizeof(ifinfomsg), IFLA_MTU);
	if (mtu != NULL && RTA_PAYLOAD(mtu) >= (int)sizeof(unsigned))
		memcpy(&link.mtu, RTA_DATA(mtu), sizeof(unsigned));

	const rtattr* address = FindAttribute(header, sizeof(ifinfomsg), IFLA_ADDRESS);
	if (address != NULL) {
		int payload = RTA_PAYLOAD(address);
		if (payload > 8)
			payload = 8;
		if (payload > 0) {
			memcpy(link.hw, RTA_DATA(address), payload);
			link.hwLen = (uint8_t)payload;
		}
	}

	if (ReadLinkCounters(header, link.stats) == B_OK)
		link.hasStats = true;
	return link;
}


static void
WidenStats(const rtnl_link_stats& source, rtnl_link_stats64& target)
{
	memset(&target, 0, sizeof(target));
	target.rx_packets = source.rx_packets;
	target.tx_packets = source.tx_packets;
	target.rx_bytes = source.rx_bytes;
	target.tx_bytes = source.tx_bytes;
	target.rx_errors = source.rx_errors;
	target.tx_errors = source.tx_errors;
	target.rx_dropped = source.rx_dropped;
	target.tx_dropped = source.tx_dropped;
	target.multicast = source.multicast;
	target.collisions = source.collisions;
	target.rx_length_errors = source.rx_length_errors;
	target.rx_over_errors = source.rx_over_errors;
	target.rx_crc_errors = source.rx_crc_errors;
	target.rx_frame_errors = source.rx_frame_errors;
	target.rx_fifo_errors = source.rx_fifo_errors;
	target.rx_missed_errors = source.rx_missed_errors;
	target.tx_aborted_errors = source.tx_aborted_errors;
	target.tx_carrier_errors = source.tx_carrier_errors;
	target.tx_fifo_errors = source.tx_fifo_errors;
	target.tx_heartbeat_errors = source.tx_heartbeat_errors;
	target.tx_window_errors = source.tx_window_errors;
}


status_t
ReadLinkCounters(const nlmsghdr* header, rtnl_link_stats64& stats)
{
	memset(&stats, 0, sizeof(stats));
	if (header == NULL || header->nlmsg_len < NLMSG_LENGTH(sizeof(ifinfomsg)))
		return B_BAD_VALUE;

	const rtattr* wide = FindAttribute(header, sizeof(ifinfomsg), IFLA_STATS64);
	if (wide != NULL && RTA_PAYLOAD(wide) >= (int)sizeof(rtnl_link_stats64)) {
		memcpy(&stats, RTA_DATA(wide), sizeof(rtnl_link_stats64));
		return B_OK;
	}

	const rtattr* narrow = FindAttribute(header, sizeof(ifinfomsg), IFLA_STATS);
	if (narrow != NULL && RTA_PAYLOAD(narrow) >= (int)sizeof(rtnl_link_stats)) {
		rtnl_link_stats source;
		memcpy(&source, RTA_DATA(narrow), sizeof(source));
		WidenStats(source, stats);
		return B_OK;
	}
	return B_NOT_SUPPORTED;
}


status_t
ListLinks(std::vector<LinkSnapshot>& links)
{
	links.clear();
	NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();

	NetlinkMessage message(RTM_GETLINK, sizeof(ifinfomsg));
	ifinfomsg* info = reinterpret_cast<ifinfomsg*>(message.Header());
	info->ifi_family = AF_UNSPEC;
	return socket.Talk(message, NLM_F_DUMP,
		[&links](const nlmsghdr* header) {
			if (header->nlmsg_type != RTM_NEWLINK)
				return B_OK;
			links.push_back(ParseLink(header));
			return B_OK;
		});
}


status_t
FindLink(const char* name, LinkSnapshot& link)
{
	if (name == NULL || name[0] == '\0')
		return B_BAD_VALUE;
	std::vector<LinkSnapshot> links;
	status_t status = ListLinks(links);
	if (status != B_OK)
		return status;
	for (size_t i = 0; i < links.size(); i++) {
		if (strcmp(links[i].name, name) == 0) {
			link = links[i];
			return B_OK;
		}
	}
	return B_NAME_NOT_FOUND;
}


status_t
FindLinkByIndex(unsigned index, LinkSnapshot& link)
{
	std::vector<LinkSnapshot> links;
	status_t status = ListLinks(links);
	if (status != B_OK)
		return status;
	for (size_t i = 0; i < links.size(); i++) {
		if ((unsigned)links[i].index == index) {
			link = links[i];
			return B_OK;
		}
	}
	return B_NAME_NOT_FOUND;
}


status_t
SetLinkFlags(int index, unsigned flags, unsigned changeMask)
{
	NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();
	NetlinkMessage message(RTM_NEWLINK, sizeof(ifinfomsg));
	ifinfomsg* info = reinterpret_cast<ifinfomsg*>(message.Header());
	info->ifi_family = AF_UNSPEC;
	info->ifi_index = index;
	info->ifi_flags = flags;
	info->ifi_change = changeMask;
	return socket.Talk(message, 0, std::function<status_t(const nlmsghdr*)>());
}


status_t
SetLinkMtu(int index, unsigned mtu)
{
	NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();
	NetlinkMessage message(RTM_NEWLINK, sizeof(ifinfomsg));
	ifinfomsg* info = reinterpret_cast<ifinfomsg*>(message.Header());
	info->ifi_family = AF_UNSPEC;
	info->ifi_index = index;
	message.AddAttribute(IFLA_MTU, &mtu, sizeof(mtu));
	return socket.Talk(message, 0, std::function<status_t(const nlmsghdr*)>());
}


static AddrSnapshot
ParseAddress(const nlmsghdr* header)
{
	AddrSnapshot address;
	memset(&address, 0, sizeof(address));
	const ifaddrmsg* info = reinterpret_cast<const ifaddrmsg*>(NLMSG_DATA(header));
	address.ifindex = info->ifa_index;
	address.family = info->ifa_family;
	address.prefix = info->ifa_prefixlen;
	address.flags = info->ifa_flags;

	const rtattr* extended = FindAttribute(header, sizeof(ifaddrmsg), IFA_FLAGS);
	if (extended != NULL && RTA_PAYLOAD(extended) >= (int)sizeof(uint32_t)) {
		uint32_t flags = 0;
		memcpy(&flags, RTA_DATA(extended), sizeof(flags));
		address.flags = flags;
	}

	const rtattr* local = FindAttribute(header, sizeof(ifaddrmsg), IFA_LOCAL);
	if (local == NULL)
		local = FindAttribute(header, sizeof(ifaddrmsg), IFA_ADDRESS);
	if (local != NULL) {
		int payload = RTA_PAYLOAD(local);
		if (payload > 16)
			payload = 16;
		if (payload > 0) {
			memcpy(address.local, RTA_DATA(local), payload);
			address.localLen = payload;
		}
	}

	const rtattr* broadcast = FindAttribute(header, sizeof(ifaddrmsg),
		IFA_BROADCAST);
	if (broadcast != NULL) {
		int payload = RTA_PAYLOAD(broadcast);
		if (payload > 16)
			payload = 16;
		if (payload > 0) {
			memcpy(address.broadcast, RTA_DATA(broadcast), payload);
			address.broadcastLen = payload;
		}
	}
	return address;
}


status_t
ListAddresses(std::vector<AddrSnapshot>& addresses)
{
	addresses.clear();
	NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();
	NetlinkMessage message(RTM_GETADDR, sizeof(ifaddrmsg));
	return socket.Talk(message, NLM_F_DUMP,
		[&addresses](const nlmsghdr* header) {
			if (header->nlmsg_type != RTM_NEWADDR)
				return B_OK;
			addresses.push_back(ParseAddress(header));
			return B_OK;
		});
}


static status_t
AddressRequest(uint16_t type, uint16_t flags, int index, int family,
	const void* address, size_t addressLength, int prefix,
	const void* broadcast, size_t broadcastLength)
{
	NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();
	NetlinkMessage message(type, sizeof(ifaddrmsg));
	ifaddrmsg* info = reinterpret_cast<ifaddrmsg*>(message.Header());
	info->ifa_family = family;
	info->ifa_prefixlen = prefix;
	info->ifa_index = index;
	info->ifa_scope = RT_SCOPE_UNIVERSE;
	if (address != NULL && addressLength > 0) {
		message.AddAttribute(IFA_LOCAL, address, addressLength);
		message.AddAttribute(IFA_ADDRESS, address, addressLength);
	}
	if (broadcast != NULL && broadcastLength > 0)
		message.AddAttribute(IFA_BROADCAST, broadcast, broadcastLength);
	return socket.Talk(message, flags, std::function<status_t(const nlmsghdr*)>());
}


status_t
AddInterfaceAddress(int index, int family, const void* address,
	size_t addressLength, int prefix, const void* broadcast,
	size_t broadcastLength)
{
	return AddressRequest(RTM_NEWADDR, NLM_F_CREATE | NLM_F_EXCL, index, family,
		address, addressLength, prefix, broadcast, broadcastLength);
}


status_t
DeleteInterfaceAddress(int index, int family, const void* address,
	size_t addressLength, int prefix)
{
	return AddressRequest(RTM_DELADDR, 0, index, family, address, addressLength,
		prefix, NULL, 0);
}


static int
FamilyLength(int family)
{
	if (family == AF_INET)
		return 4;
	if (family == AF_INET6)
		return 16;
	return 0;
}


static void
CopyBytes(uint8_t* destination, int& length, const rtattr* attribute, int max)
{
	length = 0;
	if (attribute == NULL)
		return;
	int payload = RTA_PAYLOAD(attribute);
	if (payload > max)
		payload = max;
	if (payload <= 0)
		return;
	memcpy(destination, RTA_DATA(attribute), payload);
	length = payload;
}


status_t
ListRoutes(int family, std::vector<RouteSnapshot>& routes)
{
	routes.clear();
	NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();
	NetlinkMessage message(RTM_GETROUTE, sizeof(rtmsg));
	rtmsg* info = reinterpret_cast<rtmsg*>(message.Header());
	info->rtm_family = family;
	return socket.Talk(message, NLM_F_DUMP,
		[&routes](const nlmsghdr* header) {
			if (header->nlmsg_type != RTM_NEWROUTE)
				return B_OK;
			const rtmsg* routeInfo = reinterpret_cast<const rtmsg*>(
				NLMSG_DATA(header));
			RouteSnapshot route;
			memset(&route, 0, sizeof(route));
			route.family = routeInfo->rtm_family;
			route.dstPrefix = routeInfo->rtm_dst_len;
			route.flags = routeInfo->rtm_flags;
			int max = FamilyLength(route.family);
			if (max == 0)
				max = 16;
			CopyBytes(route.dst, route.dstLen,
				FindAttribute(header, sizeof(rtmsg), RTA_DST), max);
			CopyBytes(route.gateway, route.gatewayLen,
				FindAttribute(header, sizeof(rtmsg), RTA_GATEWAY), max);
			CopyBytes(route.prefsrc, route.prefsrcLen,
				FindAttribute(header, sizeof(rtmsg), RTA_PREFSRC), max);
			const rtattr* oif = FindAttribute(header, sizeof(rtmsg), RTA_OIF);
			if (oif != NULL && RTA_PAYLOAD(oif) >= (int)sizeof(int))
				memcpy(&route.oif, RTA_DATA(oif), sizeof(int));
			const rtattr* metrics = FindAttribute(header, sizeof(rtmsg),
				RTA_METRICS);
			if (metrics != NULL) {
				int length = RTA_PAYLOAD(metrics);
				const rtattr* nested = reinterpret_cast<const rtattr*>(
					RTA_DATA(metrics));
				for (; RTA_OK(nested, length);
						nested = RTA_NEXT(nested, length)) {
					if (nested->rta_type == RTAX_MTU
						&& RTA_PAYLOAD(nested) >= (int)sizeof(unsigned)) {
						memcpy(&route.mtu, RTA_DATA(nested), sizeof(unsigned));
					}
				}
			}
			routes.push_back(route);
			return B_OK;
		});
}


status_t
ChangeRoute(bool add, int family, int oif, int prefix, const void* destination,
	size_t destinationLength, const void* gateway, size_t gatewayLength,
	const void* preferredSource, size_t preferredSourceLength, unsigned mtu,
	unsigned priority)
{
	NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();
	NetlinkMessage message(add ? RTM_NEWROUTE : RTM_DELROUTE, sizeof(rtmsg));
	rtmsg* info = reinterpret_cast<rtmsg*>(message.Header());
	info->rtm_family = family;
	info->rtm_dst_len = prefix;
	info->rtm_table = RT_TABLE_MAIN;
	info->rtm_protocol = RTPROT_STATIC;
	info->rtm_scope = gatewayLength > 0 ? RT_SCOPE_UNIVERSE : RT_SCOPE_LINK;
	info->rtm_type = RTN_UNICAST;
	if (destination != NULL && destinationLength > 0 && prefix > 0)
		message.AddAttribute(RTA_DST, destination, destinationLength);
	if (gateway != NULL && gatewayLength > 0)
		message.AddAttribute(RTA_GATEWAY, gateway, gatewayLength);
	if (preferredSource != NULL && preferredSourceLength > 0)
		message.AddAttribute(RTA_PREFSRC, preferredSource, preferredSourceLength);
	if (oif > 0)
		message.AddAttribute(RTA_OIF, &oif, sizeof(oif));
	if (priority > 0)
		message.AddAttribute(RTA_PRIORITY, &priority, sizeof(priority));
	if (mtu > 0) {
		size_t nested = message.BeginNested(RTA_METRICS);
		message.AddAttribute(RTAX_MTU, &mtu, sizeof(mtu));
		message.EndNested(nested);
	}
	uint16_t flags = add ? (uint16_t)(NLM_F_CREATE | NLM_F_EXCL) : 0;
	return socket.Talk(message, flags, std::function<status_t(const nlmsghdr*)>());
}

} // namespace kanso
