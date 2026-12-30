/*
 * rtnetlink helper. Request/response with sequence numbers, multipart
 * dumps, and NLMSG_ERROR mapped through B_FROM_POSIX_ERROR.
 */
#ifndef KANSO_NETLINK_H
#define KANSO_NETLINK_H

#include <linux/rtnetlink.h>

#include <SupportDefs.h>

#include <cstddef>
#include <cstdint>
#include <functional>
#include <vector>

namespace kanso {

/* Kernel IFF_LOWER_UP (linux/if.h bit 16). Not a #define: glibc's
   net/if.h stops at bit 15, and a macro would be a shim. */
constexpr unsigned kIffLowerUp = 1u << 16;

struct LinkSnapshot {
	int			index;
	unsigned		flags;
	unsigned		type;
	unsigned		mtu;
	char			name[16];
	uint8_t			hw[8];
	uint8_t			hwLen;
	bool			hasStats;
	rtnl_link_stats64	stats;
};

struct AddrSnapshot {
	int		ifindex;
	int		family;
	int		prefix;
	unsigned	flags;
	uint8_t		local[16];
	int		localLen;
	uint8_t		broadcast[16];
	int		broadcastLen;
};

struct RouteSnapshot {
	int		family;
	int		dstPrefix;
	int		oif;
	unsigned	flags;
	unsigned	mtu;
	uint8_t		dst[16];
	int		dstLen;
	uint8_t		gateway[16];
	int		gatewayLen;
	uint8_t		prefsrc[16];
	int		prefsrcLen;
};

class NetlinkMessage {
public:
	explicit		NetlinkMessage(uint16_t type, size_t headerLength);

	void*			Header();
	const nlmsghdr*		Hdr() const;
	nlmsghdr*		Hdr();
	std::vector<uint8_t>&	Buffer() { return fBuffer; }

	void			AddAttribute(uint16_t type, const void* data,
					size_t length);
	size_t			BeginNested(uint16_t type);
	void			EndNested(size_t offset);

private:
	std::vector<uint8_t>	fBuffer;
};

class NetlinkSocket {
public:
				NetlinkSocket();
	explicit		NetlinkSocket(uint32_t groups);
				~NetlinkSocket();

	bool			IsOpen() const { return fFD >= 0; }
	status_t		OpenStatus() const { return fStatus; }
	int			FD() const { return fFD; }

	status_t		Talk(NetlinkMessage& message, uint16_t extraFlags,
					const std::function<status_t(const nlmsghdr*)>&
						each);
	status_t		Receive(std::vector<uint8_t>& buffer);

private:
	int			fFD;
	uint32_t		fSequence;
	uint32_t		fPort;
	status_t		fStatus;
};

const rtattr*	FindAttribute(const nlmsghdr* header, int headerLength,
			unsigned type);

/* IFLA_STATS64, or IFLA_STATS widened to 64-bit. Neither attribute
   is B_NOT_SUPPORTED. A short message is B_BAD_VALUE. */
status_t	ReadLinkCounters(const nlmsghdr* header, rtnl_link_stats64& stats);

status_t	ListLinks(std::vector<LinkSnapshot>& links);
status_t	FindLink(const char* name, LinkSnapshot& link);
status_t	FindLinkByIndex(unsigned index, LinkSnapshot& link);
status_t	SetLinkFlags(int index, unsigned flags, unsigned changeMask);
status_t	SetLinkMtu(int index, unsigned mtu);
status_t	ListAddresses(std::vector<AddrSnapshot>& addresses);
status_t	AddInterfaceAddress(int index, int family, const void* address,
			size_t addressLength, int prefix, const void* broadcast,
			size_t broadcastLength);
status_t	DeleteInterfaceAddress(int index, int family, const void* address,
			size_t addressLength, int prefix);
status_t	ListRoutes(int family, std::vector<RouteSnapshot>& routes);
status_t	ChangeRoute(bool add, int family, int oif, int prefix,
			const void* destination, size_t destinationLength,
			const void* gateway, size_t gatewayLength,
			const void* preferredSource, size_t preferredSourceLength,
			unsigned mtu = 0, unsigned priority = 0);

} // namespace kanso

#endif
