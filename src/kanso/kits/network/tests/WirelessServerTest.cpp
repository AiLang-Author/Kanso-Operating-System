#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <atomic>
#include <filesystem>
#include <fstream>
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
		} else if (strncmp(buffer, "STATUS", 6) == 0)
			reply = "bssid=02:00:00:00:00:01\nssid=testnet\nid=0\nwpa_state=COMPLETED\n";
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
		{
			setenv("KANSO_SETTINGS_DIRECTORY", fPath, 1);
			// The networks are in the database: here, in this folder. Whoever
			// runs the test is the administrator and is at the screen.
			std::string path(fPath);
			setenv("KANSO_SETTINGS_BIN", KANSO_FAKE_SETTINGS_BIN, 1);
			setenv("KANSO_FAKE_SETTINGS", fPath, 1);
			setenv("KANSO_ACTIVE_UID_FILE", (path + "/active").c_str(), 1);
			setenv("KANSO_WPA_OLD_DIR", (path + "/old").c_str(), 1);
			std::ofstream(path + "/accounts") << getuid() << " 1 ada\n";
			std::ofstream(path + "/active") << getuid() << "\n";
		}
	}

	~SettingsDir()
	{
		for (const char* name : {"KANSO_SETTINGS_DIRECTORY",
				"KANSO_SETTINGS_BIN", "KANSO_FAKE_SETTINGS",
				"KANSO_ACTIVE_UID_FILE", "KANSO_WPA_OLD_DIR"})
			unsetenv(name);
		if (fPath[0] == '\0')
			return;
		std::error_code ignored;
		std::filesystem::remove_all(fPath, ignored);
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
	server.FollowSession();

	BMessage add(kMsgAddPersistentNetwork);
	add.AddString("name", "testnet");
	add.AddString("password", "secret12");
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
	EXPECT_TRUE(SawCommand("ssid 746573746e6574"));
	EXPECT_TRUE(SawCommand("psk \"secret12\""));
	EXPECT_TRUE(SawCommand("ENABLE_NETWORK"));

	BMessage leave(kMsgLeaveNetwork);
	leave.AddString("device", "kanso-fake0");
	leave.AddString("name", "testnet");
	reply.MakeEmpty();
	EXPECT_EQ(kanso::SendToNetServer(leave, &reply), B_OK);
	ASSERT_EQ(reply.FindInt32("status", &status), B_OK);
	EXPECT_EQ(status, B_OK);
	// Leaving is not forgetting, and no password goes to a file.
	EXPECT_TRUE(SawCommand("DISCONNECT"));
	EXPECT_EQ(BNetworkRoster::Default().CountPersistentNetworks(), 1);
	EXPECT_FALSE(SawCommand("SAVE_CONFIG"));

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
