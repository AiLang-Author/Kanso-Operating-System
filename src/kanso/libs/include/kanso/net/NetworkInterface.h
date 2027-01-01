/*
 * Copyright 2010, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _NETWORK_INTERFACE_H
#define _NETWORK_INTERFACE_H


#include <net/if.h>

/* Flags() is Linux ifi_flags. Kanso's IFF_LINK is 0x1000, which is Linux
   IFF_MULTICAST, so that constant would claim carrier on a multicast
   interface with no link. Bit 16 is IFF_LOWER_UP, the bit HasLink() reads.
   Linux does not report "configuring". Bit 31 is not an ifi_flags bit, so
   the configuring check stays false. */
#ifndef IFF_LINK
#define IFF_LINK (1u << 16)
#endif
#ifndef IFF_CONFIGURING
#define IFF_CONFIGURING (1u << 31)
#endif

#include <ObjectList.h>
#include <NetworkAddress.h>

/* Userspace counters for GetStats(). Not an ifreq and not passed to
   ioctl. Packet counters are uint32; a larger kernel counter saturates
   at 0xffffffff. Linux has no transmitted-multicast counter:
   send.multicast_packets is always kIfreqStatsUnavailable, which is not a
   count. In any other field the same value is a saturated counter. */
const uint32 kIfreqStatsUnavailable = 0xffffffffu;

struct ifreq_stats {
	struct {
		uint32		packets;
		uint32		errors;
		uint64		bytes;
		uint32		multicast_packets;
		uint32		dropped;
	} receive;
	struct {
		uint32		packets;
		uint32		errors;
		uint64		bytes;
		uint32		multicast_packets;
		uint32		dropped;
	} send;
	uint32			collisions;
};


class BNetworkInterface;
class BNetworkRoute;


class BNetworkInterfaceAddress {
public:
								BNetworkInterfaceAddress();
								~BNetworkInterfaceAddress();

			status_t			SetTo(const BNetworkInterface& interface,
									int32 index);

			void				SetAddress(const BNetworkAddress& address);
			void				SetMask(const BNetworkAddress& mask);
			void				SetBroadcast(const BNetworkAddress& broadcast);
			void				SetDestination(
									const BNetworkAddress& destination);

			BNetworkAddress&	Address() { return fAddress; }
			BNetworkAddress&	Mask() { return fMask; }
			BNetworkAddress&	Broadcast() { return fBroadcast; }
			BNetworkAddress&	Destination() { return fBroadcast; }

			const BNetworkAddress& Address() const { return fAddress; }
			const BNetworkAddress& Mask() const { return fMask; }
			const BNetworkAddress& Broadcast() const { return fBroadcast; }
			const BNetworkAddress& Destination() const { return fBroadcast; }

			void				SetFlags(uint32 flags);
			uint32				Flags() const { return fFlags; }

			int32				Index() const { return fIndex; }

private:
			int32				fIndex;
			BNetworkAddress		fAddress;
			BNetworkAddress		fMask;
			BNetworkAddress		fBroadcast;
			uint32				fFlags;
};


class BNetworkInterface {
public:
								BNetworkInterface();
								BNetworkInterface(const char* name);
								BNetworkInterface(uint32 index);
								~BNetworkInterface();

			void				Unset();
			void				SetTo(const char* name);
			status_t			SetTo(uint32 index);

			bool				Exists() const;

			const char*			Name() const;
			uint32				Index() const;
			uint32				Flags() const;
			uint32				MTU() const;
			/* Mbit/s from ethtool, or -1 when the speed is unknown. */
			int32				LinkSpeed() const;
			bool				IsFullDuplex() const;
			bool				AutoNegotiation() const;
			/* Linux has no per-interface metric. Metric() is 0.
			   SetMetric() returns B_NOT_SUPPORTED. Route metric is separate. */
			uint32				Metric() const;
			/* ARPHRD_* from the link. */
			uint32				Type() const;
			status_t			GetStats(ifreq_stats& stats);
			/* True when the kernel reports IFF_LOWER_UP (bit 16). */
			bool				HasLink() const;

			status_t			SetFlags(uint32 flags);
			status_t			SetMTU(uint32 mtu);
			status_t			SetLinkSettings(int32 speedMbit, bool fullDuplex,
									bool autoneg);
			status_t			SetMetric(uint32 metric);

			int32				CountAddresses() const;
			status_t			GetAddressAt(int32 index,
									BNetworkInterfaceAddress& address);
			int32				FindAddress(const BNetworkAddress& address);
			int32				FindFirstAddress(int family);

			status_t			AddAddress(
									const BNetworkInterfaceAddress& address);
			status_t			AddAddress(const BNetworkAddress& address);
			status_t			SetAddress(
									const BNetworkInterfaceAddress& address);
			status_t			RemoveAddress(
									const BNetworkInterfaceAddress& address);
			status_t			RemoveAddress(const BNetworkAddress& address);
			status_t			RemoveAddressAt(int32 index);

			status_t			GetHardwareAddress(BNetworkAddress& address);

			status_t			AddRoute(const BNetworkRoute& route);
			status_t			AddDefaultRoute(const BNetworkAddress& gateway);
			status_t			RemoveRoute(const BNetworkRoute& route);
			status_t			RemoveRoute(int family,
									const BNetworkRoute& route);
			status_t			RemoveDefaultRoute(int family);
			status_t			GetRoutes(int family,
									BObjectList<BNetworkRoute, true>& routes) const;
			status_t			GetDefaultRoute(int family,
									BNetworkRoute& route) const;
			status_t			GetDefaultGateway(int family,
									BNetworkAddress& gateway) const;

			status_t			AutoConfigure(int family);

private:
			char				fName[IF_NAMESIZE];
			BList				fAddresses;
};


#endif	// _NETWORK_INTERFACE_H
