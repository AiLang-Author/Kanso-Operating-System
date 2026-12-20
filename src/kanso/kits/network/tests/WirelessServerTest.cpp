#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>

#include <Message.h>
#include <NetServer.h>
#include <NetworkRoster.h>
#include <NetworkSettings.h>

#include "KansoNetServer.h"
#include "linux/NetServerClient.h"

#include <gtest/gtest.h>


static std::atomic<bool> gStop(false);
static std::mutex gCommandLock;
static std::vector<std::string> gCommands;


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
		{
			std::lock_guard<std::mutex> guard(gCommandLock);
			gCommands.push_back(buffer);
		}
		const char* reply = "OK\n";
		if (strncmp(buffer, "ADD_NETWORK", 11) == 0)
			reply = "0\n";
		else if (strncmp(buffer, "LIST_NETWORKS", 13) == 0) {
			reply = "network id / ssid / bssid / flags\n"
				"0\ttestnet\tany\t[CURRENT]\n";
		}
		sendto(fd, reply, strlen(reply), 0, (sockaddr*)&peer, peerLength);
	}
}


static bool
SawCommand(const char* fragment)
{
	std::lock_guard<std::mutex> guard(gCommandLock);
	for (size_t i = 0; i < gCommands.size(); i++) {
		if (gCommands[i].find(fragment) != std::string::npos)
			return true;
	}
	return false;
}


class SettingsDir {
public:
	SettingsDir()
	{
		memcpy(fPath, "/tmp/kanso-settings-XXXXXX", sizeof(fPath));
		if (mkdtemp(fPath) == NULL)
			fPath[0] = '\0';
		else
			setenv("KANSO_SETTINGS_DIRECTORY", fPath, 1);
	}

	~SettingsDir()
	{
		unsetenv("KANSO_SETTINGS_DIRECTORY");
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

	bool OK() const { return fPath[0] != '\0'; }

private:
	char fPath[64];
};


TEST(NET_Server, SavedNetworkJoinsThroughWpa)
{
	SettingsDir settings;
	ASSERT_TRUE(settings.OK());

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
	{
		std::lock_guard<std::mutex> guard(gCommandLock);
		gCommands.clear();
	}
	std::thread serverThread(Serve, fd);

	NetServer server;
	ASSERT_EQ(server.StartService(), B_OK);

	BMessage add(kMsgAddPersistentNetwork);
	add.AddString("name", "testnet");
	add.AddString("password", "secret");
	BMessage reply;
	ASSERT_EQ(kanso::SendToNetServer(add, &reply), B_OK);
	int32 status = B_ERROR;
	ASSERT_EQ(reply.FindInt32("status", &status), B_OK);
	EXPECT_EQ(status, B_OK);
	EXPECT_EQ(BNetworkRoster::Default().CountPersistentNetworks(), 1);

	BMessage join(kMsgJoinNetwork);
	join.AddString("device", "kanso-fake0");
	join.AddString("name", "testnet");
	reply.MakeEmpty();
	ASSERT_EQ(kanso::SendToNetServer(join, &reply), B_OK);
	ASSERT_EQ(reply.FindInt32("status", &status), B_OK);
	EXPECT_EQ(status, B_OK);
	EXPECT_TRUE(SawCommand("ssid \"testnet\""));
	EXPECT_TRUE(SawCommand("psk \"secret\""));
	EXPECT_TRUE(SawCommand("ENABLE_NETWORK"));
	EXPECT_TRUE(SawCommand("SAVE_CONFIG"));

	BMessage leave(kMsgLeaveNetwork);
	leave.AddString("device", "kanso-fake0");
	leave.AddString("name", "testnet");
	reply.MakeEmpty();
	EXPECT_EQ(kanso::SendToNetServer(leave, &reply), B_OK);
	ASSERT_EQ(reply.FindInt32("status", &status), B_OK);
	EXPECT_EQ(status, B_OK);
	EXPECT_TRUE(SawCommand("REMOVE_NETWORK"));
	EXPECT_TRUE(SawCommand("SAVE_CONFIG"));

	BMessage running(kMsgIsServiceRunning);
	running.AddString("name", "telnet");
	reply.MakeEmpty();
	ASSERT_EQ(kanso::SendToNetServer(running, &reply), B_OK);
	ASSERT_EQ(reply.FindInt32("status", &status), B_OK);
	EXPECT_EQ(status, B_NOT_SUPPORTED);
	EXPECT_FALSE(reply.HasBool("running"));

	gStop.store(true);
	serverThread.join();
	close(fd);
	unlink(path.c_str());
	rmdir(directory);
	unsetenv("KANSO_WPA_CTRL_DIR");
}
