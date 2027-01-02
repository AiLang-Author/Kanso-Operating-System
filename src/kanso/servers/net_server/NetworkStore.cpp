#include "NetworkStore.h"

#include <fcntl.h>
#include <glob.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <kanso/SystemSettings.h>

namespace kanso {
namespace {

const char* kApp = "wifi";
const char* kSystem = "system";
const char* kInterfaces = "interface";


bool
ReadAccounts(std::vector<WifiAccount>* accounts, std::string* error)
{
	std::vector<std::string> lines;
	if (SystemSettings::Accounts(&lines, error) != SettingsAnswer::kValue)
		return false;
	for (const std::string& line : lines) {
		WifiAccount account;
		int admin = 0;
		int at = 0;
		if (sscanf(line.c_str(), "%u %d %n", &account.uid, &admin, &at) != 2
			|| at == 0 || line[at] == '\0') {
			*error = "an account that cannot be read";
			return false;
		}
		account.admin = admin == 1;
		account.name = line.substr(at);
		accounts->push_back(account);
	}
	return true;
}


bool
ReadNetworksOf(const std::string& owner, std::vector<WifiNetwork>* saved,
	std::string* error)
{
	std::vector<std::string> names;
	if (SystemSettings::List(owner.c_str(), kApp, &names, error)
			== SettingsAnswer::kError) {
		return false;
	}
	for (const std::string& name : names) {
		std::string value;
		SettingsAnswer answer = SystemSettings::Get(owner.c_str(), kApp,
			name.c_str(), &value, error);
		if (answer == SettingsAnswer::kError)
			return false;
		if (answer == SettingsAnswer::kNone)
			continue;
		WifiNetwork network;
		network.owner = owner;
		if (!ReadWifiNode(value, &network) || HexOf(network.ssid) != name) {
			// Left as it is: a newer Kanso may have written it.
			fprintf(stderr, "net_server: a saved network of %s cannot be "
				"read\n", owner.c_str());
			continue;
		}
		saved->push_back(network);
	}
	return true;
}


bool
Said(const char* what, SettingsAnswer answer, const std::string& error)
{
	if (answer != SettingsAnswer::kError)
		return true;
	fprintf(stderr, "net_server: %s: %s\n", what, error.c_str());
	return false;
}


bool
ReadSmallFile(int fd, std::string* text)
{
	char buffer[4096];
	ssize_t got;
	while ((got = read(fd, buffer, sizeof(buffer))) > 0) {
		text->append(buffer, got);
		if (text->size() > 256 * 1024)
			return false;
	}
	return got == 0;
}


const WifiNetwork*
FindSaved(const std::vector<WifiNetwork>& saved, const WifiNetwork& wanted)
{
	for (const WifiNetwork& network : saved) {
		if (network.owner == wanted.owner && network.ssid == wanted.ssid)
			return &network;
	}
	return nullptr;
}


bool
ImportFile(const std::string& path, const std::string& owner,
	std::vector<WifiNetwork>* saved, bool* moved)
{
	int fd = open(path.c_str(), O_RDONLY | O_NOFOLLOW | O_CLOEXEC);
	if (fd < 0)
		return false;
	std::string text;
	struct stat st;
	bool read = fstat(fd, &st) == 0 && S_ISREG(st.st_mode)
		&& ReadSmallFile(fd, &text);
	close(fd);
	std::string why = "it cannot be read";
	std::vector<WifiNetwork> networks;
	if (!read || !ReadSupplicantConfig(text, &networks, &why)) {
		fprintf(stderr, "net_server: %s stays: %s\n", path.c_str(),
			why.c_str());
		return false;
	}

	for (WifiNetwork& network : networks) {
		network.owner = owner;
		network.shared = true;
		const WifiNetwork* known = FindSaved(*saved, network);
		if (known != nullptr && known->password != network.password) {
			fprintf(stderr, "net_server: %s stays: a network in it is saved "
				"with another password\n", path.c_str());
			return false;
		}
	}
	for (const WifiNetwork& network : networks) {
		if (FindSaved(*saved, network) != nullptr)
			continue;
		std::string back;
		std::string error;
		if (!SaveNetwork(network)
			|| SystemSettings::Get(owner.c_str(), kApp,
				HexOf(network.ssid).c_str(), &back, &error)
				!= SettingsAnswer::kValue
			|| back != WifiNodeValue(network)) {
			fprintf(stderr, "net_server: %s stays: not all of it was saved\n",
				path.c_str());
			return false;
		}
		saved->push_back(network);
		*moved = true;
	}
	return unlink(path.c_str()) == 0;
}

} // namespace


bool
ReadNetworkRules(uid_t uid, NetworkRules* rules)
{
	NetworkRules read;
	std::string error;
	bool good = ReadAccounts(&read.accounts, &error);
	std::string admin;
	for (const WifiAccount& account : read.accounts) {
		if (uid != 0 && account.uid == uid)
			read.account = account.name;
		if (account.admin)
			admin = account.name;
	}
	// An account the database does not have gets nothing. The name stands for
	// it, and cannot be a real one.
	if (uid != 0 && read.account.empty())
		read.account = "?";

	good = good && (admin.empty()
		|| ReadNetworksOf(admin, &read.saved, &error));
	good = good && (read.account.empty() || read.account == "?"
		|| read.account == admin
		|| ReadNetworksOf(read.account, &read.saved, &error));

	std::string value;
	if (good) {
		SettingsAnswer answer = SystemSettings::Get(kSystem, kApp, "lock",
			&value, &error);
		good = answer != SettingsAnswer::kError;
		if (answer == SettingsAnswer::kValue
			&& !ReadLockNode(value, &read.lock)) {
			fprintf(stderr, "net_server: the network lock cannot be read, so "
				"it is on\n");
			read.lock.on = true;
		}
	}
	if (good) {
		SettingsAnswer answer = SystemSettings::Get(kSystem, kApp,
			"share_new", &value, &error);
		good = answer != SettingsAnswer::kError;
		// Anything but a clear yes keeps a network private.
		if (answer == SettingsAnswer::kValue)
			read.shareNew = value == "1";
	}
	if (!good) {
		fprintf(stderr, "net_server: the network rules cannot be read: %s\n",
			error.c_str());
		return false;
	}
	read.known = true;
	*rules = read;
	return true;
}


bool
SaveNetwork(const WifiNetwork& network)
{
	std::string error;
	return Said("a network was not saved", SystemSettings::Put(
		network.owner.c_str(), kApp, HexOf(network.ssid).c_str(), true,
		WifiNodeValue(network), &error), error);
}


bool
ForgetNetwork(const WifiNetwork& network)
{
	std::string error;
	return Said("a network was not forgotten", SystemSettings::Delete(
		network.owner.c_str(), kApp, HexOf(network.ssid).c_str(), &error),
		error);
}


bool
SaveLock(const NetworkLock& lock)
{
	std::string error;
	return Said("the network lock was not saved", SystemSettings::Put(kSystem,
		kApp, "lock", true, LockNodeValue(lock), &error), error);
}


bool
SaveShareNew(bool share)
{
	std::string error;
	return Said("the sharing choice was not saved", SystemSettings::Put(
		kSystem, kApp, "share_new", false, share ? "1" : "0", &error), error);
}


bool
ImportSupplicantFiles(const NetworkRules& rules)
{
	std::string owner;
	for (const WifiAccount& account : rules.accounts) {
		if (account.admin)
			owner = account.name;
	}
	const char* folder = getenv("KANSO_WPA_OLD_DIR");
	if (folder == NULL || folder[0] == '\0')
		folder = "/etc/wpa_supplicant";
	if (owner.empty() || !rules.known)
		return false;
	// Not readdir(): the <dirent.h> found here is Haiku's, and glibc's
	// readdir() returns a different struct.
	std::vector<std::string> files;
	glob_t found;
	if (glob((std::string(folder) + "/*.conf").c_str(), 0, NULL, &found) == 0) {
		files.assign(found.gl_pathv, found.gl_pathv + found.gl_pathc);
		globfree(&found);
	}

	bool moved = false;
	std::vector<WifiNetwork> saved = rules.saved;
	for (const std::string& file : files)
		ImportFile(file, owner, &saved, &moved);
	return moved;
}


bool
ReadSeenNetworks(const char* adapter, std::string* list)
{
	std::string error;
	std::vector<std::string> lines;
	if (!Said("the last Wi-Fi networks cannot be read",
			SystemSettings::WifiSeen(adapter, &lines, &error), error))
		return false;
	list->clear();
	for (const std::string& line : lines)
		*list += line + "\n";
	return true;
}


bool
SaveSeenNetworks(const char* adapter, const std::string& list)
{
	std::string text(list);
	if (text.size() > 16000)
		text.erase(text.rfind('\n', 16000) + 1);
	std::string error;
	return Said("the Wi-Fi networks in reach were not saved",
		SystemSettings::SetWifiSeen(adapter, text, &error), error);
}


bool
ReadInterfaceNodes(std::map<std::string, std::string>* nodes)
{
	const char* what = "the settings of the adapters cannot be read";
	std::string error;
	std::vector<std::string> names;
	SettingsAnswer answer = SystemSettings::List(kSystem, kInterfaces, &names,
		&error);
	if (!Said(what, answer, error))
		return false;
	std::map<std::string, std::string> read;
	for (const std::string& name : names) {
		std::string value;
		answer = SystemSettings::Get(kSystem, kInterfaces, name.c_str(), &value,
			&error);
		if (!Said(what, answer, error))
			return false;
		if (answer == SettingsAnswer::kValue)
			read[name] = value;
	}
	nodes->swap(read);
	return true;
}


bool
SaveInterfaceNode(const char* device, const std::string& text)
{
	std::string error;
	return Said("the settings of an adapter were not saved", text.empty()
		? SystemSettings::Delete(kSystem, kInterfaces, device, &error)
		: SystemSettings::Put(kSystem, kInterfaces, device, false, text,
			&error), error);
}


bool
ReadTimeChoice(TimeChoice* choice)
{
	std::string error;
	std::string value;
	SettingsAnswer answer = SystemSettings::Get(kSystem, "clock", "network",
		&value, &error);
	if (!Said("the network time settings cannot be read", answer, error))
		return false;
	if (answer == SettingsAnswer::kValue && !ReadTimeNode(value, choice)) {
		fprintf(stderr, "net_server: the network time settings have "
			"something unknown in them\n");
		return false;
	}
	return true;
}


bool
SaveTimeChoice(const TimeChoice& choice)
{
	std::string error;
	return Said("the network time settings were not saved",
		SystemSettings::Put(kSystem, "clock", "network", false,
			TimeNode(choice), &error), error);
}

} // namespace kanso
