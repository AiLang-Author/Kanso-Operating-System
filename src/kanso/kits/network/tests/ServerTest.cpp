#include <errno.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <chrono>
#include <string>
#include <thread>
#include <vector>

#include <arpa/inet.h>
#include <net/if.h>
#include <sys/stat.h>
#include <sys/wait.h>

#include <NetServer.h>
#include <NetworkInterface.h>
#include <NetworkRoster.h>
#include <NetworkSettings.h>

#include "KansoNetServer.h"
#include "linux/Netlink.h"

#include <gtest/gtest.h>


static bool
PrivateNetns()
{
	char selfNs[64];
	ssize_t selfLen = readlink("/proc/self/ns/net", selfNs, sizeof(selfNs) - 1);
	if (selfLen <= 0)
		return false;
	selfNs[selfLen] = '\0';

	/* run-netns.sh records the host id before unshare. stat() of
	   /proc/1/ns/net is EACCES for a mapped root, so the inode compare
	   cannot see the host namespace. */
	const char* host = getenv("KANSO_HOST_NETNS");
	if (host != NULL && host[0] != '\0')
		return strcmp(selfNs, host) != 0;

	struct stat selfStat;
	struct stat initStat;
	if (stat("/proc/self/ns/net", &selfStat) != 0
		|| stat("/proc/1/ns/net", &initStat) != 0) {
		return false;
	}
	return selfStat.st_ino != initStat.st_ino;
}


static status_t
RunIp(const char* a, const char* b, const char* c, const char* d,
	const char* e, const char* f)
{
	pid_t pid = fork();
	if (pid < 0)
		return B_FROM_POSIX_ERROR(errno);
	if (pid == 0) {
		const char* argv[8];
		int n = 0;
		argv[n++] = "/usr/sbin/ip";
		if (a != NULL) argv[n++] = a;
		if (b != NULL) argv[n++] = b;
		if (c != NULL) argv[n++] = c;
		if (d != NULL) argv[n++] = d;
		if (e != NULL) argv[n++] = e;
		if (f != NULL) argv[n++] = f;
		argv[n] = NULL;
		execv("/usr/sbin/ip", const_cast<char**>(argv));
		_exit(127);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) < 0)
		return B_FROM_POSIX_ERROR(errno);
	if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
		return B_ERROR;
	return B_OK;
}


class TempTree {
public:
	TempTree(const char* pattern)
	{
		snprintf(fPath, sizeof(fPath), "%s", pattern);
		if (mkdtemp(fPath) == NULL)
			fPath[0] = '\0';
	}

	~TempTree()
	{
		if (fPath[0] == '\0')
			return;
		std::string network = std::string(fPath) + "/network";
		unlink((network + "/interfaces").c_str());
		unlink((network + "/wireless_networks").c_str());
		unlink((network + "/services").c_str());
		unlink((network + "/resolv.conf").c_str());
		rmdir(network.c_str());
		rmdir(fPath);
	}

	const char* Path() const { return fPath; }
	bool OK() const { return fPath[0] != '\0'; }

private:
	char fPath[80];
};


class Child {
public:
	Child() : fPid(-1) {}
	~Child() { Stop(); }

	void Set(pid_t pid) { fPid = pid; }

	void Stop()
	{
		if (fPid <= 0)
			return;
		kill(fPid, SIGTERM);
		waitpid(fPid, NULL, 0);
		fPid = -1;
	}

private:
	pid_t fPid;
};


static bool
HasAddress(const char* name, const char* text)
{
	BNetworkInterface interface(name);
	int32 count = interface.CountAddresses();
	for (int32 i = 0; i < count; i++) {
		BNetworkInterfaceAddress address;
		if (interface.GetAddressAt(i, address) != B_OK)
			continue;
		BString rendered = address.Address().ToString(false);
		if (rendered == text)
			return true;
	}
	return false;
}


static bool
WaitForAddress(const char* name, const char* text, int attempts)
{
	for (int i = 0; i < attempts; i++) {
		if (HasAddress(name, text))
			return true;
		std::this_thread::sleep_for(std::chrono::milliseconds(200));
	}
	return false;
}


static status_t
CreateDummy(const char* name)
{
	kanso::NetlinkSocket socket;
	if (!socket.IsOpen())
		return socket.OpenStatus();
	kanso::NetlinkMessage message(RTM_NEWLINK, sizeof(ifinfomsg));
	ifinfomsg* info = reinterpret_cast<ifinfomsg*>(message.Header());
	memset(info, 0, sizeof(*info));
	info->ifi_family = AF_UNSPEC;
	message.AddAttribute(IFLA_IFNAME, name, strlen(name) + 1);
	size_t nested = message.BeginNested(IFLA_LINKINFO);
	message.AddAttribute(IFLA_INFO_KIND, "dummy", 6);
	message.EndNested(nested);
	return socket.Talk(message, NLM_F_CREATE | NLM_F_EXCL,
		std::function<status_t(const nlmsghdr*)>());
}


TEST(NET_Server, DhcpLeaseOverVeth)
{
	ASSERT_TRUE(PrivateNetns())
		<< "refusing to run outside a private network namespace";

	TempTree settings("/tmp/kanso-dhcp-XXXXXX");
	ASSERT_TRUE(settings.OK());
	ASSERT_EQ(setenv("KANSO_SETTINGS_DIRECTORY", settings.Path(), 1), 0);

	RunIp("link", "del", "veth0", NULL, NULL, NULL);
	pid_t adder = fork();
	ASSERT_GE(adder, 0);
	if (adder == 0) {
		execl("/usr/sbin/ip", "ip", "link", "add", "veth0", "type", "veth",
			"peer", "name", "veth1", (char*)NULL);
		_exit(127);
	}
	int addStatus = 0;
	ASSERT_EQ(waitpid(adder, &addStatus, 0), adder);
	if (!WIFEXITED(addStatus) || WEXITSTATUS(addStatus) != 0) {
		unsetenv("KANSO_SETTINGS_DIRECTORY");
		GTEST_SKIP() << "veth pair was not created";
	}

	Child cleaner;
	/* deleted in the destructor via a local that runs ip link del */
	struct VethGuard {
		~VethGuard()
		{
			pid_t pid = fork();
			if (pid == 0) {
				execl("/usr/sbin/ip", "ip", "link", "del", "veth0",
					(char*)NULL);
				_exit(127);
			}
			if (pid > 0)
				waitpid(pid, NULL, 0);
		}
	} vethGuard;
	(void)cleaner;

	ASSERT_EQ(BNetworkRoster::Default().AddInterface("veth0"), B_OK);
	ASSERT_EQ(BNetworkRoster::Default().AddInterface("veth1"), B_OK);

	BNetworkInterface farEnd("veth1");
	BNetworkAddress local;
	/* Numeric SetTo() uses getaddrinfo with AI_ADDRCONFIG, which refuses
	   an address family the namespace does not already have configured. */
	local.SetTo(inet_addr("192.0.2.1"));
	BNetworkAddress mask;
	ASSERT_EQ(mask.SetToMask(AF_INET, 24), B_OK);
	BNetworkInterfaceAddress alias;
	alias.SetAddress(local);
	alias.SetMask(mask);
	ASSERT_EQ(farEnd.AddAddress(alias), B_OK);

	char configPath[] = "/tmp/kanso-udhcpd-XXXXXX";
	int configFd = mkstemp(configPath);
	ASSERT_GE(configFd, 0);
	std::string lease = std::string(configPath) + ".leases";
	std::string pidFile = std::string(configPath) + ".pid";
	FILE* config = fdopen(configFd, "w");
	ASSERT_NE(config, nullptr);
	fprintf(config,
		"start 192.0.2.10\n"
		"end 192.0.2.10\n"
		"interface veth1\n"
		"pidfile %s\n"
		"lease_file %s\n"
		"max_leases 1\n"
		"opt subnet 255.255.255.0\n"
		"opt router 192.0.2.1\n"
		"opt dns 192.0.2.1\n"
		"opt lease 120\n",
		pidFile.c_str(), lease.c_str());
	fclose(config);

	Child dhcp;
	pid_t pid = fork();
	ASSERT_GE(pid, 0);
	if (pid == 0) {
		execl("/usr/bin/busybox", "udhcpd", "-f", "-S", "-a", "200",
			configPath, (char*)NULL);
		_exit(127);
	}
	dhcp.Set(pid);
	std::this_thread::sleep_for(std::chrono::milliseconds(200));

	NetServer server;
	ASSERT_EQ(server.Run(), B_OK);
	EXPECT_TRUE(WaitForAddress("veth0", "192.0.2.10", 75));

	std::string resolv = std::string(settings.Path()) + "/network/resolv.conf";
	FILE* resolvFile = fopen(resolv.c_str(), "r");
	ASSERT_NE(resolvFile, nullptr);
	char contents[512];
	size_t got = fread(contents, 1, sizeof(contents) - 1, resolvFile);
	contents[got] = '\0';
	fclose(resolvFile);
	EXPECT_NE(strstr(contents, "192.0.2.1"), nullptr);
	EXPECT_EQ(strstr(contents, "/etc/resolv.conf"), nullptr);

	dhcp.Stop();
	unlink(configPath);
	unlink(lease.c_str());
	unlink(pidFile.c_str());
	unsetenv("KANSO_SETTINGS_DIRECTORY");
}


static void
Lease(NetServer& server, const char* device, const char* address,
	const char* gateway)
{
	BMessage lease(kMsgConfigureInterface);
	lease.AddString("device", device);
	lease.AddBool("auto_configured", true);
	BMessage v4;
	v4.AddString("family", "inet");
	v4.AddString("address", address);
	v4.AddString("mask", "255.255.255.0");
	v4.AddString("gateway", gateway);
	lease.AddMessage("address", &v4);
	EXPECT_EQ(server.Handle(lease, NULL), B_OK);
	BMessage resolver(kMsgConfigureResolver);
	resolver.AddString("device", device);
	resolver.AddString("nameserver", gateway);
	EXPECT_EQ(server.Handle(resolver, NULL), B_OK);
}


static std::string
NameServers(const char* settings)
{
	std::string all;
	FILE* file = fopen((std::string(settings) + "/network/resolv.conf")
		.c_str(), "r");
	char line[256];
	while (file != NULL && fgets(line, sizeof(line), file) != NULL) {
		if (line[0] != '#')
			all += line;
	}
	if (file != NULL)
		fclose(file);
	return all;
}


// A phone's internet waits behind the cable and takes over without it.
TEST(NET_Server, PhoneIsTheFallback)
{
	ASSERT_TRUE(PrivateNetns())
		<< "refusing to run outside a private network namespace";
	TempTree settings("/tmp/kanso-phone-XXXXXX");
	ASSERT_TRUE(settings.OK());
	ASSERT_EQ(setenv("KANSO_SETTINGS_DIRECTORY", settings.Path(), 1), 0);
	if (CreateDummy("cable0") != B_OK || CreateDummy("bnep0") != B_OK) {
		unsetenv("KANSO_SETTINGS_DIRECTORY");
		GTEST_SKIP() << "dummy network device is not available";
	}
	ASSERT_EQ(mkdir((std::string(settings.Path()) + "/network").c_str(), 0755),
		0);
	NetServer server;
	for (const char* name : { "cable0", "bnep0" })
		ASSERT_EQ(BNetworkRoster::Default().AddInterface(name), B_OK);

	Lease(server, "cable0", "192.0.2.5", "192.0.2.1");
	Lease(server, "bnep0", "198.51.100.5", "198.51.100.1");
	EXPECT_EQ(NameServers(settings.Path()), "nameserver 192.0.2.1\n");
	BNetworkAddress gateway;
	EXPECT_EQ(BNetworkInterface("cable0").GetDefaultGateway(AF_INET, gateway),
		B_OK);
	EXPECT_EQ(BNetworkInterface("bnep0").GetDefaultGateway(AF_INET, gateway),
		B_OK);

	// The server that starts again learns what the cable had.
	{
		NetServer again;
		Lease(again, "bnep0", "198.51.100.5", "198.51.100.1");
		EXPECT_EQ(NameServers(settings.Path()), "nameserver 192.0.2.1\n");
	}

	BMessage gone(B_NETWORK_MONITOR);
	gone.AddInt32("opcode", B_NETWORK_INTERFACE_REMOVED);
	gone.AddString("interface", "cable0");
	server.Deliver(gone);
	EXPECT_EQ(NameServers(settings.Path()), "nameserver 198.51.100.1\n");
	Lease(server, "cable0", "192.0.2.5", "192.0.2.1");
	EXPECT_EQ(NameServers(settings.Path()), "nameserver 192.0.2.1\n");
	unsetenv("KANSO_SETTINGS_DIRECTORY");
}


TEST(NET_Server, LinkAppearanceAppliesSettings)
{
	ASSERT_TRUE(PrivateNetns())
		<< "refusing to run outside a private network namespace";

	TempTree settings("/tmp/kanso-link-XXXXXX");
	ASSERT_TRUE(settings.OK());
	ASSERT_EQ(setenv("KANSO_SETTINGS_DIRECTORY", settings.Path(), 1), 0);

	BMessage interface;
	interface.AddString("device", "set0");
	BMessage v4;
	v4.AddString("family", "inet");
	v4.AddString("address", "192.0.2.50");
	v4.AddString("mask", "255.255.255.0");
	interface.AddMessage("address", &v4);
	BMessage v6;
	v6.AddString("family", "inet6");
	v6.AddString("address", "2001:db8::10");
	v6.AddString("mask", "ffff:ffff:ffff:ffff::");
	interface.AddMessage("address", &v6);

	{
		BNetworkKit::BNetworkSettings stored;
		ASSERT_EQ(stored.AddInterface(interface), B_OK);
	}

	NetServer server;
	ASSERT_EQ(server.Run(), B_OK);

	status_t created = CreateDummy("set0");
	if (created == B_NOT_SUPPORTED || created == B_FROM_POSIX_ERROR(ENODEV)
		|| created == B_FROM_POSIX_ERROR(ENOENT)) {
		unsetenv("KANSO_SETTINGS_DIRECTORY");
		GTEST_SKIP() << "dummy network device is not available";
	}
	ASSERT_EQ(created, B_OK);
	EXPECT_EQ(BNetworkRoster::Default().AddInterface("set0"), B_OK);

	EXPECT_TRUE(WaitForAddress("set0", "192.0.2.50", 25));
	EXPECT_TRUE(WaitForAddress("set0", "2001:db8::10", 25));

	RunIp("link", "del", "set0", NULL, NULL, NULL);
	unsetenv("KANSO_SETTINGS_DIRECTORY");
}
