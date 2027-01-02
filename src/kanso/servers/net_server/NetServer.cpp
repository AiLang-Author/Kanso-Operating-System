#include "InterfaceNode.h"
#include "KansoNetServer.h"

#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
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
#include "NetworkStore.h"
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
	const char* path = getenv("KANSO_ACTIVE_UID_FILE");
	FILE* file = fopen(path != NULL && path[0] != '\0' ? path
		: "/run/kanso/active-uid", "r");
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


/* Gone after a reboot, as the addresses are. */
static const char*
AutoDevicesPath()
{
	const char* path = getenv("KANSO_NET_AUTO_FILE");
	return path != NULL && path[0] != '\0' ? path : "/run/kanso/net-auto";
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
PeerAllowed(int client, uid_t* from)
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
	*from = cred.uid;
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
	fSessionUid(0),
	fRulesUid(0),
	fRulesRetry(0),
	fRulesDelay(2),
	fImported(false),
	fInterfacesRead(false),
	fJoinBusy(false),
	fJoinCancel(false)
{
	ReadAutoDevices();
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


/* After a restart of this server an address that it got from a DHCP server
   looks like one set by hand. Without this list it would not be renewed,
   and its name servers would be lost. */
void
NetServer::ReadAutoDevices()
{
	FILE* file = fopen(AutoDevicesPath(), "r");
	if (file == NULL)
		return;
	char line[64];
	while (fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, "\n")] = '\0';
		if (line[0] != '\0' && strlen(line) < IF_NAMESIZE
			&& strchr(line, '/') == NULL)
			fAutoDevices.insert(line);
	}
	fclose(file);
}


void
NetServer::SetAutoDevice(const char* name, bool automatic)
{
	bool changed = automatic ? fAutoDevices.insert(name).second
		: fAutoDevices.erase(name) != 0;
	if (!changed)
		return;
	FILE* file = fopen(AutoDevicesPath(), "w");
	if (file != NULL) {
		for (const std::string& device : fAutoDevices)
			fprintf(file, "%s\n", device.c_str());
	}
	if (file == NULL || fclose(file) != 0) {
		fprintf(stderr, "net_server: %s was not written: %s\n",
			AutoDevicesPath(), strerror(errno));
	}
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
	CancelJoin();
}


static void
SendReply(int client, const BMessage& reply)
{
	ssize_t size = reply.FlattenedSize();
	std::vector<char> outgoing(size > 0 ? (size_t)size : 0);
	if (size > 0 && reply.Flatten(&outgoing[0], size) == B_OK)
		send(client, &outgoing[0], outgoing.size(), MSG_NOSIGNAL);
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
		uid_t from = 0;
		BMessage message;
		if (got > 0 && !PeerAllowed(client, &from)) {
			BMessage refused(B_REPLY);
			refused.AddInt32("status", B_NOT_ALLOWED);
			SendReply(client, refused);
		} else if (got > 0
			&& message.Unflatten(&incoming[0], (size_t)got) == B_OK) {
			if (message.what == kMsgJoinNetwork) {
				StartJoin(client, message, from);
				continue;
			}
			Answer(client, message, from);
		}
		close(client);
	}
}


void
NetServer::Answer(int client, BMessage& message, uid_t from)
{
	BMessage reply(B_REPLY);
	Handle(message, &reply, from);
	SendReply(client, reply);
}


/* Takes over the connection. */
void
NetServer::StartJoin(int client, const BMessage& message, uid_t from)
{
	std::lock_guard<std::mutex> guard(fJoinLock);
	if (fJoinBusy.load() || fStopAccept) {
		BMessage busy(B_REPLY);
		busy.AddInt32("status", B_BUSY);
		SendReply(client, busy);
		close(client);
		return;
	}
	if (fJoinThread.joinable())
		fJoinThread.join();
	fJoinCancel.store(false);
	fJoinBusy.store(true);
	fJoinThread = std::thread([this, client, message, from]() {
		BMessage join(message);
		Answer(client, join, from);
		close(client);
		fJoinBusy.store(false);
	});
}


/* Ends a join that is waiting, within half a second. Call it without fLock:
   the join takes that lock. */
void
NetServer::CancelJoin()
{
	std::lock_guard<std::mutex> guard(fJoinLock);
	fJoinCancel.store(true);
	if (fJoinThread.joinable())
		fJoinThread.join();
	fJoinCancel.store(false);
}


status_t
NetServer::Run()
{
	if (!ConfigureAllowed())
		return B_NOT_ALLOWED;

	/* Before the first look at the links: a restart of this server must not
	   take down what the rules allow. */
	if (SessionAllowsNetwork())
		ReadRules(ReadActiveUid());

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
	if (event.HasString("event")) {
		fFence.Ask();
		return;
	}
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

	BMessage settings(message);
	settings.what = 0;
	{
		/* They have a message of their own. */
		std::lock_guard<std::recursive_mutex> guard(fLock);
		BMessage stored;
		fSettings.GetInterface(name, stored);
		kanso::SetDns(settings, kanso::DnsOf(stored));
	}
	if (!message.HasMessage("address")) {
		if (!kanso::SaveInterfaceNode(name, ""))
			return B_IO_ERROR;
		StopDhcp(name);
		std::lock_guard<std::recursive_mutex> guard(fLock);
		return ForgetInterface(name, device);
	}
	if (!NamesFamily(settings, AF_INET)) {
		/* An interface without settings runs DHCP. Settings that name
		   only IPv6 keep that for IPv4. */
		BMessage dhcp;
		dhcp.AddInt32("family", AF_INET);
		dhcp.AddBool("auto_config", true);
		settings.AddMessage("address", &dhcp);
	}
	/* What could not be saved is not applied: it would be gone after the next
	   start. */
	settings.SetString("device", name);
	if (!kanso::SaveInterfaceNode(name, kanso::InterfaceNode(settings)))
		return B_IO_ERROR;
	StopDhcp(name);

	std::lock_guard<std::recursive_mutex> guard(fLock);
	status_t status = fSettings.AddInterface(settings);
	if (status != B_OK)
		return status;
	SetAutoDevice(name, false);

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


/* The name servers of one interface, for every network it is on. */
status_t
NetServer::SetNameServers(BMessage& message)
{
	const char* raw = NULL;
	char name[IF_NAMESIZE];
	if (message.FindString("device", &raw) != B_OK
		|| Leaf(raw, name, sizeof(name)) == NULL)
		return B_BAD_VALUE;

	kanso::FixedDns dns;
	const char* text = NULL;
	for (int32 i = 0; message.FindString("nameserver", i, &text) == B_OK; i++) {
		if (i == 3 || !kanso::ValidNameServer(text))
			return B_BAD_VALUE;
		dns.servers.push_back(text);
	}
	if (message.FindString("domain", &text) == B_OK)
		dns.domain = text;
	if (!kanso::ValidDomain(dns.domain)
		|| (dns.servers.empty() && !dns.domain.empty()))
		return B_BAD_VALUE;

	BMessage settings;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		fSettings.GetInterface(name, settings);
	}
	settings.SetString("device", name);
	if (!settings.HasMessage("address")) {
		BMessage dhcp;
		dhcp.AddInt32("family", AF_INET);
		dhcp.AddBool("auto_config", true);
		settings.AddMessage("address", &dhcp);
	}
	kanso::SetDns(settings, dns);
	if (!kanso::SaveInterfaceNode(name, kanso::InterfaceNode(settings)))
		return B_IO_ERROR;

	std::lock_guard<std::recursive_mutex> guard(fLock);
	status_t status = fSettings.AddInterface(settings);
	if (status != B_OK)
		return status;
	if (BNetworkInterface(name).HasLink())
		EnsureResolver(name);
	return WriteResolver();
}


void
NetServer::ReadTime()
{
	kanso::TimeChoice choice;
	if (kanso::ReadTimeChoice(&choice))
		fTime.Set(choice);
}


status_t
NetServer::SetTime(BMessage& message)
{
	if (!fTime.Get().known)
		ReadTime();
	kanso::NetworkTime::State state = fTime.Get();
	/* Without the saved choice, saving would lose the part not named here. */
	if (!state.known)
		return B_IO_ERROR;
	/* FindBool() would store "off" when it is not named. */
	state.choice.sync = message.GetBool("sync", state.choice.sync);
	if (message.HasString("server")) {
		state.choice.servers.clear();
		const char* server = NULL;
		for (int32 i = 0; message.FindString("server", i, &server) == B_OK;
				i++) {
			/* A single empty name: back to the ones that come with Kanso. */
			if (i == 0 && server[0] == '\0' && !message.HasString("server", 1))
				break;
			if (i == 10 || !kanso::ValidTimeServer(server))
				return B_BAD_VALUE;
			state.choice.servers.push_back(server);
		}
	}
	if (!kanso::SaveTimeChoice(state.choice))
		return B_IO_ERROR;
	fTime.Set(state.choice);
	return B_OK;
}


/* An interface that is up with name servers set by hand needs none from a
   DHCP server to be asked. */
void
NetServer::EnsureResolver(const char* device)
{
	for (size_t i = 0; i < fResolvers.size(); i++) {
		if (fResolvers[i].first == device)
			return;
	}
	BMessage stored;
	if (fSettings.GetInterface(device, stored) != B_OK
		|| kanso::DnsOf(stored).servers.empty())
		return;
	BMessage none(kMsgConfigureResolver);
	none.AddString("device", device);
	ConfigureResolver(none);
}


/* The database has the truth about fixed addresses and name servers. The
   settings file is what programs read, and what is there from before. */
void
NetServer::ReadInterfaces()
{
	std::map<std::string, std::string> nodes;
	if (!kanso::ReadInterfaceNodes(&nodes))
		return;
	std::map<std::string, std::string> import;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		uint32 cookie = 0;
		BMessage settings;
		while (fSettings.GetNextInterface(cookie, settings) == B_OK) {
			const char* name = NULL;
			if (settings.FindString("device", &name) == B_OK
				&& nodes.count(name) == 0)
				import[name] = kanso::InterfaceNode(settings);
		}
		for (const auto& node : nodes) {
			BMessage saved;
			BMessage inFile;
			if (!kanso::ReadInterfaceNode(node.second, node.first.c_str(),
					&saved)) {
				fprintf(stderr, "net_server: the saved settings of %s cannot "
					"be read\n", node.first.c_str());
				continue;
			}
			if (fSettings.GetInterface(node.first.c_str(), inFile) != B_OK
				|| kanso::InterfaceNode(inFile) != node.second)
				fSettings.AddInterface(saved);
		}
		WriteResolver();
	}
	bool all = true;
	for (const auto& one : import)
		all = kanso::SaveInterfaceNode(one.first.c_str(), one.second) && all;
	fInterfacesRead = all;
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

	std::string text = kept + "# Dynamic DNS entries\n";
	/* Those of one interface: the first that has any, as with the default
	   route. What was set by hand counts, whatever the DHCP server says. */
	for (size_t k = 0; k < fResolvers.size(); k++) {
		BMessage stored;
		fSettings.GetInterface(fResolvers[k].first.c_str(), stored);
		kanso::FixedDns dns = kanso::DnsOf(stored);
		const BMessage& offered = fResolvers[k].second;
		const char* value = NULL;
		if (dns.servers.empty()) {
			for (int32 n = 0; offered.FindString("nameserver", n, &value)
					== B_OK; n++)
				dns.servers.push_back(value);
		}
		if (dns.servers.empty())
			continue;
		if (dns.domain.empty() && offered.FindString("domain", &value) == B_OK)
			dns.domain = value;
		for (const std::string& server : dns.servers)
			text += "nameserver " + server + "\n";
		if (!dns.domain.empty())
			text += "domain " + dns.domain + "\n";
		break;
	}

	std::string before;
	FILE* file = fopen(path.c_str(), "r");
	if (file != NULL) {
		char buffer[1024];
		size_t got;
		while ((got = fread(buffer, 1, sizeof(buffer), file)) > 0)
			before.append(buffer, got);
		fclose(file);
	}
	if (text.find("\nnameserver ") != std::string::npos)
		fTime.Connected();
	if (before == text)
		return B_OK;
	/* In place: a running jail has this very file, and a new one of the same
	   name would not reach it. */
	file = fopen(path.c_str(), "w");
	if (file == NULL)
		return B_FROM_POSIX_ERROR(errno);
	fputs(text.c_str(), file);
	bool wrote = ferror(file) == 0;
	wrote = fclose(file) == 0 && wrote;
	fFence.Ask();
	return wrote ? B_OK : B_IO_ERROR;
}


/* The name of a Wi-Fi interface in a message, safe to use in a path. */
static status_t
WirelessDevice(const BMessage& message, std::string& device)
{
	const char* name = NULL;
	if (message.FindString("device", &name) != B_OK)
		return B_BAD_VALUE;
	char leaf[IF_NAMESIZE];
	if (Leaf(name, leaf, sizeof(leaf)) == NULL || strcmp(leaf, ".") == 0
		|| strcmp(leaf, "..") == 0) {
		return B_BAD_VALUE;
	}
	if (!kanso::IsWirelessName(leaf))
		return B_NOT_SUPPORTED;
	device = leaf;
	return B_OK;
}


static const kanso::WifiNetwork*
FindNetwork(const std::vector<kanso::WifiNetwork>& networks,
	const std::string& ssid)
{
	for (size_t i = 0; i < networks.size(); i++) {
		if (networks[i].ssid == ssid)
			return &networks[i];
	}
	return NULL;
}


/* What the last scan says about a network: is it in reach, and does it want a
   password? */
static bool
InReach(const std::string& device, const std::string& ssid, bool* secure)
{
	std::string text;
	if (WirelessScanResults(device.c_str(), text) != B_OK)
		return false;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		std::string line = text.substr(at, end - at);
		at = end + 1;
		/* station, frequency, level, flags, name */
		size_t tab = 0;
		size_t flags = 0;
		for (int i = 0; i < 4 && tab != std::string::npos; i++) {
			flags = tab;
			tab = line.find('\t', tab + (i > 0 ? 1 : 0));
		}
		if (tab == std::string::npos
			|| kanso::WpaUnescape(line.substr(tab + 1)) != ssid) {
			continue;
		}
		std::string kind = line.substr(flags, tab - flags);
		*secure = kind.find("WPA") != std::string::npos
			|| kind.find("WEP") != std::string::npos
			|| kind.find("RSN") != std::string::npos
			|| kind.find("SAE") != std::string::npos;
		return true;
	}
	return false;
}


/* A copy of the rules, when the sender may act on them: the account they were
   read for, or root. */
bool
NetServer::RulesFor(uid_t from, kanso::NetworkRules* rules)
{
	std::lock_guard<std::recursive_mutex> guard(fLock);
	*rules = fRules;
	return fRules.known && !fRules.account.empty()
		&& (from == 0 || from == fRulesUid);
}


/* Runs without fLock: it waits for the radio and for the database. */
status_t
NetServer::JoinNetwork(BMessage& message, uid_t from, BMessage& reply)
{
	std::string device;
	status_t status = WirelessDevice(message, device);
	if (status != B_OK)
		return status;
	const char* name = NULL;
	const char* password = NULL;
	if (message.FindString("name", &name) != B_OK)
		return B_BAD_VALUE;
	if (message.FindString("password", &password) != B_OK)
		password = "";

	kanso::NetworkRules rules;
	if (!RulesFor(from, &rules))
		return B_NOT_ALLOWED;
	kanso::WifiNetwork network;
	network.owner = rules.account;
	network.ssid = name;
	network.password = password;
	if (!kanso::ValidSsid(network.ssid))
		return B_BAD_VALUE;
	if (!kanso::ValidPassword(network.password))
		return B_PERMISSION_DENIED;

	std::vector<kanso::WifiNetwork> allowed = rules.Allowed();
	const kanso::WifiNetwork* known = FindNetwork(allowed, network.ssid);
	bool isNew = true;
	if (known != NULL && (password[0] == '\0'
			|| network.password == known->password || !rules.MayJoinNew())) {
		/* An approved network is its name and its password. With the lock on
		   a typed password counts for nothing. */
		network = *known;
		isNew = false;
	} else if (!rules.MayJoinNew())
		return B_NOT_ALLOWED;
	else {
		bool secure = false;
		network.hidden = !InReach(device, network.ssid, &secure);
		if (secure && network.password.empty())
			return B_PERMISSION_DENIED;
		network.shared = rules.Admin() && rules.shareNew;
		if (known != NULL && known->owner == rules.account) {
			network.shared = known->shared;
			network.hidden = known->hidden;
		}
	}

	status = kanso::WpaJoin(device.c_str(), network.ssid, network.password,
		network.hidden, &fJoinCancel);
	if (status != B_OK) {
		/* The try took the PC off the network it was on. Not after a cancel:
		   the next account is coming. */
		if (!fJoinCancel.load())
			ReloadWirelessConfig(device.c_str());
		return status;
	}
	/* Another account's network stays as it is. An own one remembers that it
	   was chosen: it is the first one to try from now on. */
	if (network.owner != rules.account)
		return B_OK;
	network.chosen = time(NULL);

	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		if (fJoinCancel.load() || fRules.account != network.owner)
			return B_CANCELED;
	}
	bool saved = kanso::SaveNetwork(network);
	if (isNew)
		reply.AddBool("saved", saved);
	if (!saved)
		return B_OK;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		if (fRules.account != network.owner)
			return B_OK;
		for (size_t i = 0; i < fRules.saved.size(); i++) {
			if (fRules.saved[i].owner == network.owner
				&& fRules.saved[i].ssid == network.ssid)
				fRules.saved.erase(fRules.saved.begin() + i--);
		}
		fRules.saved.push_back(network);
	}
	ApplyRules(false);
	return B_OK;
}


/* Off this network until somebody connects again or signs in. It stays
   saved. */
status_t
NetServer::LeaveNetwork(BMessage& message)
{
	std::string device;
	status_t status = WirelessDevice(message, device);
	if (status != B_OK)
		return status;
	const char* name = NULL;
	if (message.FindString("name", &name) == B_OK) {
		std::string text;
		status = kanso::WpaCommand(device.c_str(), "STATUS", text);
		if (status != B_OK)
			return status;
		size_t at = text.find("\nssid=");
		if (at == std::string::npos || kanso::WpaUnescape(text.substr(at + 6,
				text.find('\n', at + 6) - at - 6)) != name) {
			return B_ENTRY_NOT_FOUND;
		}
	}
	return kanso::WpaDisconnect(device.c_str());
}


/* Saves a network without joining it. */
status_t
NetServer::SavePassword(BMessage& message, uid_t from)
{
	const char* name = NULL;
	const char* password = NULL;
	if (message.FindString("name", &name) != B_OK)
		return B_BAD_VALUE;
	if (message.FindString("password", &password) != B_OK)
		password = "";
	kanso::NetworkRules rules;
	if (!RulesFor(from, &rules) || !rules.MayJoinNew())
		return B_NOT_ALLOWED;
	kanso::WifiNetwork network;
	network.owner = rules.account;
	network.ssid = name;
	network.password = password;
	network.shared = rules.Admin() && rules.shareNew;
	uint32 flags = 0;
	message.FindUInt32("flags", &flags);
	if (!kanso::ValidSsid(network.ssid)
		|| !kanso::ValidPassword(network.password)
		|| (network.password.empty() && (flags & B_NETWORK_IS_ENCRYPTED) != 0))
		return B_BAD_VALUE;
	if (!kanso::SaveNetwork(network))
		return B_IO_ERROR;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		if (fRules.account != network.owner)
			return B_OK;
		for (size_t i = 0; i < fRules.saved.size(); i++) {
			if (fRules.saved[i].owner == network.owner
				&& fRules.saved[i].ssid == network.ssid)
				fRules.saved.erase(fRules.saved.begin() + i--);
		}
		fRules.saved.push_back(network);
	}
	ApplyRules(true);
	return B_OK;
}


/* Deletes a network of the account itself. One that the administrator shares
   is the administrator's to forget. */
status_t
NetServer::Forget(BMessage& message, uid_t from)
{
	const char* name = NULL;
	if (message.FindString("name", &name) != B_OK)
		return B_BAD_VALUE;
	kanso::NetworkRules rules;
	if (!RulesFor(from, &rules))
		return B_NOT_ALLOWED;
	kanso::WifiNetwork network;
	bool found = false;
	for (size_t i = 0; i < rules.saved.size(); i++) {
		if (rules.saved[i].owner == rules.account
			&& rules.saved[i].ssid == name) {
			network = rules.saved[i];
			found = true;
		}
	}
	if (!found) {
		return FindNetwork(rules.Allowed(), name) != NULL ? B_NOT_ALLOWED
			: B_ENTRY_NOT_FOUND;
	}
	if (!kanso::ForgetNetwork(network))
		return B_IO_ERROR;
	bool again = false;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		for (size_t i = 0; i < fRules.saved.size(); i++) {
			if (fRules.saved[i].owner == network.owner
				&& fRules.saved[i].ssid == network.ssid)
				fRules.saved.erase(fRules.saved.begin() + i--);
		}
		again = FindNetwork(fRules.Allowed(), network.ssid) != NULL;
	}
	ForgetWirelessNetwork(network.ssid);
	/* The administrator may share one of the same name. */
	ApplyRules(again);
	return B_OK;
}


status_t
NetServer::QueryWireless(BMessage& message, BMessage& reply)
{
	std::string device;
	status_t status = WirelessDevice(message, device);
	if (status != B_OK)
		return status;
	const char* command = NULL;
	if (message.FindString("command", &command) != B_OK
		|| (strcmp(command, "SCAN") != 0 && strcmp(command, "SCAN_RESULTS") != 0
			&& strcmp(command, "STATUS") != 0)) {
		return B_BAD_VALUE;
	}
	std::string text;
	if (strcmp(command, "SCAN_RESULTS") == 0)
		status = WirelessScanResults(device.c_str(), text);
	else
		status = kanso::WpaCommand(device.c_str(), command, text);
	reply.AddString("reply", text.c_str());
	return status;
}


/* An adapter's address, or an empty string for what is not a way online: a
   bridge, a tunnel, a jail's veth, and Wi-Fi, which has its own rules. */
static std::string
AdapterAddress(const char* name, bool* plugged)
{
	*plugged = false;
	std::string path = std::string("/sys/class/net/") + name;
	if (strchr(name, '/') != NULL || kanso::SysfsWireless(name))
		return "";
	char target[PATH_MAX];
	bool real = realpath((path + "/device").c_str(), target) != NULL;
	if (!real && !IsPhone(name))
		return "";
	*plugged = !real || strstr(target, "/usb") != NULL;
	FILE* file = fopen((path + "/address").c_str(), "r");
	char address[64] = "";
	if (file != NULL) {
		if (fgets(address, sizeof(address), file) == NULL)
			address[0] = '\0';
		fclose(file);
	}
	address[strcspn(address, "\n")] = '\0';
	/* One without an address cannot be approved. */
	return address[0] == '\0' ? "none" : address;
}


/* The lock covers every way online, not only Wi-Fi. */
bool
NetServer::AdapterWaits(const char* name)
{
	bool plugged = false;
	std::string address = AdapterAddress(name, &plugged);
	std::lock_guard<std::recursive_mutex> guard(fLock);
	return !address.empty() && fRules.AdapterWaits(address);
}


status_t
NetServer::SetPolicy(BMessage& message, uid_t from)
{
	kanso::NetworkRules rules;
	if (!RulesFor(from, &rules) || (from != 0 && !rules.Admin()))
		return B_NOT_ALLOWED;

	const char* name = NULL;
	bool on = false;
	if (message.FindString("network", &name) == B_OK) {
		if (message.FindBool("shared", &on) != B_OK)
			return B_BAD_VALUE;
		for (size_t i = 0; i < rules.saved.size(); i++) {
			kanso::WifiNetwork& network = rules.saved[i];
			if (network.owner != rules.account || network.ssid != name)
				continue;
			network.shared = on;
			if (!kanso::SaveNetwork(network))
				return B_IO_ERROR;
			std::lock_guard<std::recursive_mutex> guard(fLock);
			for (size_t k = 0; k < fRules.saved.size(); k++) {
				if (fRules.saved[k].owner == network.owner
					&& fRules.saved[k].ssid == network.ssid)
					fRules.saved[k].shared = on;
			}
			return B_OK;
		}
		return B_ENTRY_NOT_FOUND;
	}

	if (message.FindBool("share_new", &on) == B_OK) {
		if (!kanso::SaveShareNew(on))
			return B_IO_ERROR;
		std::lock_guard<std::recursive_mutex> guard(fLock);
		fRules.shareNew = on;
		return B_OK;
	}

	bool approve = false;
	message.FindBool("approve", &approve);
	kanso::NetworkLock lock = rules.lock;
	bool locking = message.FindBool("locked", &on) == B_OK;
	if (!locking && !approve)
		return B_BAD_VALUE;
	if (locking)
		lock.on = on;
	std::vector<kanso::LinkSnapshot> links;
	kanso::ListLinks(links);
	for (size_t i = 0; i < links.size(); i++) {
		/* The PC's own ports are approved with the lock. What is plugged in
		   needs a word of its own. */
		bool plugged = false;
		std::string address = AdapterAddress(links[i].name, &plugged);
		if (address.empty() || address == "none" || !(approve
				|| (locking && on && !plugged)))
			continue;
		bool have = false;
		for (size_t k = 0; k < lock.adapters.size(); k++)
			have = have || lock.adapters[k] == address;
		if (!have)
			lock.adapters.push_back(address);
	}
	if (!kanso::SaveLock(lock))
		return B_IO_ERROR;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		fRules.lock = lock;
	}
	ApplyRules(true);
	RaiseLinks();
	return B_OK;
}


void
NetServer::AddPolicy(BMessage& reply)
{
	std::vector<kanso::LinkSnapshot> links;
	kanso::ListLinks(links);
	std::lock_guard<std::recursive_mutex> guard(fLock);
	reply.AddBool("known", fRules.known);
	reply.AddBool("admin", fRules.Admin());
	reply.AddBool("locked", !fRules.known || fRules.lock.on);
	reply.AddBool("share_new", fRules.shareNew);
	reply.AddBool("may_join", fRules.MayJoinNew());
	for (size_t i = 0; i < links.size(); i++) {
		bool plugged = false;
		std::string address = AdapterAddress(links[i].name, &plugged);
		if (address.empty() || !fRules.lock.on)
			continue;
		bool have = false;
		for (size_t k = 0; k < fRules.lock.adapters.size(); k++)
			have = have || fRules.lock.adapters[k] == address;
		if (!have)
			reply.AddString("waiting", links[i].name);
	}
}


/* Nobody's rules: what nothing may be done with. */
void
NetServer::ResetRules()
{
	std::lock_guard<std::recursive_mutex> guard(fLock);
	fRules = kanso::NetworkRules();
	fRulesUid = 0;
	fRulesRetry = 0;
	fRulesDelay = 2;
}


/* Reads the rules for the account on the screen. When the database does not
   answer, everything stays as it is and FollowSession() asks again. */
bool
NetServer::ReadRules(uid_t uid)
{
	kanso::NetworkRules rules;
	bool read = kanso::ReadNetworkRules(uid, &rules);
	if (read && !fImported) {
		fImported = true;
		if (kanso::ImportSupplicantFiles(rules))
			read = kanso::ReadNetworkRules(uid, &rules);
	}
	if (!read) {
		fRulesRetry = time(NULL) + fRulesDelay;
		fRulesDelay = fRulesDelay >= 16 ? 30 : fRulesDelay * 2;
		return false;
	}
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		fRules = rules;
		fRulesUid = uid;
	}
	fRulesRetry = 0;
	fRulesDelay = 2;
	if (!fInterfacesRead)
		ReadInterfaces();
	if (!fTime.Get().known)
		ReadTime();
	ApplyRules(true);
	return true;
}


void
NetServer::ApplyRules(bool reload)
{
	std::string text;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		text = kanso::SupplicantConfig(fRules.Allowed());
	}
	SetWirelessConfig(text, reload);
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
	/* Wi-Fi first and at once: it may be a network that the next account is
	   not allowed on, and every DHCP client takes a second to stop. */
	StopAllWirelessSupplicants();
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
	if (!SessionAllowsNetwork() || AdapterWaits(name))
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
		if (strcmp(links[i].name, "lo") != 0 && !AdapterWaits(links[i].name))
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
	bool first = !fPresenceKnown;
	bool started = want && (first || !fSessionUp);
	bool stopped = !want && (first || fSessionUp);
	bool changed = first || uid != fSessionUid;
	/* A real account replacing another real account drops the first
	   account's links and leases, then brings the network up for the
	   new one. Signing out, and the development image's first sign-in
	   from nobody, do not bounce a network that stays allowed. */
	bool switching = !first && want && !started && changed && fSessionUid != 0
		&& uid != 0;
	fPresenceKnown = true;
	fSessionUp = want;
	fSessionUid = uid;

	if (!want) {
		if (stopped) {
			ResetRules();
			CancelJoin();
			SetWirelessConfig(kanso::SupplicantConfig(
				std::vector<kanso::WifiNetwork>()), false);
			ClearResolvers();
		}
		QuiesceAll();
		return;
	}

	bool known;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		known = fRules.known && fRulesUid == uid;
	}
	if (switching) {
		ResetRules();
		CancelJoin();
		SetWirelessConfig(kanso::SupplicantConfig(
			std::vector<kanso::WifiNetwork>()), false);
		ClearResolvers();
		QuiesceAll();
		known = false;
	} else if (changed && !known)
		CancelJoin();

	if (!known && time(NULL) >= fRulesRetry && ReadRules(uid))
		started = true;
	if (started || switching)
		RaiseLinks();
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
	bool known;
	{
		std::lock_guard<std::recursive_mutex> guard(fLock);
		known = fRules.known;
	}
	/* Before the rules are read nothing starts and what is up stays up. Also
	   during a switch: the links report that they go down, and a supplicant
	   started then would find its card switched off right after. */
	if (!known && (kanso::SysfsWireless(name) || AdapterWaits(name)))
		return;
	if (AdapterWaits(name)) {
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
				if (!disabled && interface.HasLink())
					EnsureResolver(name);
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
				SetAutoDevice(name, true);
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


/* Addresses and name servers are the PC's. An account that could change them
   could send everybody's traffic where it likes. */
bool
NetServer::MayConfigure(uint32 what, uid_t from)
{
	if (from == 0)
		return true;
	if (what == kMsgConfigureResolver || what == kMsgAutoConfigureFailed)
		return false;
	if (what != kMsgConfigureInterface && what != kMsgSetInterfaceSettings
		&& what != kMsgSetNameServers && what != kMsgSetNetworkTime
		&& what != kMsgAskNetworkTime)
		return true;
	kanso::NetworkRules rules;
	return RulesFor(from, &rules) && rules.Admin();
}


status_t
NetServer::Handle(BMessage& message, BMessage* reply, uid_t from)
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

	const char* target = NULL;
	char leaf[IF_NAMESIZE];
	if ((message.what == kMsgConfigureInterface
			|| message.what == kMsgSetInterfaceSettings)
		&& message.FindString("device", &target) == B_OK
		&& Leaf(target, leaf, sizeof(leaf)) != NULL && AdapterWaits(leaf)) {
		/* It would set the adapter up. */
		reply->AddInt32("status", B_NOT_ALLOWED);
		return B_NOT_ALLOWED;
	}

	if (!MayConfigure(message.what, from)) {
		reply->AddInt32("status", B_NOT_ALLOWED);
		return B_NOT_ALLOWED;
	}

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

		case kMsgSetNameServers:
			status = SetNameServers(message);
			break;

		case kMsgSetNetworkTime:
			status = SetTime(message);
			break;

		case kMsgAskNetworkTime:
			fTime.Now();
			status = B_OK;
			break;

		case kMsgGetNetworkTime:
		{
			kanso::NetworkTime::State state = fTime.Get();
			reply->AddBool("known", state.known);
			reply->AddBool("sync", state.choice.sync);
			for (const std::string& server : state.choice.servers)
				reply->AddString("server", server.c_str());
			reply->AddBool("running", state.running);
			reply->AddString("error", state.error.c_str());
			status = B_OK;
			break;
		}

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
			status = JoinNetwork(message, from, *reply);
			break;

		case kMsgLeaveNetwork:
			status = LeaveNetwork(message);
			break;

		case kMsgAutoJoinNetwork:
		{
			/* wpa_supplicant picks one of the saved networks by itself. */
			std::string device;
			std::string answer;
			status = WirelessDevice(message, device);
			if (status == B_OK) {
				status = kanso::WpaCommand(device.c_str(), "RECONNECT",
					answer);
			}
			break;
		}

		case kMsgQueryWireless:
			status = QueryWireless(message, *reply);
			break;

		case kMsgGetNetworkPolicy:
			AddPolicy(*reply);
			break;

		case kMsgSetNetworkPolicy:
			status = SetPolicy(message, from);
			break;

		case kMsgCountPersistentNetworks:
		{
			std::lock_guard<std::recursive_mutex> guard(fLock);
			reply->AddInt32("count", (int32)fRules.Allowed().size());
			return B_OK;
		}

		case kMsgGetPersistentNetwork:
		{
			/* What the account may use. Never a password. */
			int32 index = 0;
			status = message.FindInt32("index", &index);
			if (status != B_OK)
				break;
			std::lock_guard<std::recursive_mutex> guard(fLock);
			std::vector<kanso::WifiNetwork> allowed = fRules.Allowed();
			if (index < 0 || (size_t)index >= allowed.size()) {
				status = B_ENTRY_NOT_FOUND;
				break;
			}
			const kanso::WifiNetwork& saved = allowed[index];
			BMessage network;
			network.AddString("name", saved.ssid.c_str());
			network.AddBool("own", saved.owner == fRules.account);
			network.AddBool("shared", saved.shared);
			if (!saved.password.empty()) {
				network.AddUInt32("flags", B_NETWORK_IS_ENCRYPTED);
				network.AddUInt32("authentication_mode",
					B_NETWORK_AUTHENTICATION_WPA2);
				network.AddUInt32("key_mode", B_KEY_MODE_PSK);
			}
			reply->AddMessage("network", &network);
			break;
		}

		case kMsgAddPersistentNetwork:
			status = SavePassword(message, from);
			break;

		case kMsgRemovePersistentNetwork:
			status = Forget(message, from);
			break;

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
