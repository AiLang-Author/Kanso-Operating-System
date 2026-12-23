/*
 * Copyright 2008, Haiku, Inc. All Rights Reserved.
 * Distributed under the terms of the MIT License.
 */

/*!	One rtnetlink socket and one watcher thread translate link, address,
	and route events into B_NETWORK_MONITOR messages.

	Each event goes to every watcher whose flags ask for it, with
	BMessenger::SendMessage, and to the kanso::NetworkEventSink if
	net_server set one. The thread runs in the watching process.
*/

#include <NetworkNotifications.h>

#include <errno.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <Message.h>

#include "linux/Ethtool.h"
#include "linux/Netlink.h"
#include "linux/NetworkSink.h"


static std::mutex gLock;
static std::condition_variable gReadyCv;
static std::vector<std::pair<BMessenger, uint32> > gWatchers;
static std::map<int, unsigned> gKnownFlags;
static std::thread gThread;
static std::atomic<bool> gStop(false);
static bool gReady = false;
static bool gFailed = false;
static status_t gStatus = B_OK;
static kanso::NetworkEventSink* gSink = NULL;

static void WatchLoop();
static void StopThread();


namespace kanso {

void
SetNetworkEventSink(NetworkEventSink* sink)
{
	bool stop = false;
	{
		std::unique_lock<std::mutex> guard(gLock);
		gSink = sink;
		if (sink != NULL && !gThread.joinable()) {
			gStop.store(false);
			gReady = false;
			gFailed = false;
			gStatus = B_OK;
			gThread = std::thread(WatchLoop);
			/* The sink owner scans the links when this returns. That scan
			   must come after the watcher's snapshot: a change between the
			   two would be in the snapshot and never sent. WatchLoop sets
			   one of the two flags after one bounded netlink dump. */
			gReadyCv.wait(guard, []() {
				return gReady || gFailed;
			});
		}
		if (sink == NULL && gWatchers.empty())
			stop = true;
	}
	if (stop)
		StopThread();
}

} // namespace kanso


static void
Deliver(const BMessage& message, uint32 mask)
{
	kanso::NetworkEventSink* sink = NULL;
	std::vector<BMessenger> targets;
	{
		std::lock_guard<std::mutex> guard(gLock);
		sink = gSink;
		for (size_t i = 0; i < gWatchers.size(); i++) {
			if ((gWatchers[i].second & mask) != 0)
				targets.push_back(gWatchers[i].first);
		}
	}
	if (sink != NULL)
		sink->Deliver(message);
	/* The watcher thread runs in the watching process, so each target is a
	   handler of this team. */
	for (size_t i = 0; i < targets.size(); i++)
		targets[i].SendMessage(const_cast<BMessage*>(&message));
}


static bool
AnyoneWants(uint32 mask)
{
	std::lock_guard<std::mutex> guard(gLock);
	/* net_server's sink wants every event the monitor can produce. */
	if (gSink != NULL)
		return true;
	for (size_t i = 0; i < gWatchers.size(); i++) {
		if ((gWatchers[i].second & mask) != 0)
			return true;
	}
	return false;
}


static void
EmitInterface(int32 opcode, const char* name, unsigned oldFlags,
	unsigned newFlags, bool flagsDiffer)
{
	if (!AnyoneWants(B_WATCH_NETWORK_INTERFACE_CHANGES))
		return;
	BMessage message(B_NETWORK_MONITOR);
	message.AddInt32("opcode", opcode);
	message.AddString("interface", name == NULL ? "" : name);
	if (flagsDiffer) {
		message.AddInt32("old flags", (int32)oldFlags);
		message.AddInt32("new flags", (int32)newFlags);
	}
	Deliver(message, B_WATCH_NETWORK_INTERFACE_CHANGES);
}


static void
EmitLink(const char* name, int32 speed)
{
	if (!AnyoneWants(B_WATCH_NETWORK_LINK_CHANGES))
		return;
	BMessage message(B_NETWORK_MONITOR);
	message.AddInt32("opcode", B_NETWORK_DEVICE_LINK_CHANGED);
	message.AddString("device", name == NULL ? "" : name);
	if (speed >= 0)
		message.AddInt64("link speed", (int64)speed);
	Deliver(message, B_WATCH_NETWORK_LINK_CHANGES);
}


static void
EmitEvent(const char* name, const char* event)
{
	if (!AnyoneWants(B_WATCH_NETWORK_INTERFACE_CHANGES))
		return;
	BMessage message(B_NETWORK_MONITOR);
	message.AddInt32("opcode", B_NETWORK_INTERFACE_CHANGED);
	message.AddString("interface", name == NULL ? "" : name);
	/* No Kanso route opcode. Address and route events reuse
	   B_NETWORK_INTERFACE_CHANGED and carry this string. */
	message.AddString("event", event);
	Deliver(message, B_WATCH_NETWORK_INTERFACE_CHANGES);
}


static void
NameForIndex(int index, char* name, size_t length)
{
	name[0] = '\0';
	if (if_indextoname(index, name) == NULL)
		snprintf(name, length, "%d", index);
}


static void
OnLink(const nlmsghdr* header, bool removed)
{
	const ifinfomsg* info = reinterpret_cast<const ifinfomsg*>(
		NLMSG_DATA(header));
	char name[IF_NAMESIZE];
	const rtattr* attribute = kanso::FindAttribute(header, sizeof(ifinfomsg),
		IFLA_IFNAME);
	if (attribute != NULL)
		snprintf(name, sizeof(name), "%s",
			reinterpret_cast<const char*>(RTA_DATA(attribute)));
	else
		NameForIndex(info->ifi_index, name, sizeof(name));

	unsigned flags = info->ifi_flags;
	unsigned previous = 0;
	bool known = false;
	{
		std::lock_guard<std::mutex> guard(gLock);
		std::map<int, unsigned>::iterator it = gKnownFlags.find(info->ifi_index);
		if (it != gKnownFlags.end()) {
			known = true;
			previous = it->second;
		}
		if (removed)
			gKnownFlags.erase(info->ifi_index);
		else
			gKnownFlags[info->ifi_index] = flags;
	}

	if (removed) {
		EmitInterface(B_NETWORK_INTERFACE_REMOVED, name, previous, 0, known);
		return;
	}
	if (!known) {
		EmitInterface(B_NETWORK_INTERFACE_ADDED, name, 0, flags, true);
	} else if (previous != flags) {
		EmitInterface(B_NETWORK_INTERFACE_CHANGED, name, previous, flags, true);
	}

	unsigned lower = flags & kanso::kIffLowerUp;
	unsigned lowerBefore = previous & kanso::kIffLowerUp;
	if (lower != lowerBefore) {
		int32 speed = -1;
		kanso::LinkMedia media;
		if (kanso::GetLinkMedia(name, media) == B_OK)
			speed = media.speedMbit;
		EmitLink(name, speed);
	}
}


static void
OnAddress(const nlmsghdr* header, bool removed)
{
	const ifaddrmsg* info = reinterpret_cast<const ifaddrmsg*>(
		NLMSG_DATA(header));
	char name[IF_NAMESIZE];
	NameForIndex(info->ifa_index, name, sizeof(name));
	EmitEvent(name, removed ? "address-removed" : "address-added");
}


static void
OnRoute(const nlmsghdr* header, bool removed)
{
	const rtattr* oif = kanso::FindAttribute(header, sizeof(rtmsg), RTA_OIF);
	int index = 0;
	if (oif != NULL && RTA_PAYLOAD(oif) >= (int)sizeof(int))
		memcpy(&index, RTA_DATA(oif), sizeof(index));
	char name[IF_NAMESIZE];
	if (index > 0)
		NameForIndex(index, name, sizeof(name));
	else
		name[0] = '\0';
	EmitEvent(name, removed ? "route-removed" : "route-added");
}


static void
Dispatch(std::vector<uint8_t>& buffer)
{
	unsigned length = buffer.size();
	for (nlmsghdr* part = reinterpret_cast<nlmsghdr*>(buffer.data());
			NLMSG_OK(part, length); part = NLMSG_NEXT(part, length)) {
		switch (part->nlmsg_type) {
			case RTM_NEWLINK:
				OnLink(part, false);
				break;
			case RTM_DELLINK:
				OnLink(part, true);
				break;
			case RTM_NEWADDR:
				OnAddress(part, false);
				break;
			case RTM_DELADDR:
				OnAddress(part, true);
				break;
			case RTM_NEWROUTE:
				OnRoute(part, false);
				break;
			case RTM_DELROUTE:
				OnRoute(part, true);
				break;
			default:
				break;
		}
	}
}


static void
WatchLoop()
{
	const uint32 groups = RTMGRP_LINK | RTMGRP_IPV4_IFADDR | RTMGRP_IPV6_IFADDR
		| RTMGRP_IPV4_ROUTE | RTMGRP_IPV6_ROUTE;
	kanso::NetlinkSocket socket(groups);
	{
		std::lock_guard<std::mutex> guard(gLock);
		gKnownFlags.clear();
		if (socket.IsOpen()) {
			std::vector<kanso::LinkSnapshot> links;
			if (kanso::ListLinks(links) == B_OK) {
				for (size_t i = 0; i < links.size(); i++)
					gKnownFlags[links[i].index] = links[i].flags;
			}
			gStatus = B_OK;
			gReady = true;
			gFailed = false;
		} else {
			gStatus = socket.OpenStatus();
			gFailed = true;
			gReady = false;
		}
	}
	gReadyCv.notify_all();
	if (!socket.IsOpen())
		return;

	while (!gStop.load()) {
		pollfd pfd;
		pfd.fd = socket.FD();
		pfd.events = POLLIN;
		pfd.revents = 0;
		int result = poll(&pfd, 1, 200);
		if (result < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (result == 0)
			continue;
		std::vector<uint8_t> buffer;
		if (socket.Receive(buffer) != B_OK)
			continue;
		Dispatch(buffer);
	}
}


static void
StopThread()
{
	std::thread exiting;
	{
		std::lock_guard<std::mutex> guard(gLock);
		gStop.store(true);
		exiting = std::move(gThread);
		gReady = false;
		gFailed = false;
	}
	if (exiting.joinable())
		exiting.join();
}


status_t
start_watching_network(uint32 flags, const BMessenger& target)
{
	if (flags == 0) {
		bool last = false;
		{
			std::lock_guard<std::mutex> guard(gLock);
			for (size_t i = 0; i < gWatchers.size(); i++) {
				if (gWatchers[i].first == target) {
					gWatchers.erase(gWatchers.begin() + i);
					break;
				}
			}
			last = gWatchers.empty() && gSink == NULL;
		}
		if (last)
			StopThread();
		return B_OK;
	}

	{
		std::unique_lock<std::mutex> guard(gLock);
		bool found = false;
		for (size_t i = 0; i < gWatchers.size(); i++) {
			if (gWatchers[i].first == target) {
				gWatchers[i].second = flags;
				found = true;
				break;
			}
		}
		if (!found)
			gWatchers.push_back(std::make_pair(target, flags));

		if (!gThread.joinable()) {
			gStop.store(false);
			gReady = false;
			gFailed = false;
			gStatus = B_OK;
			gThread = std::thread(WatchLoop);
		}
		gReadyCv.wait_for(guard, std::chrono::seconds(2), []() {
			return gReady || gFailed;
		});
		if (gFailed || !gReady)
			return gStatus != B_OK ? gStatus : B_ERROR;
	}
	return B_OK;
}


status_t
start_watching_network(uint32 flags, const BHandler* handler,
	const BLooper* looper)
{
	const BMessenger target(handler, looper);
	return start_watching_network(flags, target);
}


status_t
stop_watching_network(const BMessenger& target)
{
	return start_watching_network(0, target);
}


status_t
stop_watching_network(const BHandler* handler, const BLooper* looper)
{
	const BMessenger target(handler, looper);
	return stop_watching_network(target);
}
