// Who may use which saved Wi-Fi network, and what is written and imported.
// Three accounts: bob is the administrator, ann and kim are not.
#include "WifiNetworks.h"

#include <cstdio>

using namespace kanso;

static int sBad;

static void
Check(bool good, const char* what)
{
	printf("%s: %s\n", good ? "PASS" : "FAIL", what);
	if (!good)
		sBad = 1;
}


static WifiNetwork
Net(const char* owner, const char* ssid, const char* password, bool shared)
{
	WifiNetwork network;
	network.owner = owner;
	network.ssid = ssid;
	network.password = password;
	network.shared = shared;
	return network;
}


static std::string
Names(const std::vector<WifiNetwork>& networks)
{
	std::string names;
	for (const WifiNetwork& network : networks)
		names += network.owner + ":" + network.ssid + " ";
	return names;
}


int
main()
{
	std::vector<WifiAccount> accounts = {{"bob", true}, {"ann", false},
		{"kim", false}};
	std::vector<WifiNetwork> saved = {
		Net("bob", "Home", "homepassword", true),
		Net("bob", "Office", "officepassword", false),
		Net("ann", "Cafe", "", true),
		Net("ann", "Home", "annspassword", false),
		Net("gone", "Old", "oldpassword", true)};

	Check(Names(AllowedNetworks(saved, accounts, "bob", false))
		== "bob:Home bob:Office ", "the administrator gets only his own");
	Check(Names(AllowedNetworks(saved, accounts, "ann", false))
		== "ann:Cafe ann:Home ", "an own network wins over a marked one");
	Check(Names(AllowedNetworks(saved, accounts, "kim", false)) == "bob:Home ",
		"another account gets the marked one, and nothing of ann's");
	Check(AllowedNetworks(saved, accounts, "", false).empty()
		&& AllowedNetworks(saved, accounts, "gone", false).empty(),
		"nobody signed in, or an account that is gone: nothing");
	Check(Names(AllowedNetworks(saved, accounts, "ann", true)) == "bob:Home ",
		"lock: ann gets the administrator's password for Home, not her own");
	Check(Names(AllowedNetworks(saved, accounts, "bob", true))
		== "bob:Home bob:Office ", "lock: the administrator is not limited");
	Check(MayJoinNew(accounts, "ann", false) && !MayJoinNew(accounts, "ann", true)
		&& MayJoinNew(accounts, "bob", true) && !MayJoinNew(accounts, "", false)
		&& !MayJoinNew(accounts, "root", false), "who may join a new network");

	WifiNetwork odd = Net("ann", "a\"b\n}\xff", "quote\"and \\ here", true);
	odd.hidden = true;
	WifiNetwork back;
	back.owner = "ann";
	Check(ReadWifiNode(WifiNodeValue(odd), &back) && back.ssid == odd.ssid
		&& back.password == odd.password && back.shared && back.hidden
		&& back.owner == "ann", "a strange name and password survive saving");
	Check(!ReadWifiNode("", &back) && !ReadWifiNode("wifi 2\n", &back)
		&& !ReadWifiNode(WifiNodeValue(odd) + "extra=1\n", &back)
		&& !ReadWifiNode("wifi 1\nssid=6162\n", &back),
		"a value that is not complete or not known is refused");

	std::string config = SupplicantConfig({odd, saved[2],
		Net("bob", "Bad", "short", true)});
	Check(config.find("ssid=6122620a7dff\n") != std::string::npos
		&& config.find("update_config=0") != std::string::npos
		&& config.find("426164") == std::string::npos,
		"no name can add lines, and a bad password spoils nothing");
	std::vector<WifiNetwork> read;
	std::string why;
	Check(ReadSupplicantConfig(config, &read, &why) && read.size() == 2
		&& read[0].ssid == odd.ssid && read[0].password == odd.password
		&& read[0].hidden && read[1].password.empty(), "what is written reads back");

	Check(ReadSupplicantConfig("ctrl_interface=DIR=/var/run/wpa_supplicant GROUP="
			"admin\nupdate_config=1\n\nnetwork={\n\tssid=\"My home\"\n\tpsk=\""
			"secret123\"\n\tkey_mgmt=WPA-PSK SAE\n}\n\nnetwork={\n\tssid=\"Cafe\"\n"
			"\tkey_mgmt=NONE\n}\n", &read, &why) && read.size() == 2
		&& read[0].ssid == "My home" && read[0].password == "secret123",
		"the file this PC has today is imported");
	Check(ReadSupplicantConfig("update_config=1\n", &read, &why) && read.empty(),
		"a file without networks is empty and not an error");
	Check(ReadSupplicantConfig("network={\n\tssid=\"x\"\n\tpsk=\"wrong1234\"\n"
			"\tdisabled=1\n}\nnetwork={\n\tssid=\"y\"\n\tkey_mgmt=NONE\n}\n"
			"network={\n\tssid=\"x\"\n\tpsk=\"secret123\"\n}\n", &read, &why)
		&& read.size() == 2 && read[0].ssid == "y"
		&& read[1].password == "secret123", "joined twice: the last one counts");

	std::vector<int> channels = ChannelsInUse(
		"bssid=02:00:00:00:00:01\nfreq=5180\nssid=A\n",
		"bssid / frequency / signal level / flags / ssid\n"
		"02:00:00:00:00:02\t2412\t-40\t[ESS]\tB\n"
		"02:00:00:00:00:01\t5180\t-50\t[ESS]\tA\n"
		"02:00:00:00:00:03\tx\t-50\t[ESS]\t2437\n");
	Check(channels == std::vector<int>({5180, 2412}),
		"the channel in use comes first, and no name counts as one");
	Check(MergedScan("head\n1\t2412\t-40\t[E]\tA\n",
			"head\n1\t2412\t-90\t[E]\tA\n2\t5180\t-50\t[E]\tB\n")
		== "head\n1\t2412\t-40\t[E]\tA\n2\t5180\t-50\t[E]\tB\n",
		"the newer look at a station counts, and the others stay");
	WifiNetwork older;
	older.owner = "ada";
	Check(ReadWifiNode("wifi 1\nssid=41\npassword=\nshared=1\nhidden=0\n", &older)
		&& older.ssid == "A" && older.chosen == 0,
		"a network without the time it was chosen can be read");
	WifiNetwork first;
	first.owner = "ada";
	first.ssid = "A";
	WifiNetwork last = first;
	last.ssid = "Z";
	last.chosen = 1798843000;
	read = AllowedNetworks({first, last}, {{"ada", true, 1000}}, "ada", false);
	Check(read.size() == 2 && read[0].ssid == "Z",
		"the network chosen last is tried first");

	NetworkLock lock;
	NetworkLock lockBack;
	lock.on = true;
	lock.adapters.push_back("00:11:22:33:44:55");
	Check(ReadLockNode(LockNodeValue(lock), &lockBack) && lockBack.on
		&& lockBack.adapters == lock.adapters && !ReadLockNode("", &lockBack)
		&& !ReadLockNode("lock 1\n", &lockBack)
		&& !ReadLockNode("lock 1\non=maybe\n", &lockBack), "the lock reads back");
	NetworkRules rules;
	Check(rules.AdapterWaits("00:11:22:33:44:55") && !rules.MayJoinNew(),
		"before anything is read no adapter comes up");
	rules.known = true;
	rules.accounts = {{"ada", true, 1000}, {"bea", false, 1001}};
	rules.lock = lock;
	rules.account = "bea";
	Check(!rules.AdapterWaits("00:11:22:33:44:55")
		&& rules.AdapterWaits("66:11:22:33:44:55"),
		"the lock holds an adapter nobody approved");
	rules.account = "ada";
	Check(!rules.AdapterWaits("66:11:22:33:44:55"), "but not for ada");
	rules.account = "?";
	Check(rules.AdapterWaits("66:11:22:33:44:55") && rules.Allowed().empty(),
		"an account the database does not have gets nothing");
	const char* refused[] = {
		"network={\n\tssid=\"x\"\n\tkey_mgmt=WPA-EAP\n\tidentity=\"me\"\n}\n",
		"network={\n\tssid=\"x\"\n\tpsk=\"secret123\"\n\tbssid=00:11:22:33:44:55\n}\n",
		"network={\n\tssid=\"x\"\n\tpsk=\"secret123\"\n",
		"network={\n\tssid=\"x\"\n}\n",
		"blob-base64-x={\n}\n"};
	bool all = true;
	for (const char* text : refused) {
		read.clear();
		why.clear();
		all = all && !ReadSupplicantConfig(text, &read, &why) && read.empty()
			&& !why.empty() && why.find("secret123") == std::string::npos;
	}
	Check(all, "anything else is refused whole, and no password is logged");
	return sBad;
}
