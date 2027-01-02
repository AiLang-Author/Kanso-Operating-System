#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <string>
#include <thread>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <NetworkDevice.h>

#include <gtest/gtest.h>


static std::atomic<bool> gStop(false);


static void
Serve(int fd)
{
	while (!gStop.load()) {
		pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		if (poll(&pfd, 1, 50) <= 0)
			continue;
		char buffer[1024];
		sockaddr_un peer;
		socklen_t peerLength = sizeof(peer);
		ssize_t got = recvfrom(fd, buffer, sizeof(buffer) - 1, 0,
			(sockaddr*)&peer, &peerLength);
		if (got < 0)
			continue;
		buffer[got] = '\0';
		const char* reply = "OK";
		if (strncmp(buffer, "SCAN_RESULTS", 12) == 0) {
			reply = "bssid / frequency / signal level / flags / ssid\n"
				"02:00:00:00:00:01\t2412\t-40\t[WPA2-PSK-CCMP][ESS]\ttestnet\n";
		} else if (strncmp(buffer, "STATUS", 6) == 0) {
			reply = "bssid=02:00:00:00:00:01\nssid=testnet\n"
				"id=0\nwpa_state=COMPLETED\nkey_mgmt=WPA2-PSK\n"
				"pairwise_cipher=CCMP\n";
		} else if (strncmp(buffer, "LIST_NETWORKS", 13) == 0) {
			reply = "network id / ssid / bssid / flags\n"
				"0\ttestnet\tany\t[CURRENT]\n";
		} else if (strncmp(buffer, "ADD_NETWORK", 11) == 0) {
			reply = "0";
		}
		sendto(fd, reply, strlen(reply), 0, (sockaddr*)&peer, peerLength);
	}
}


TEST(NET_Wpa, ScanAndJoinAgainstFakeSupplicant)
{
	char directory[] = "/tmp/kanso-wpa-XXXXXX";
	ASSERT_NE(mkdtemp(directory), nullptr);
	ASSERT_EQ(setenv("KANSO_WPA_CTRL_DIR", directory, 1), 0);

	std::string path = std::string(directory) + "/kanso-fake0";
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	ASSERT_GE(fd, 0);
	sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	memcpy(address.sun_path, path.c_str(), path.size() + 1);
	ASSERT_EQ(bind(fd, (sockaddr*)&address, sizeof(address)), 0);

	gStop.store(false);
	std::thread server(Serve, fd);

	BNetworkDevice device("kanso-fake0");
	EXPECT_TRUE(device.IsWireless());
	EXPECT_EQ(device.Scan(true, true), B_OK);

	wireless_network* networks = NULL;
	uint32 count = 0;
	ASSERT_EQ(device.GetNetworks(networks, count), B_OK);
	ASSERT_EQ(count, 1u);
	EXPECT_STREQ(networks[0].name, "testnet");
	EXPECT_EQ(networks[0].authentication_mode, B_NETWORK_AUTHENTICATION_WPA2);
	EXPECT_EQ(networks[0].signal_strength, 40);
	EXPECT_NE(networks[0].flags & B_NETWORK_IS_ENCRYPTED, 0u);

	EXPECT_EQ(device.JoinNetwork("testnet", "secret12"), B_OK);

	uint32 cookie = 0;
	wireless_network associated;
	EXPECT_EQ(device.GetNextAssociatedNetwork(cookie, associated), B_OK);
	EXPECT_STREQ(associated.name, "testnet");
	EXPECT_EQ(cookie, 1u);
	EXPECT_EQ(device.GetNextAssociatedNetwork(cookie, associated), B_BAD_VALUE);

	EXPECT_EQ(device.LeaveNetwork("testnet"), B_OK);
	delete[] networks;

	gStop.store(true);
	server.join();
	close(fd);
	unlink(path.c_str());
	rmdir(directory);
	unsetenv("KANSO_WPA_CTRL_DIR");
}


TEST(NET_Wpa, StrongerSignalSortsAndDrawsFirst)
{
	EXPECT_LT(kanso_signal_order(40, 90), 0);
	EXPECT_GT(kanso_signal_order(90, 40), 0);
	EXPECT_EQ(kanso_signal_order(40, 40), 0);
	EXPECT_EQ(kanso_signal_percent(40), 60);
	EXPECT_EQ(kanso_signal_percent(90), 10);
	EXPECT_EQ(kanso_signal_percent(0), 0);
	EXPECT_EQ(kanso_signal_percent(100), 0);
	EXPECT_EQ(kanso_signal_percent(255), 0);
}
