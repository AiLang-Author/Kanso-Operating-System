/*
 * Who gets online, asked the way any program can ask: with messages to
 * net_server. Three accounts, a pretend radio and a pretend database, in a
 * network namespace of its own.
 * net_rules_test <fake-settings.py>
 */
#include <fstream>
#include <fcntl.h>
#include <poll.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include <Message.h>
#include <NetServer.h>

#include "InterfaceNode.h"
#include "KansoNetServer.h"
#include "WifiNetworks.h"

static int sBad;
static std::string sRoot;
static const char* kRadio = "fake0";
enum { kAda = 1000, kBea = 1001, kCem = 1002 };


static void
Check(bool good, const char* what)
{
	printf("%s: %s\n", good ? "PASS" : "FAIL", what);
	fflush(stdout);
	sBad += good ? 0 : 1;
}


struct Entry {
	std::string	ssid, psk;
	bool		disabled = true;
};

static std::mutex sRadio;
static std::map<std::string, std::string> sAir = {{"Home", "homepass1"},
	{"Cafe", ""}, {"School", "schoolpw1"}, {"Caf\xc3\xa9 2", "unicode99"},
	{"Hidden", "hiddenpw1"}};
static std::map<int, Entry> sEntries;
static int sNext, sCurrent = -1, sReloads;
static bool sSlow, sProbed;
static std::atomic<bool> sStop(false);


static std::string
Escaped(const std::string& text)
{
	std::string out;
	for (unsigned char c : text) {
		char hex[8];
		snprintf(hex, sizeof(hex), c < 127 ? "%c" : "\\x%02x", c);
		out += hex;
	}
	return out;
}


static std::string
RadioAnswer(const std::string& command)
{
	std::lock_guard<std::mutex> guard(sRadio);
	int id = -1;
	char field[32] = "", value[200] = "";
	if (command == "ADD_NETWORK") {
		sEntries[sNext] = Entry();
		return std::to_string(sNext++);
	}
	if (sscanf(command.c_str(), "SET_NETWORK %d %31s %199[^\n]", &id, field,
			value) == 3) {
		std::string text = value;
		if (strcmp(field, "ssid") == 0)
			kanso::BytesOf(text, &sEntries[id].ssid);
		else if (strcmp(field, "psk") == 0)
			sEntries[id].psk = text.substr(1, text.size() - 2);
		else if (strcmp(field, "scan_ssid") == 0)
			sProbed = true;
		return "OK";
	}
	if (sscanf(command.c_str(), "SELECT_NETWORK %d", &id) == 1) {
		for (auto& entry : sEntries)
			entry.second.disabled = entry.first != id;
		sCurrent = -1;
		auto air = sAir.find(sEntries[id].ssid);
		if (sSlow)
			return "OK";
		if (air != sAir.end() && air->second == sEntries[id].psk)
			sCurrent = id;
		else
			sEntries[id].disabled = true;
		return "OK";
	}
	if (sscanf(command.c_str(), "REMOVE_NETWORK %d", &id) == 1) {
		sEntries.erase(id);
		sCurrent = sCurrent == id ? -1 : sCurrent;
		return "OK";
	}
	if (command == "ENABLE_NETWORK all") {
		for (auto& entry : sEntries)
			entry.second.disabled = false;
	}
	if (command == "DISCONNECT")
		sCurrent = -1;
	if (command == "RECONFIGURE")
		sReloads++;
	if (command == "STATUS") {
		if (sCurrent < 0)
			return "wpa_state=SCANNING\n";
		return "bssid=02:00:00:00:00:01\nfreq=2412\nssid="
			+ Escaped(sEntries[sCurrent].ssid) + "\nid="
			+ std::to_string(sCurrent) + "\nwpa_state=COMPLETED\n";
	}
	if (command == "LIST_NETWORKS") {
		std::string text = "network id / ssid / bssid / flags\n";
		for (auto& entry : sEntries) {
			text += std::to_string(entry.first) + "\t"
				+ Escaped(entry.second.ssid) + "\tany\t"
				+ (entry.second.disabled ? "[DISABLED]" : "") + "\n";
		}
		return text;
	}
	if (command == "SCAN_RESULTS") {
		std::string text = "bssid / frequency / signal level / flags / ssid\n";
		for (auto& air : sAir) {
			if (air.first != "Hidden") {
				text += "02:00:00:00:00:01\t2412\t-40\t"
					+ std::string(air.second.empty() ? "[ESS]"
						: "[WPA2-PSK-CCMP][ESS]") + "\t" + Escaped(air.first)
					+ "\n";
			}
		}
		return text;
	}
	return "OK";
}


static void
Radio(int fd)
{
	while (!sStop.load()) {
		pollfd pfd = {fd, POLLIN, 0};
		if (poll(&pfd, 1, 50) <= 0)
			continue;
		char buffer[1024];
		sockaddr_un peer;
		socklen_t length = sizeof(peer);
		ssize_t got = recvfrom(fd, buffer, sizeof(buffer), 0,
			(sockaddr*)&peer, &length);
		if (got < 0)
			continue;
		std::string answer = RadioAnswer(std::string(buffer, got));
		sendto(fd, answer.data(), answer.size(), 0, (sockaddr*)&peer, length);
	}
}


static void
Write(const std::string& name, const std::string& text)
{
	FILE* file = fopen((sRoot + "/" + name).c_str(), "w");
	fputs(text.c_str(), file);
	fclose(file);
}


static bool
Exists(const std::string& name)
{
	return access((sRoot + "/" + name).c_str(), F_OK) == 0;
}


static std::string
Node(const char* owner, const char* ssid)
{
	return std::string("db/") + owner + ",wifi," + kanso::HexOf(ssid);
}


static NetServer* sServer;


static void
SignIn(int uid)
{
	Write("active", uid == 0 ? "" : std::to_string(uid) + "\n");
	sServer->FollowSession();
}


static status_t
Ask(BMessage& message, uid_t from, BMessage* reply = NULL)
{
	BMessage answer;
	if (reply == NULL)
		reply = &answer;
	sServer->Handle(message, reply, from);
	status_t status = B_ERROR;
	return reply->FindInt32("status", &status) == B_OK ? status : B_ERROR;
}


static status_t
Join(uid_t from, const char* name, const char* password = NULL)
{
	BMessage message(kMsgJoinNetwork);
	message.AddString("device", kRadio);
	message.AddString("name", name);
	// The sender must not be able to choose either of these.
	message.AddString("owner", "ada");
	message.AddBool("shared", true);
	if (password != NULL)
		message.AddString("password", password);
	return Ask(message, from);
}


static status_t
Named(uint32 what, uid_t from, const char* name)
{
	BMessage message(what);
	message.AddString("device", kRadio);
	message.AddString("name", name);
	return Ask(message, from);
}


static status_t
Policy(uid_t from, const char* field, bool on, const char* network = NULL)
{
	BMessage message(kMsgSetNetworkPolicy);
	if (network != NULL)
		message.AddString("network", network);
	message.AddBool(field, on);
	return Ask(message, from);
}


// The names the account may use, and whether any reply held a password.
static std::string
Saved(uid_t from)
{
	std::string names;
	for (int32 i = 0;; i++) {
		BMessage message(kMsgGetPersistentNetwork);
		message.AddInt32("index", i);
		BMessage reply;
		BMessage network;
		const char* name = NULL;
		if (Ask(message, from, &reply) != B_OK
			|| reply.FindMessage("network", &network) != B_OK
			|| network.FindString("name", &name) != B_OK)
			return names;
		if (network.HasString("password"))
			names += "PASSWORD ";
		names += std::string(name) + " ";
	}
}


static std::string
InUse()
{
	std::ifstream file(sRoot + "/network/resolv.conf");
	std::string line, all;
	while (std::getline(file, line)) {
		if (line[0] != '#')
			all += line + "|";
	}
	return all;
}


static status_t
Offer(uid_t from, const char* server)
{
	BMessage lease(kMsgConfigureResolver);
	lease.AddString("device", "eth9");
	lease.AddString("nameserver", server);
	lease.AddString("domain", "lan");
	return Ask(lease, from);
}


static status_t
Fix(uid_t from, std::initializer_list<const char*> servers,
	const char* domain = "")
{
	BMessage message(kMsgSetNameServers);
	message.AddString("device", "eth9");
	for (const char* server : servers)
		message.AddString("nameserver", server);
	message.AddString("domain", domain);
	return Ask(message, from);
}


static void
TestNameServers()
{
	Check(Offer(0, "10.0.0.1") == B_OK && InUse()
		== "nameserver 10.0.0.1|domain lan|", "the DHCP server's are used");
	struct stat before, after;
	stat((sRoot + "/network/resolv.conf").c_str(), &before);
	Check(Offer(kBea, "6.6.6.6") == B_NOT_ALLOWED && Offer(kAda, "6.6.6.6")
		== B_NOT_ALLOWED && Fix(kBea, {"6.6.6.6"}) == B_NOT_ALLOWED
		&& InUse() == "nameserver 10.0.0.1|domain lan|",
		"no account can pass for the DHCP server, and bea can't set any");
	BMessage address(kMsgSetInterfaceSettings);
	address.AddString("device", "eth9");
	BMessage fixed;
	fixed.AddInt32("family", AF_INET);
	fixed.AddString("address", "10.0.0.7");
	fixed.AddString("mask", "255.255.255.0");
	fixed.AddString("gateway", "10.0.0.1");
	address.AddMessage("address", &fixed);
	Check(Ask(address, kBea) == B_NOT_ALLOWED
		&& !Exists("db/system,interface,eth9"),
		"bea can't set the address of this PC");
	Check(Fix(kAda, {"9.9.9.9", "2620:fe::fe"}, "home.example") == B_OK
		&& InUse() == "nameserver 9.9.9.9|nameserver 2620:fe::fe|domain "
			"home.example|", "the administrator's are used at once");
	usleep(500000);
	Check(Exists("fenced"), "the fence of the running jails is loaded again");
	unlink((sRoot + "/fenced").c_str());
	Check(Offer(0, "10.0.0.2") == B_OK && InUse().find("10.0.0.2")
		== std::string::npos, "a renewed lease does not bring the others back");
	usleep(500000);
	Check(!Exists("fenced"), "and not when nothing changed");
	stat((sRoot + "/network/resolv.conf").c_str(), &after);
	Check(before.st_ino == after.st_ino,
		"it stays the same file, which running jails have");
	Check(Ask(address, kAda) == B_OK && InUse().find("9.9.9.9")
		!= std::string::npos, "a fixed address keeps the name servers");
	Check(Fix(kAda, {"example.com"}) == B_BAD_VALUE && Fix(kAda, {"0.0.0.0"})
		== B_BAD_VALUE && Fix(kAda, {"1.1.1.1", "1.0.0.1", "8.8.8.8",
			"8.8.4.4"}) == B_BAD_VALUE && Fix(kAda, {"1.1.1.1"},
			"a b\nnameserver 6.6.6.6") == B_BAD_VALUE
		&& InUse().find("9.9.9.9") != std::string::npos,
		"what is not an address, a fourth one and a broken domain are refused");
	Write("db/readonly", "");
	Check(Fix(kAda, {"1.1.1.1"}) == B_IO_ERROR && InUse().find("9.9.9.9")
		!= std::string::npos, "what can't be saved is not used");
	unlink((sRoot + "/db/readonly").c_str());

	// The settings file is output: a new server writes it from the database.
	unlink((sRoot + "/network/interfaces").c_str());
	{
		NetServer next;
		next.FollowSession();
		std::ifstream file(sRoot + "/network/interfaces");
		std::string text((std::istreambuf_iterator<char>(file)),
			std::istreambuf_iterator<char>());
		Check(text.find("10.0.0.7") != std::string::npos
			&& text.find("9.9.9.9") != std::string::npos
			&& text.find("home.example") != std::string::npos,
			"a lost settings file comes back from the database");
	}
	unlink((sRoot + "/db/system,interface,eth9").c_str());
	{
		NetServer next;
		next.FollowSession();
		Check(Exists("db/system,interface,eth9"),
			"settings of an older Kanso move into the database");
	}
	Check(Fix(kAda, {}) == B_OK && InUse() == "nameserver 10.0.0.2|domain "
		"lan|", "automatic again: the DHCP server's come back");

	BMessage read;
	Check(!kanso::ReadInterfaceNode("interface 2\n", "eth9", &read)
		&& !kanso::ReadInterfaceNode("interface 1\nproxy=1\n", "eth9", &read)
		&& !kanso::ReadInterfaceNode("interface 1\naddress=inet x\n", "eth9",
			&read), "a node that is not known is left alone");
	std::string node = "interface 1\nmtu=1400\naddress=inet 10.0.0.7 "
		"255.255.255.0 gateway=10.0.0.1\naddress=inet6 auto\n"
		"nameserver=9.9.9.9\ndomain=a.b\n";
	Check(kanso::ReadInterfaceNode(node, "eth9", &read)
		&& kanso::InterfaceNode(read) == node, "a node reads back the same");
}


int
main(int argc, char** argv)
{
	if (argc != 2)
		return 2;
	if (getenv("NET_RULES_INSIDE") == NULL) {
		// The libraries have threads by now, and a process with threads gets
		// no namespace. A child has none.
		uid_t me = getuid();
		pid_t child = fork();
		if (child == 0) {
			// Kanso's kernel has no user namespaces: there, run it as root.
			if (me == 0 ? unshare(CLONE_NEWNET) != 0
				: unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0) {
				perror("net_rules_test: no namespace");
				_exit(2);
			}
			if (me != 0) {
				int map = open("/proc/self/uid_map", O_WRONLY);
				dprintf(map, "0 %u 1\n", me);
				close(map);
			}
			setenv("NET_RULES_INSIDE", "1", 1);
			execv("/proc/self/exe", argv);
			_exit(2);
		}
		int status = 0;
		waitpid(child, &status, 0);
		return WIFEXITED(status) ? WEXITSTATUS(status) : 2;
	}

	char root[] = "/tmp/net-rules-XXXXXX";
	sRoot = mkdtemp(root);
	for (const char* folder : {"db", "wpa", "old"})
		mkdir((sRoot + "/" + folder).c_str(), 0700);
	setenv("KANSO_SETTINGS_BIN", argv[1], 1);
	setenv("KANSO_FAKE_SETTINGS", (sRoot + "/db").c_str(), 1);
	setenv("KANSO_WPA_CTRL_DIR", (sRoot + "/wpa").c_str(), 1);
	setenv("KANSO_WPA_OLD_DIR", (sRoot + "/old").c_str(), 1);
	setenv("KANSO_ACTIVE_UID_FILE", (sRoot + "/active").c_str(), 1);
	setenv("KANSO_NET_AUTO_FILE", (sRoot + "/net-auto").c_str(), 1);
	setenv("KANSO_SETTINGS_DIRECTORY", sRoot.c_str(), 1);
	setenv("KANSO_NET_SERVER_CONFIGURE", "1", 1);
	Write("jaild", "#!/bin/sh\n[ \"$1\" = --fence ] && echo . >> "
		+ sRoot + "/fenced\n");
	chmod((sRoot + "/jaild").c_str(), 0755);
	setenv("KANSO_JAILD_BIN", (sRoot + "/jaild").c_str(), 1);
	Write("db/accounts", "1000 1 ada\n1001 0 bea\n1002 0 cem\n");
	Write("old/wlan0.conf", "ctrl_interface=DIR=/var/run/wpa_supplicant GROUP="
		"admin\nupdate_config=1\n\nnetwork={\n\tssid=\"Old\"\n\tpsk=\"wrong"
		"pass\"\n\tkey_mgmt=WPA-PSK SAE\n\tdisabled=1\n}\n\nnetwork={\n\tssid="
		"\"Old\"\n\tpsk=\"oldpass12\"\n\tkey_mgmt=WPA-PSK SAE\n}\n");
	Write("old/wlan1.conf", "network={\n\tssid=\"Work\"\n\tkey_mgmt=WPA-EAP\n"
		"\tidentity=\"ada\"\n}\n");

	int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
	sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	snprintf(address.sun_path, sizeof(address.sun_path), "%s/wpa/%s",
		sRoot.c_str(), kRadio);
	if (bind(fd, (sockaddr*)&address, sizeof(address)) != 0)
		return 2;
	std::thread radio(Radio, fd);

	NetServer server;
	sServer = &server;
	struct stat mode;
	bool release = stat("/etc/kanso/ssh-mode", &mode) == 0;

	SignIn(0);
	if (release) {
		Check(Join(0, "Cafe") == B_NOT_ALLOWED && Join(kAda, "Cafe")
			== B_NOT_ALLOWED && sEntries.empty(),
			"nobody signed in: no one joins anything");
	} else
		printf("SKIP: nobody signed in, this is a development image\n");

	SignIn(kAda);
	Check(Saved(kAda) == "Old " && !Exists("old/wlan0.conf")
		&& Exists(Node("ada", "Old")), "the old file became ada's network");
	Check(Exists("old/wlan1.conf") && !Exists(Node("ada", "Work")),
		"a file with something unknown in it stays");
	Check(Join(kAda, "Home") == B_PERMISSION_DENIED
		&& Join(kAda, "Home", "short") == B_PERMISSION_DENIED
		&& Join(kAda, "Home", "wrongpass") == B_PERMISSION_DENIED
		&& !Exists(Node("ada", "Home")), "a wrong or missing password is not "
		"saved");
	Check(sEntries.empty() && sReloads == 1,
		"after a failed try the saved networks come back");
	Check(Join(kAda, "Home", "homepass1") == B_OK && Exists(Node("ada", "Home"))
		&& Join(kAda, "Home") == B_OK && sEntries.size() == 1,
		"ada joins, and the next time without the password");
	Check(Join(kAda, "Caf\xc3\xa9 2", "unicode99") == B_OK
		&& Exists(Node("ada", "Caf\xc3\xa9 2")), "a name that is not plain "
		"letters works");
	Check(!sProbed && Join(kAda, "Hidden", "hiddenpw1") == B_OK && sProbed,
		"a network that hides is asked for by name");
	Check(Named(kMsgRemovePersistentNetwork, kAda, "Caf\xc3\xa9 2") == B_OK
		&& Named(kMsgRemovePersistentNetwork, kAda, "Hidden") == B_OK,
		"ada forgets two of them");
	Check(Named(kMsgLeaveNetwork, kAda, "Home") == B_ENTRY_NOT_FOUND
		&& Join(kAda, "Home") == B_OK
		&& Named(kMsgLeaveNetwork, kAda, "Home") == B_OK && sCurrent == -1
		&& Exists(Node("ada", "Home")), "disconnecting keeps it saved");
	Check(Policy(kAda, "share_new", false) == B_OK
		&& Join(kAda, "School", "schoolpw1") == B_OK
		&& Policy(kAda, "share_new", true) == B_OK, "ada keeps School to "
		"herself");

	SignIn(kBea);
	Check(Saved(kBea) == "Home Old ", "bea sees what ada shares, and no "
		"password");
	Check(Join(kAda, "School") == B_NOT_ALLOWED, "ada is not on the screen now");
	Check(Join(kBea, "Home") == B_OK && !Exists(Node("bea", "Home")),
		"bea joins ada's network, and it stays ada's");
	Check(Join(kBea, "School") == B_PERMISSION_DENIED, "but not the private one");
	Check(Named(kMsgRemovePersistentNetwork, kBea, "Home") == B_NOT_ALLOWED
		&& Named(kMsgRemovePersistentNetwork, kBea, "School")
			== B_ENTRY_NOT_FOUND && Exists(Node("ada", "Home")),
		"bea cannot forget ada's networks");
	Check(Policy(kBea, "locked", true) == B_NOT_ALLOWED
		&& Policy(kBea, "share_new", false) == B_NOT_ALLOWED
		&& Policy(kBea, "approve", true) == B_NOT_ALLOWED
		&& Policy(kBea, "shared", false, "Home") == B_NOT_ALLOWED,
		"bea cannot change the rules");
	Check(Join(kBea, "Cafe") == B_OK && Exists(Node("bea", "Cafe"))
		&& Saved(kBea) == "Cafe Home Old ", "bea's own network is saved for "
		"bea, first in the list");

	SignIn(kCem);
	Check(Saved(kCem) == "Home Old ", "cem does not see bea's network");
	BMessage query(kMsgQueryWireless);
	query.AddString("device", kRadio);
	query.AddString("command", "SCAN_RESULTS");
	BMessage found;
	const char* text = "";
	Check(Ask(query, kCem, &found) == B_OK
		&& found.FindString("reply", &text) == B_OK
		&& strstr(text, "School") != NULL, "cem can look for networks");
	bool refused = true;
	for (const char* command : {"ADD_NETWORK", "STATUS\nDISCONNECT",
			"SCAN ", "GET_NETWORK 0 psk", "TERMINATE"}) {
		query.ReplaceString("command", command);
		refused = refused && Ask(query, kCem) == B_BAD_VALUE;
	}
	query.ReplaceString("command", "STATUS");
	for (const char* device : {"..", ".", "", "wpa/.."}) {
		query.ReplaceString("device", device);
		refused = refused && Ask(query, kCem) != B_OK;
	}
	Check(refused, "and give the radio no other order");

	SignIn(kAda);
	Check(Policy(kAda, "locked", true) == B_OK
		&& Policy(kAda, "shared", false, "Old") == B_OK, "ada turns the lock "
		"on and stops sharing Old");
	Check(Join(kAda, "Cafe") == B_OK, "the lock does not hold ada");
	SignIn(kBea);
	Check(Saved(kBea) == "Cafe Home ", "locked: bea has what ada approved");
	Check(Join(kBea, "School", "schoolpw1") == B_NOT_ALLOWED
		&& !Exists(Node("bea", "School")), "locked: not even with the right "
		"password");
	{
		std::lock_guard<std::mutex> guard(sRadio);
		sAir["Home"] = "hotspot99";
	}
	Check(Join(kBea, "Home", "hotspot99") == B_PERMISSION_DENIED,
		"locked: a network with the same name and another password is not it");
	{
		std::lock_guard<std::mutex> guard(sRadio);
		sAir["Home"] = "homepass1";
	}
	Check(Named(kMsgAddPersistentNetwork, kBea, "Mine") == B_NOT_ALLOWED,
		"locked: nothing can be saved either");
	SignIn(kAda);
	Policy(kAda, "locked", false);

	TestNameServers();

	Write("db/down", "");
	SignIn(kBea);
	Check(Saved(kBea).empty() && Join(kBea, "Home") == B_NOT_ALLOWED,
		"without the database the next account gets nothing of the last one");
	unlink((sRoot + "/db/down").c_str());
	sleep(3);
	server.FollowSession();
	Check(Join(kBea, "Home") == B_OK, "and its networks when it answers again");
	Write("db/readonly", "");
	BMessage join(kMsgJoinNetwork);
	join.AddString("device", kRadio);
	join.AddString("name", "School");
	join.AddString("password", "schoolpw1");
	BMessage reply;
	bool saved = true;
	Check(Ask(join, kBea, &reply) == B_OK && reply.FindBool("saved", &saved)
		== B_OK && !saved, "a network that could not be saved says so");
	unlink((sRoot + "/db/readonly").c_str());

	if (release) {
		SignIn(0);
		Check(Saved(kBea).empty() && Join(kBea, "Home") == B_NOT_ALLOWED,
			"signed out: nothing is left");
	}

	sStop.store(true);
	radio.join();
	close(fd);
	printf("%s\n", sBad == 0 ? "ALL PASS" : "FAILED");
	printf("%s\n", sRoot.c_str());
	return sBad == 0 ? 0 : 1;
}
