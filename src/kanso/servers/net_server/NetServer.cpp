#include "KansoNetServer.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <vector>

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <NetServer.h>
#include <NetworkDevice.h>
#include <NetworkInterface.h>
#include <NetworkNotifications.h>
#include <NetworkRoster.h>

#include "AutoconfigLooper.h"
#include "Supplicant.h"
#include "linux/Netlink.h"
#include "linux/ServiceAddress.h"
#include "linux/Wpa.h"


using namespace BNetworkKit;


static const char*
Leaf(const char* name, char* buffer, size_t length)
{
	if (name == NULL || name[0] == '\0' || buffer == NULL || length == 0)
		return NULL;
	const char* slash = strrchr(name, '/');
	const char* leaf = (slash != NULL) ? slash + 1 : name;
	if (leaf[0] == '\0')
		return NULL;
	snprintf(buffer, length, "%s", leaf);
	return buffer;
}


static status_t
ResolvPath(std::string& path)
{
	const char* root = getenv("KANSO_SETTINGS_DIRECTORY");
	if (root == NULL || root[0] == '\0')
		root = "/etc/kanso";
	path.assign(root);
	if (path.empty() || path[path.size() - 1] != '/')
		path += '/';
	path += "network/resolv.conf";
	return B_OK;
}


static status_t
AddOneAddress(BNetworkInterface& interface,
	const BNetworkInterfaceAddressSettings& settings)
{
	if (settings.Address().IsEmpty())
		return B_OK;
	if (interface.FindAddress(settings.Address()) >= 0)
		return B_OK;

	BNetworkInterfaceAddress address;
	address.SetAddress(settings.Address());
	if (!settings.Mask().IsEmpty())
		address.SetMask(settings.Mask());
	if (!settings.Broadcast().IsEmpty())
		address.SetBroadcast(settings.Broadcast());
	else if (!settings.Peer().IsEmpty())
		address.SetDestination(settings.Peer());

	status_t status = interface.AddAddress(address);
	if (status == B_FILE_EXISTS)
		return B_OK;
	return status;
}


/* Removes the interface's IPv4 link-local addresses (169.254.0.0/16). */
static void
RemoveLinkLocal(BNetworkInterface& interface)
{
	for (int32 index = interface.CountAddresses() - 1; index >= 0; index--) {
		BNetworkInterfaceAddress address;
		if (interface.GetAddressAt(index, address) != B_OK
			|| address.Address().Family() != AF_INET) {
			continue;
		}
		const sockaddr_in& in = reinterpret_cast<const sockaddr_in&>(
			address.Address().SockAddr());
		if ((ntohl(in.sin_addr.s_addr) & 0xffff0000) == 0xa9fe0000)
			interface.RemoveAddress(address.Address());
	}
}


/* Removes the interface's addresses of one family, and its default route
   for that family. IPv6 link-local addresses stay: the link needs them. */
static void
RemoveFamily(BNetworkInterface& interface, int family)
{
	for (int32 index = interface.CountAddresses() - 1; index >= 0; index--) {
		BNetworkInterfaceAddress address;
		if (interface.GetAddressAt(index, address) != B_OK
			|| address.Address().Family() != family) {
			continue;
		}
		if (family == AF_INET6 && address.Address().IsLinkLocal())
			continue;
		interface.RemoveAddress(address.Address());
	}
	interface.RemoveDefaultRoute(family);
}


/* The account on the glass. 0 when the file is missing, empty, or not
   a desktop uid. The lock screen does not clear the file. */
static uid_t
ReadActiveUid()
{
	FILE* file = fopen("/run/kanso/active-uid", "r");
	if (file == NULL)
		return 0;
	char buf[32];
	if (fgets(buf, sizeof(buf), file) == NULL) {
		fclose(file);
		return 0;
	}
	fclose(file);
	char* end = NULL;
	errno = 0;
	long value = strtol(buf, &end, 10);
	if (end == buf || errno != 0)
		return 0;
	if (value < 1000 || value > 59999)
		return 0;
	return (uid_t)value;
}


/* The one-time maintenance window. A non-empty regular file is enough.
   PID 1 deletes it before the network would otherwise come up again. */
static bool
OnceArmed()
{
	struct stat st;
	if (stat("/run/kanso/net-once", &st) != 0)
		return false;
	return S_ISREG(st.st_mode) && st.st_size > 0;
}


/* Tells whether the peer on a service connection may use this server.
   Root may. Otherwise only the account on the glass, and only outside
   every jail. An empty active-uid means nobody is signed in, so only
   root is accepted. A server that a user started for a test or a dev
   setup also accepts that user; the system's server runs as root, so
   this adds nobody there. A store package runs in a jail cgroup on the host
   network, so it reaches the abstract socket; it gets nothing here. A
   peer that cannot be read is refused. */
static bool
PeerAllowed(int client)
{
	struct ucred cred;
	socklen_t length = sizeof(cred);
	if (getsockopt(client, SOL_SOCKET, SO_PEERCRED, &cred, &length) != 0
		|| cred.pid <= 0) {
		return false;
	}
	if (cred.uid != 0 && cred.uid != geteuid()) {
		uid_t active = ReadActiveUid();
		if (active == 0 || cred.uid != active)
			return false;
	}

	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/cgroup", (int)cred.pid);
	FILE* file = fopen(path, "r");
	if (file == NULL)
		return false;
	char line[512];
	bool read = fgets(line, sizeof(line), file) != NULL;
	fclose(file);
	if (!read)
		return false;
	return strstr(line, "/jail-") == NULL;
}


/* Tells whether interface settings hold an address entry for a family. */
static bool
NamesFamily(const BMessage& settings, int family)
{
	BMessage addressMessage;
	for (int32 index = 0; settings.FindMessage("address", index,
			&addressMessage) == B_OK; index++) {
		if (BNetworkInterfaceAddressSettings(addressMessage).Family()
				== family) {
			return true;
		}
	}
	return false;
}


NetServer::NetServer()
	:
	fListen(-1),
	fStopAccept(false),
	fMonitoring(false),
	fPresenceKnown(false),
	fSessionUp(false),
	fSessionUid(0)
{
}


NetServer::~NetServer()
{
	StopService();
	if (fMonitoring) {
		kanso::SetNetworkEventSink(NULL);
		fMonitoring = false;
	}
	StopAllWirelessSupplicants();
	StopAllDhcp();
}


bool
NetServer::ConfigureAllowed() const
{
	const char* allow = getenv("KANSO_NET_SERVER_CONFIGURE");
	if (allow != NULL && allow[0] == '1' && allow[1] == '\0')
		return true;

	struct stat selfNs;
	struct stat initNs;
	if (stat("/proc/self/ns/net", &selfNs) != 0
		|| stat("/proc/1/ns/net", &initNs) != 0) {
		return false;
	}
	return selfNs.st_ino != initNs.st_ino;
}


status_t
NetServer::StartService()
{
	if (fAcceptThread.joinable())
		return B_OK;

	int fd = ::socket(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);

	struct sockaddr_un address;
	socklen_t length = kanso_net_server_address(&address, getuid());
	if (length == 0) {
		close(fd);
		return B_NAME_TOO_LONG;
	}
	if (bind(fd, (struct sockaddr*)&address, length) != 0) {
		int error = errno;
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}
	if (listen(fd, 4) != 0) {
		int error = errno;
		close(fd);
		return B_FROM_POSIX_ERROR(error);
	}

	fStopAccept = false;
	fListen = fd;
	fAcceptThread = std::thread(&NetServer::AcceptLoop, this);
	return B_OK;
}


void
NetServer::StopService()
{
	fStopAccept = true;
	if (fListen >= 0) {
		shutdown(fListen, SHUT_RDWR);
		close(fListen);
		fListen = -1;
	}
	if (fAcceptThread.joinable())
		fAcceptThread.join();
}


void
NetServer::AcceptLoop()
{
	while (!fStopAccept) {
		int client = accept4(fListen, NULL, NULL, SOCK_CLOEXEC);
		if (client < 0) {
			if (errno == EINTR)
				continue;
			break;
		}

		std::vector<char> incoming(256 * 1024);
		ssize_t got = recv(client, &incoming[0], incoming.size(), 0);
		if (got > 0 && !PeerAllowed(client)) {
			BMessage refused(B_REPLY);
			refused.AddInt32("status", B_NOT_ALLOWED);
			ssize_t flatSize = refused.FlattenedSize();
			std::vector<char> outgoing(flatSize > 0 ? (size_t)flatSize : 0);
			if (flatSize > 0
				&& refused.Flatten(&outgoing[0], flatSize) == B_OK) {
				send(client, &outgoing[0], outgoing.size(), MSG_NOSIGNAL);
			}
		} else if (got > 0) {
			BMessage message;
			if (message.Unflatten(&incoming[0], (size_t)got) == B_OK) {
				BMessage reply(B_REPLY);
				Handle(message, &reply);
				ssize_t flatSize = reply.FlattenedSize();
				if (flatSize > 0) {
					std::vector<char> outgoing((size_t)flatSize);
					if (reply.Flatten(&outgoing[0], flatSize) == B_OK) {
						send(client, &outgoing[0], outgoing.size(),
							MSG_NOSIGNAL);
					}
				}
			}
		}
		close(client);
	}
}


status_t
NetServer::Run()
{
	if (!ConfigureAllowed())
		return B_NOT_ALLOWED;

	status_t status = StartService();
	if (status != B_OK)
		return status;

	kanso::SetNetworkEventSink(this);
	fMonitoring = true;

	EnsureLoopback();

	std::vector<kanso::LinkSnapshot> links;
	if (kanso::ListLinks(links) == B_OK) {
		for (size_t i = 0; i < links.size(); i++)
			Consider(links[i].name);
	}
	return B_OK;
}


void
NetServer::Deliver(const BMessage& event)
{
	int32 opcode = 0;
	if (event.FindInt32("opcode", &opcode) != B_OK)
		return;

	const char* name = NULL;
	if (event.FindString("device", &name) != B_OK)
		event.FindString("interface", &name);
	if (name == NULL || name[0] == '\0')
		return;

	char leaf[IF_NAMESIZE];
	if (Leaf(name, leaf, sizeof(leaf)) == NULL)
		return;

	if (opcode == B_NETWORK_INTERFACE_REMOVED) {
		StopDhcp(leaf);
		StopWirelessSupplicant(leaf);
		std::lock_guard<std::recursive_mutex> guard(fLock);
		DropResolver(leaf);
		return;
	}
	/* Address and route changes arrive as B_NETWORK_INTERFACE_CHANGED with
	   an "event" string. Consider() makes such changes itself, so they
	   are not a reason to consider the interface again. */
	if (event.HasString("event"))
		return;
	if (opcode == B_NETWORK_INTERFACE_ADDED
		|| opcode == B_NETWORK_INTERFACE_CHANGED
		|| opcode == B_NETWORK_DEVICE_LINK_CHANGED) {
		/* A card plugged in now arrives down. */
		if (opcode == B_NETWORK_INTERFACE_ADDED)
			RaiseWired(leaf);
		Consider(leaf);
	}
}


void
NetServer::EnsureLoopback()
{
	BNetworkRoster::Default().AddInterface("lo");
	BNetworkInterface loopback("lo");
	if (!loopback.Exists())
		return;

	BNetworkAddress v4;
	/* The string resolver uses AI_ADDRCONFIG and fails while nothing
	   in the namespace has an IPv4 address yet. */
	v4.SetTo(inet_addr("127.0.0.1"));
	BNetworkAddress mask4;
	mask4.SetToMask(AF_INET, 8);
	BNetworkInterfaceAddressSettings ipv4;
	ipv4.SetFamily(AF_INET);
	ipv4.SetAutoConfigure(false);
	ipv4.Address() = v4;
	ipv4.Mask() = mask4;
	AddOneAddress(loopback, ipv4);

	BNetworkAddress v6;
	v6.SetTo(in6addr_loopback);
	BNetworkAddress mask6;
	mask6.SetToMask(AF_INET6, 128);
	BNetworkInterfaceAddressSettings ipv6;
	ipv6.SetFamily(AF_INET6);
	ipv6.SetAutoConfigure(false);
	ipv6.Address() = v6;
	ipv6.Mask() = mask6;
	AddOneAddress(loopback, ipv6);
}


void
NetServer::StartDhcp(const char* device)
{
	if (device == NULL || device[0] == '\0')
		return;
	AutoconfigLooper* looper = NULL;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		if (fLoopers.find(device) != fLoopers.end())
			return;
		looper = new AutoconfigLooper(this, device);
		fLoopers[device] = looper;
	}
	looper->LinkUp();
}


void
NetServer::StopDhcp(const char* device)
{
	AutoconfigLooper* looper = NULL;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		std::map<std::string, AutoconfigLooper*>::iterator it
			= fLoopers.find(device);
		if (it == fLoopers.end())
			return;
		looper = it->second;
		fLoopers.erase(it);
	}
	delete looper;
}


void
NetServer::StopAllDhcp()
{
	std::map<std::string, AutoconfigLooper*> loopers;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		loopers.swap(fLoopers);
	}
	for (std::map<std::string, AutoconfigLooper*>::iterator it = loopers.begin();
			it != loopers.end(); ++it) {
		delete it->second;
	}
}


status_t
NetServer::EnableAcceptRa(const char* device)
{
	if (device == NULL || strchr(device, '/') != NULL)
		return B_BAD_VALUE;
	char path[160];
	snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/accept_ra",
		device);
	FILE* file = fopen(path, "w");
	if (file == NULL)
		return B_OK;
	fputs("1\n", file);
	fclose(file);
	return B_OK;
}


status_t
NetServer::DisableAcceptRa(const char* device)
{
	if (device == NULL || strchr(device, '/') != NULL)
		return B_BAD_VALUE;
	char path[160];
	snprintf(path, sizeof(path), "/proc/sys/net/ipv6/conf/%s/accept_ra",
		device);
	FILE* file = fopen(path, "w");
	if (file == NULL)
		return B_OK;
	fputs("0\n", file);
	fclose(file);
	return B_OK;
}


status_t
NetServer::AddLinkLocal(const char* device)
{
	BNetworkInterface interface(device);
	if (!interface.Exists())
		return B_NAME_NOT_FOUND;
	if (interface.FindFirstAddress(AF_INET) >= 0)
		return B_OK;

	BNetworkAddress link;
	uint8 last = 56;
	if (interface.GetHardwareAddress(link) == B_OK
		&& link.LinkLevelAddressLength() >= 6) {
		const uint8* mac = link.LinkLevelAddress();
		last = (uint8)(mac[0] ^ mac[1] ^ mac[2] ^ mac[3] ^ mac[4] ^ mac[5]);
		if (last > 253)
			last = 253;
		else if (last == 0)
			last = 1;
	}

	char text[64];
	snprintf(text, sizeof(text), "169.254.0.%u", last);
	/* inet_addr, not the string resolver: with AI_ADDRCONFIG that fails
	   while the system has no IPv4 address, which is the case here. */
	BNetworkAddress address;
	address.SetTo(inet_addr(text));
	BNetworkAddress mask;
	status_t status = mask.SetToMask(AF_INET, 16);
	if (status != B_OK)
		return status;

	BNetworkInterfaceAddressSettings settings;
	settings.SetFamily(AF_INET);
	settings.SetAutoConfigure(false);
	settings.Address() = address;
	settings.Mask() = mask;
	BNetworkRoster::Default().AddInterface(device);
	return AddOneAddress(interface, settings);
}


status_t
NetServer::ConfigureInterface(BMessage& message, bool& startDhcp,
	std::string& stopDevice)
{
	startDhcp = false;
	const char* raw = NULL;
	if (message.FindString("device", &raw) != B_OK)
		return B_BAD_VALUE;

	char name[IF_NAMESIZE];
	if (Leaf(raw, name, sizeof(name)) == NULL)
		return B_BAD_VALUE;

	bool disabled = false;
	if (message.FindBool("disabled", &disabled) == B_OK && disabled) {
		stopDevice = name;
		return BNetworkRoster::Default().RemoveInterface(name);
	}

	bool autoConfigured = false;
	message.FindBool("auto_configured", &autoConfigured);

	BNetworkInterface interface(name);
	if (!interface.Exists())
		return B_NAME_NOT_FOUND;
	status_t status = BNetworkRoster::Default().AddInterface(name);
	if (status != B_OK)
		return status;

	int32 mtu = 0;
	bool haveMtu = message.FindInt32("mtu", &mtu) == B_OK && mtu > 0;

	BMessage addressMessage;
	bool wantDhcp = false;
	for (int32 index = 0; message.FindMessage("address", index,
			&addressMessage) == B_OK; index++) {
		BNetworkInterfaceAddressSettings address(addressMessage);
		if (address.IsAutoConfigure()) {
			if (address.Family() == AF_INET)
				wantDhcp = true;
			else if (address.Family() == AF_INET6)
				EnableAcceptRa(name);
			continue;
		}

		status = AddOneAddress(interface, address);
		if (status != B_OK)
			return status;

		BNetworkAddress current;
		if (!address.Gateway().IsEmpty()
			&& (interface.GetDefaultGateway(address.Family(), current) != B_OK
				|| current != address.Gateway())) {
			interface.RemoveDefaultRoute(address.Family());
			interface.AddDefaultRoute(address.Gateway());
		}
	}

	if (haveMtu)
		interface.SetMTU((uint32)mtu);

	/* SetMetric stays B_NOT_SUPPORTED. A stored metric is not applied. */
	int32 metric = 0;
	if (message.FindInt32("metric", &metric) == B_OK && metric >= 0)
		interface.SetMetric((uint32)metric);

	if (autoConfigured) {
		/* The DHCP client just handed us the address it was given.
		   Do not start another client, and do not stop this one. The
		   link-local address from a failed try has done its job. */
		RemoveLinkLocal(interface);
		return B_OK;
	}

	if (wantDhcp && interface.HasLink())
		startDhcp = true;
	else
		stopDevice = name;
	return B_OK;
}


/* Stores one interface's settings, the panel's choice, and clears the
   addresses of each family it names. Consider() then applies them.
   Settings without an address entry remove the stored entry: the
   interface goes back to the default, DHCP. */
status_t
NetServer::SetInterface(BMessage& message, std::string& device)
{
	const char* raw = NULL;
	if (message.FindString("device", &raw) != B_OK)
		return B_BAD_VALUE;

	char name[IF_NAMESIZE];
	if (Leaf(raw, name, sizeof(name)) == NULL)
		return B_BAD_VALUE;

	StopDhcp(name);

	std::lock_guard<std::recursive_mutex> guard(fLock);
	if (!message.HasMessage("address"))
		return ForgetInterface(name, device);

	BMessage settings(message);
	settings.what = 0;
	if (!NamesFamily(settings, AF_INET)) {
		/* An interface without settings runs DHCP. Settings that name
		   only IPv6 keep that for IPv4. */
		BMessage dhcp;
		dhcp.AddInt32("family", AF_INET);
		dhcp.AddBool("auto_config", true);
		settings.AddMessage("address", &dhcp);
	}
	status_t status = fSettings.AddInterface(settings);
	if (status != B_OK)
		return status;
	fAutoDevices.erase(name);

	BNetworkInterface interface(name);
	if (interface.Exists()) {
		BMessage addressMessage;
		for (int32 index = 0; settings.FindMessage("address", index,
				&addressMessage) == B_OK; index++) {
			BNetworkInterfaceAddressSettings address(addressMessage);
			RemoveFamily(interface, address.Family());
		}
	}

	device = name;
	return B_OK;
}


/* Removes an interface's stored settings and the addresses of each family
   they named. The caller holds fLock. */
status_t
NetServer::ForgetInterface(const char* name, std::string& device)
{
	BMessage stored;
	fSettings.GetInterface(name, stored);
	status_t status = fSettings.RemoveInterface(name);
	if (status != B_OK && status != B_ENTRY_NOT_FOUND)
		return status;

	BNetworkInterface interface(name);
	if (interface.Exists()) {
		if (NamesFamily(stored, AF_INET))
			RemoveFamily(interface, AF_INET);
		if (NamesFamily(stored, AF_INET6))
			RemoveFamily(interface, AF_INET6);
	}
	device = name;
	return B_OK;
}


/* A phone's internet over Bluetooth is there for when nothing else is. */
static bool
IsPhone(const std::string& device)
{
	return device.compare(0, 4, "bnep") == 0;
}


status_t
NetServer::ConfigureResolver(BMessage& message)
{
	std::string device;
	const char* raw = NULL;
	char leaf[IF_NAMESIZE];
	if (message.FindString("device", &raw) == B_OK
		&& Leaf(raw, leaf, sizeof(leaf)) != NULL)
		device = leaf;

	if (fResolvers.empty())
		AdoptResolver(device);
	size_t i = 0;
	while (i < fResolvers.size() && fResolvers[i].first != device)
		i++;
	if (i < fResolvers.size())
		fResolvers[i].second = message;
	else {
		/* The latest one goes first, as when only the latest counted. A
		   phone goes last. */
		fResolvers.insert(IsPhone(device) ? fResolvers.end()
			: fResolvers.begin(), std::make_pair(device, message));
	}
	return WriteResolver();
}


/* After a restart of this server the file holds the name servers of an
   interface that is still configured. A phone must not replace them. */
void
NetServer::AdoptResolver(const std::string& except)
{
	std::vector<kanso::LinkSnapshot> links;
	if (!IsPhone(except) || kanso::ListLinks(links) != B_OK)
		return;
	for (size_t i = 0; i < links.size(); i++) {
		BNetworkInterface interface(links[i].name);
		BNetworkAddress gateway;
		if (except == links[i].name || !interface.HasLink()
			|| interface.GetDefaultGateway(AF_INET, gateway) != B_OK)
			continue;
		std::string path;
		ResolvPath(path);
		FILE* file = fopen(path.c_str(), "r");
		if (file == NULL)
			return;
		BMessage known;
		char line[256];
		char value[256];
		while (fgets(line, sizeof(line), file) != NULL) {
			if (strncmp(line, "# Dynamic DNS entries", 21) == 0)
				known.MakeEmpty();
			else if (sscanf(line, "nameserver %255s", value) == 1)
				known.AddString("nameserver", value);
			else if (sscanf(line, "domain %255s", value) == 1)
				known.AddString("domain", value);
		}
		fclose(file);
		if (known.HasString("nameserver"))
			fResolvers.push_back(std::make_pair(links[i].name, known));
		return;
	}
}


/* The interface is gone or has no link. Its name servers would only make
   every lookup wait. */
void
NetServer::DropResolver(const char* device)
{
	for (size_t i = 0; i < fResolvers.size(); i++) {
		if (fResolvers[i].first == device) {
			fResolvers.erase(fResolvers.begin() + i);
			WriteResolver();
			return;
		}
	}
}


status_t
NetServer::WriteResolver()
{
	std::string path;
	ResolvPath(path);

	const char* staticOnly = "# Static DNS Only";
	const char* dynamicMark = "# Dynamic DNS entries";
	std::string kept;
	FILE* existing = fopen(path.c_str(), "r");
	if (existing != NULL) {
		char line[256];
		while (fgets(line, sizeof(line), existing) != NULL) {
			if (strncmp(line, staticOnly, strlen(staticOnly)) == 0) {
				fclose(existing);
				return B_OK;
			}
			if (strncmp(line, dynamicMark, strlen(dynamicMark)) == 0)
				break;
			kept += line;
		}
		fclose(existing);
	}

	FILE* file = fopen(path.c_str(), "w");
	if (file == NULL)
		return B_FROM_POSIX_ERROR(errno);
	fputs(kept.c_str(), file);
	fputs("# Dynamic DNS entries\n", file);
	/* Those of one interface: the first, as with the default route. */
	if (!fResolvers.empty()) {
		const BMessage& message = fResolvers[0].second;
		const char* nameserver = NULL;
		for (int32 i = 0; message.FindString("nameserver", i, &nameserver)
				== B_OK; i++) {
			fprintf(file, "nameserver %s\n", nameserver);
		}
		const char* domain = NULL;
		if (message.FindString("domain", &domain) == B_OK)
			fprintf(file, "domain %s\n", domain);
	}
	fclose(file);
	return B_OK;
}


status_t
NetServer::JoinNetwork(BMessage& message)
{
	const char* device = NULL;
	if (message.FindString("device", &device) != B_OK)
		return B_BAD_VALUE;
	const char* name = NULL;
	if (message.FindString("name", &name) != B_OK)
		return B_BAD_VALUE;

	// The password points into saved, which has to outlive the join.
	BMessage saved;
	const char* password = NULL;
	if (message.FindString("password", &password) != B_OK) {
		if (fSettings.GetNetwork(name, saved) == B_OK)
			saved.FindString("password", &password);
	}

	BNetworkDevice wireless(device);
	return wireless.JoinNetwork(name, password);
}


status_t
NetServer::LeaveNetwork(BMessage& message)
{
	const char* device = NULL;
	if (message.FindString("device", &device) != B_OK)
		return B_BAD_VALUE;
	const char* name = NULL;
	message.FindString("name", &name);
	BNetworkDevice wireless(device);
	if (name != NULL)
		return wireless.LeaveNetwork(name);

	uint32 cookie = 0;
	wireless_network network;
	status_t status = wireless.GetNextAssociatedNetwork(cookie, network);
	if (status != B_OK)
		return status;
	return wireless.LeaveNetwork(network.name);
}


status_t
NetServer::AutoJoin(BMessage& message)
{
	const char* device = NULL;
	if (message.FindString("device", &device) != B_OK)
		return B_BAD_VALUE;

	uint32 cookie = 0;
	BMessage network;
	while (fSettings.GetNextNetwork(cookie, network) == B_OK) {
		const char* name = NULL;
		if (network.FindString("name", &name) != B_OK || name[0] == '\0')
			continue;
		BMessage join(kMsgJoinNetwork);
		join.AddString("device", device);
		join.AddString("name", name);
		const char* password = NULL;
		if (network.FindString("password", &password) == B_OK)
			join.AddString("password", password);
		return JoinNetwork(join);
	}
	return B_ENTRY_NOT_FOUND;
}


bool
NetServer::SessionAllowsNetwork() const
{
	/* No /etc/kanso/ssh-mode means the development image. Boot leaves
	   the network up so the test loop can reach this PC, and sign-out
	   must not take it down. A release image has the file. */
	struct stat mode;
	if (stat("/etc/kanso/ssh-mode", &mode) != 0)
		return true;
	return ReadActiveUid() != 0 || OnceArmed();
}


void
NetServer::ClearResolvers()
{
	std::lock_guard<std::recursive_mutex> guard(fLock);
	if (fResolvers.empty())
		return;
	fResolvers.clear();
	WriteResolver();
}


void
NetServer::Quiesce(const char* name)
{
	if (name == NULL || name[0] == '\0' || strcmp(name, "lo") == 0)
		return;
	StopDhcp(name);
	StopWirelessSupplicant(name);
	DisableAcceptRa(name);
	BNetworkInterface interface(name);
	if (interface.Exists()) {
		RemoveFamily(interface, AF_INET);
		RemoveFamily(interface, AF_INET6);
	}
	BNetworkRoster::Default().RemoveInterface(name);
	std::lock_guard<std::recursive_mutex> guard(fLock);
	DropResolver(name);
}


void
NetServer::QuiesceAll()
{
	std::vector<kanso::LinkSnapshot> links;
	if (kanso::ListLinks(links) != B_OK)
		return;
	for (size_t i = 0; i < links.size(); i++) {
		if (strcmp(links[i].name, "lo") == 0)
			continue;
		Quiesce(links[i].name);
	}
}


/* The stored settings of one link. The caller holds fLock. */
status_t
NetServer::FindInterfaceSettings(const char* name, BMessage& settings)
{
	if (fSettings.GetInterface(name, settings) == B_OK)
		return B_OK;
	/* A Kanso path "/dev/net/<leaf>" is stored under that string. The
	   link name is the leaf. */
	uint32 cookie = 0;
	BMessage candidate;
	while (fSettings.GetNextInterface(cookie, candidate) == B_OK) {
		const char* device = NULL;
		if (candidate.FindString("device", &device) != B_OK)
			continue;
		char leaf[IF_NAMESIZE];
		if (Leaf(device, leaf, sizeof(leaf)) != NULL
			&& strcmp(leaf, name) == 0) {
			settings = candidate;
			return B_OK;
		}
	}
	return B_NAME_NOT_FOUND;
}


/* Sets a wired card up. Boot leaves every card down and Quiesce() takes
   them down again, and a card that is down never reports a link, so
   Consider() alone would wait for one forever. Only real hardware: a
   bridge, a tunnel or a jail's veth has no device entry. A card the user
   disabled stays down. wpa_supplicant sets a wireless card up itself. */
void
NetServer::RaiseWired(const char* name)
{
	if (name == NULL || name[0] == '\0' || strchr(name, '/') != NULL
		|| strcmp(name, "lo") == 0) {
		return;
	}
	char path[96];
	snprintf(path, sizeof(path), "/sys/class/net/%s/device", name);
	if (access(path, F_OK) != 0 || kanso::SysfsWireless(name))
		return;

	std::lock_guard<std::recursive_mutex> guard(fLock);
	if (!SessionAllowsNetwork())
		return;
	BMessage settings;
	bool disabled = false;
	if (FindInterfaceSettings(name, settings) == B_OK
		&& settings.FindBool("disabled", &disabled) == B_OK && disabled) {
		return;
	}
	status_t status = BNetworkRoster::Default().AddInterface(name);
	if (status != B_OK) {
		fprintf(stderr, "net_server: %s did not come up: %s\n", name,
			strerror(status));
	}
}


void
NetServer::RaiseLinks()
{
	std::vector<kanso::LinkSnapshot> links;
	if (kanso::ListLinks(links) != B_OK)
		return;
	for (size_t i = 0; i < links.size(); i++) {
		if (strcmp(links[i].name, "lo") != 0)
			EnableAcceptRa(links[i].name);
		RaiseWired(links[i].name);
		Consider(links[i].name);
	}
}


void
NetServer::FollowSession()
{
	uid_t uid = ReadActiveUid();
	bool want = SessionAllowsNetwork();
	/* A real account replacing another real account drops the first
	   account's links and leases, then brings the network up for the
	   new one. Signing out, and the development image's first sign-in
	   from nobody, do not bounce a network that stays allowed. */
	bool switching = fPresenceKnown && want && fSessionUid != 0 && uid != 0
		&& uid != fSessionUid;
	if (switching) {
		fSessionUid = uid;
		fPresenceKnown = true;
		fSessionUp = true;
		ClearResolvers();
		QuiesceAll();
		RaiseLinks();
		return;
	}
	if (!fPresenceKnown || want != fSessionUp) {
		fPresenceKnown = true;
		fSessionUp = want;
		fSessionUid = uid;
		if (want) {
			RaiseLinks();
			return;
		}
		ClearResolvers();
	} else {
		fSessionUid = uid;
	}
	if (!fSessionUp)
		QuiesceAll();
}


void
NetServer::Consider(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return;
	if (strcmp(name, "lo") == 0) {
		std::lock_guard<std::recursive_mutex> guard(fLock);
		EnsureLoopback();
		return;
	}
	if (!SessionAllowsNetwork()) {
		Quiesce(name);
		return;
	}

	bool start = false;
	std::string stop;
	bool present = false;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		BMessage settings;
		status_t found = FindInterfaceSettings(name, settings);

		BNetworkInterface interface(name);
		if (!interface.Exists())
			present = false;
		else {
			present = true;
			if (!interface.HasLink())
				DropResolver(name);
			if (found == B_OK) {
				bool ignoredStart = false;
				ConfigureInterface(settings, ignoredStart, stop);
				bool wantDhcp = false;
				BMessage addressMessage;
				for (int32 index = 0; settings.FindMessage("address", index,
						&addressMessage) == B_OK; index++) {
					BNetworkInterfaceAddressSettings address(addressMessage);
					if (address.IsAutoConfigure()
						&& address.Family() == AF_INET) {
						wantDhcp = true;
					}
				}
				bool disabled = false;
				settings.FindBool("disabled", &disabled);
				if (!disabled && wantDhcp && interface.HasLink())
					start = true;
				else
					stop = name;
				if (start)
					stop.clear();
			} else if (!interface.HasLink()) {
				/* The kernel drops the routes with the link. A DHCP
				   client this server started stops now and starts again
				   when the link is back, to restore the lease and the
				   gateway. */
				if (fAutoDevices.count(name) != 0)
					stop = name;
			} else if (interface.FindFirstAddress(AF_INET) < 0
				|| fAutoDevices.count(name) != 0) {
				/* No settings: DHCP for an interface without an IPv4
				   address, and again for one this server configured. An
				   address set by hand is left alone. */
				start = true;
				fAutoDevices.insert(name);
			}
		}
	}

	if (!present) {
		StopWirelessSupplicant(name);
		return;
	}
	/* A wireless interface gets a supplicant before it has a link.
	   DHCP still waits for HasLink(), which association sets. */
	EnsureWirelessSupplicant(name);

	if (!stop.empty())
		StopDhcp(stop.c_str());
	if (start)
		StartDhcp(name);
}


status_t
NetServer::Handle(BMessage& message, BMessage* reply)
{
	BMessage localReply(B_REPLY);
	if (reply == NULL)
		reply = &localReply;
	if (reply->what == 0)
		reply->what = B_REPLY;
	if (!SessionAllowsNetwork()) {
		reply->AddInt32("status", B_NOT_ALLOWED);
		return B_NOT_ALLOWED;
	}

	status_t status = B_OK;
	bool start = false;
	std::string stop;
	std::string changed;

	switch (message.what) {
		case kMsgConfigureInterface:
		{
			std::lock_guard<std::recursive_mutex> guard(fLock);
			status = ConfigureInterface(message, start, stop);
			break;
		}

		case kMsgSetInterfaceSettings:
			status = SetInterface(message, changed);
			break;

		case kMsgAutoConfigureFailed:
		{
			const char* device = NULL;
			if (message.FindString("device", &device) != B_OK)
				status = B_BAD_VALUE;
			else {
				std::lock_guard<std::recursive_mutex> guard(fLock);
				status = AddLinkLocal(device);
			}
			break;
		}

		case kMsgConfigureResolver:
		{
			std::lock_guard<std::recursive_mutex> guard(fLock);
			status = ConfigureResolver(message);
			break;
		}

		case kMsgJoinNetwork:
		{
			std::lock_guard<std::recursive_mutex> guard(fLock);
			status = JoinNetwork(message);
			break;
		}

		case kMsgLeaveNetwork:
		{
			std::lock_guard<std::recursive_mutex> guard(fLock);
			status = LeaveNetwork(message);
			break;
		}

		case kMsgAutoJoinNetwork:
		{
			std::lock_guard<std::recursive_mutex> guard(fLock);
			status = AutoJoin(message);
			break;
		}

		case kMsgCountPersistentNetworks:
			reply->AddInt32("count", fSettings.CountNetworks());
			return B_OK;

		case kMsgGetPersistentNetwork:
		{
			uint32 index = 0;
			status = message.FindInt32("index", (int32*)&index);
			BMessage network;
			if (status == B_OK) {
				std::lock_guard<std::recursive_mutex> guard(fLock);
				status = fSettings.GetNextNetwork(index, network);
			}
			if (status == B_OK)
				reply->AddMessage("network", &network);
			break;
		}

		case kMsgAddPersistentNetwork:
		{
			std::lock_guard<std::recursive_mutex> guard(fLock);
			status = fSettings.AddNetwork(message);
			break;
		}

		case kMsgRemovePersistentNetwork:
		{
			const char* name = NULL;
			status = message.FindString("name", &name);
			if (status == B_OK) {
				std::lock_guard<std::recursive_mutex> guard(fLock);
				status = fSettings.RemoveNetwork(name);
			}
			break;
		}

		case kMsgIsServiceRunning:
			/* PPP and the inetd services are deleted, not stubbed. */
			status = B_NOT_SUPPORTED;
			break;

		default:
			status = B_BAD_VALUE;
			break;
	}

	reply->AddInt32("status", status);
	if (!stop.empty())
		StopDhcp(stop.c_str());
	if (start) {
		const char* device = NULL;
		if (message.FindString("device", &device) == B_OK) {
			char leaf[IF_NAMESIZE];
			if (Leaf(device, leaf, sizeof(leaf)) != NULL)
				StartDhcp(leaf);
		}
	}
	if (!changed.empty()) {
		/* Settings that no longer disable the card bring it back. */
		RaiseWired(changed.c_str());
		Consider(changed.c_str());
	}
	return status;
}
