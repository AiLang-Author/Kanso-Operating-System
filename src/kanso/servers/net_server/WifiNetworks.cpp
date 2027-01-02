#include "WifiNetworks.h"

#include <algorithm>
#include <map>
#include <set>

namespace kanso {
namespace {

const char kNodeHead[] = "wifi 1";


std::vector<std::string>
Lines(const std::string& text)
{
	std::vector<std::string> lines;
	size_t at = 0;
	while (at < text.size()) {
		size_t end = text.find('\n', at);
		if (end == std::string::npos)
			end = text.size();
		lines.push_back(text.substr(at, end - at));
		at = end + 1;
	}
	return lines;
}


std::string
Trimmed(const std::string& line)
{
	size_t first = line.find_first_not_of(" \t\r");
	if (first == std::string::npos)
		return "";
	return line.substr(first, line.find_last_not_of(" \t\r") - first + 1);
}


bool
AllHex(const std::string& text)
{
	return text.find_first_not_of("0123456789abcdefABCDEF")
		== std::string::npos;
}


const WifiAccount*
Find(const std::vector<WifiAccount>& accounts, const std::string& name)
{
	for (const WifiAccount& account : accounts) {
		if (account.name == name)
			return &account;
	}
	return nullptr;
}


// A quoted string or hex digits, the two ways wpa_supplicant writes an SSID.
bool
ReadSsid(const std::string& value, std::string* ssid)
{
	if (value.size() >= 2 && value.front() == '"' && value.back() == '"')
		*ssid = value.substr(1, value.size() - 2);
	else if (!BytesOf(value, ssid))
		return false;
	return ValidSsid(*ssid);
}


bool
ReadPassword(const std::string& value, std::string* password)
{
	if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
		*password = value.substr(1, value.size() - 2);
		return password->size() < 64 && ValidPassword(*password)
			&& !password->empty();
	}
	*password = value;
	return value.size() == 64 && AllHex(value);
}

} // namespace


std::string
HexOf(const std::string& bytes)
{
	static const char kDigits[] = "0123456789abcdef";
	std::string hex;
	for (unsigned char byte : bytes) {
		hex += kDigits[byte >> 4];
		hex += kDigits[byte & 15];
	}
	return hex;
}


bool
BytesOf(const std::string& hex, std::string* bytes)
{
	if (hex.size() % 2 != 0 || !AllHex(hex))
		return false;
	bytes->clear();
	for (size_t i = 0; i < hex.size(); i += 2)
		*bytes += (char)std::stoi(hex.substr(i, 2), nullptr, 16);
	return true;
}


bool
ValidSsid(const std::string& ssid)
{
	return !ssid.empty() && ssid.size() <= 32;
}


// wpa_supplicant refuses a whole file for one bad line, so nothing that it
// would not accept may be saved.
bool
ValidPassword(const std::string& password)
{
	if (password.empty())
		return true;
	if (password.size() == 64)
		return AllHex(password);
	if (password.size() < 8 || password.size() > 63)
		return false;
	for (unsigned char c : password) {
		if (c < 32 || c > 126)
			return false;
	}
	return true;
}


std::string
WifiNodeValue(const WifiNetwork& network)
{
	std::string value = std::string(kNodeHead) + "\nssid=" + HexOf(network.ssid)
		+ "\npassword=" + HexOf(network.password)
		+ "\nshared=" + (network.shared ? "1" : "0")
		+ "\nhidden=" + (network.hidden ? "1" : "0")
		+ "\nchosen=" + std::to_string(network.chosen) + "\n";
	return value;
}


bool
ReadWifiNode(const std::string& value, WifiNetwork* network)
{
	std::vector<std::string> lines = Lines(value);
	if (lines.empty() || lines[0] != kNodeHead)
		return false;
	WifiNetwork read;
	std::set<std::string> seen;
	for (size_t i = 1; i < lines.size(); i++) {
		size_t equals = lines[i].find('=');
		if (equals == std::string::npos)
			return false;
		std::string key = lines[i].substr(0, equals);
		std::string text = lines[i].substr(equals + 1);
		if (!seen.insert(key).second)
			return false;
		bool flag = text == "1";
		if (key == "ssid") {
			if (!BytesOf(text, &read.ssid))
				return false;
		} else if (key == "password") {
			if (!BytesOf(text, &read.password))
				return false;
		} else if ((key == "shared" || key == "hidden")
			&& (flag || text == "0"))
			(key == "shared" ? read.shared : read.hidden) = flag;
		else if (key == "chosen" && !text.empty() && text.size() < 16
			&& text.find_first_not_of("0123456789") == std::string::npos)
			read.chosen = std::stoll(text);
		else
			return false;
	}
	// The time it was chosen may be missing. Nothing else may.
	if (seen.size() - seen.count("chosen") != 4 || !ValidSsid(read.ssid)
		|| !ValidPassword(read.password))
		return false;
	read.owner = network->owner;
	*network = read;
	return true;
}


std::vector<WifiNetwork>
AllowedNetworks(const std::vector<WifiNetwork>& all,
	const std::vector<WifiAccount>& accounts, const std::string& account,
	bool locked)
{
	std::vector<WifiNetwork> allowed;
	const WifiAccount* user = Find(accounts, account);
	if (user == nullptr)
		return allowed;

	std::vector<WifiNetwork> saved(all);
	std::stable_sort(saved.begin(), saved.end(),
		[](const WifiNetwork& a, const WifiNetwork& b) {
			return a.chosen > b.chosen;
		});
	std::set<std::string> names;
	if (user->admin || !locked) {
		for (const WifiNetwork& network : saved) {
			if (network.owner == account && names.insert(network.ssid).second)
				allowed.push_back(network);
		}
	}
	for (const WifiNetwork& network : saved) {
		if (network.owner == account || !network.shared)
			continue;
		const WifiAccount* owner = Find(accounts, network.owner);
		if (owner == nullptr || !owner->admin)
			continue;
		if (names.insert(network.ssid).second)
			allowed.push_back(network);
	}
	return allowed;
}


bool
MayJoinNew(const std::vector<WifiAccount>& accounts, const std::string& account,
	bool locked)
{
	const WifiAccount* user = Find(accounts, account);
	return user != nullptr && (user->admin || !locked);
}


std::string
LockNodeValue(const NetworkLock& lock)
{
	std::string value = std::string("lock 1\non=") + (lock.on ? "1" : "0")
		+ "\n";
	for (const std::string& adapter : lock.adapters)
		value += "adapter=" + adapter + "\n";
	return value;
}


bool
ReadLockNode(const std::string& value, NetworkLock* lock)
{
	std::vector<std::string> lines = Lines(value);
	if (lines.size() < 2 || lines[0] != "lock 1"
		|| (lines[1] != "on=0" && lines[1] != "on=1"))
		return false;
	NetworkLock read;
	read.on = lines[1] == "on=1";
	for (size_t i = 2; i < lines.size(); i++) {
		if (lines[i].compare(0, 8, "adapter=") != 0 || lines[i].size() == 8)
			return false;
		read.adapters.push_back(lines[i].substr(8));
	}
	*lock = read;
	return true;
}


bool
NetworkRules::Admin() const
{
	const WifiAccount* user = Find(accounts, account);
	return known && user != nullptr && user->admin;
}


std::vector<WifiNetwork>
NetworkRules::Allowed() const
{
	if (!known)
		return std::vector<WifiNetwork>();
	if (!account.empty())
		return AllowedNetworks(saved, accounts, account, lock.on);
	std::vector<WifiNetwork> shared;
	for (const WifiNetwork& network : saved) {
		const WifiAccount* owner = Find(accounts, network.owner);
		if (network.shared && owner != nullptr && owner->admin)
			shared.push_back(network);
	}
	return shared;
}


bool
NetworkRules::MayJoinNew() const
{
	return known && kanso::MayJoinNew(accounts, account, lock.on);
}


bool
NetworkRules::AdapterWaits(const std::string& hardwareAddress) const
{
	if (!known)
		return true;
	if (!lock.on || account.empty() || Admin())
		return false;
	for (const std::string& adapter : lock.adapters) {
		if (adapter == hardwareAddress)
			return false;
	}
	return true;
}


std::string
SupplicantConfig(const std::vector<WifiNetwork>& networks)
{
	std::string text = "ctrl_interface=DIR=/var/run/wpa_supplicant\n"
		"update_config=0\n";
	int priority = (int)networks.size();
	for (const WifiNetwork& network : networks) {
		if (!ValidSsid(network.ssid) || !ValidPassword(network.password))
			continue;
		// The name as hex digits: no byte of it can end the line.
		text += "network={\n\tssid=" + HexOf(network.ssid) + "\n";
		if (network.hidden)
			text += "\tscan_ssid=1\n";
		if (network.password.empty())
			text += "\tkey_mgmt=NONE\n";
		else if (network.password.size() == 64)
			text += "\tpsk=" + network.password + "\n\tkey_mgmt=WPA-PSK\n";
		else {
			text += "\tpsk=\"" + network.password
				+ "\"\n\tkey_mgmt=WPA-PSK SAE\n";
		}
		// The account's own networks come first.
		text += "\tpriority=" + std::to_string(priority--) + "\n}\n";
	}
	return text;
}


std::vector<int>
ChannelsInUse(const std::string& status, const std::string& scan)
{
	std::vector<int> channels;
	auto add = [&channels](const std::string& text) {
		if (text.empty() || text.size() > 5
			|| text.find_first_not_of("0123456789") != std::string::npos)
			return;
		int channel = std::stoi(text);
		if (channel > 0 && channels.size() < 8
			&& std::find(channels.begin(), channels.end(), channel)
				== channels.end())
			channels.push_back(channel);
	};
	for (const std::string& line : Lines(status)) {
		if (line.compare(0, 5, "freq=") == 0)
			add(line.substr(5));
	}
	// bssid, frequency, signal, flags, name. The first line says so.
	for (const std::string& line : Lines(scan)) {
		size_t first = line.find('\t');
		size_t second = first == std::string::npos ? first
			: line.find('\t', first + 1);
		if (second != std::string::npos)
			add(line.substr(first + 1, second - first - 1));
	}
	return channels;
}


std::string
MergedScan(const std::string& newer, const std::string& older)
{
	std::string text = newer;
	if (!text.empty() && text.back() != '\n')
		text += '\n';
	std::set<std::string> stations;
	for (const std::string& line : Lines(newer))
		stations.insert(line.substr(0, line.find('\t')));
	for (const std::string& line : Lines(older)) {
		size_t tab = line.find('\t');
		if (tab != std::string::npos
			&& stations.insert(line.substr(0, tab)).second)
			text += line + "\n";
	}
	return text;
}


bool
ReadSupplicantConfig(const std::string& text, std::vector<WifiNetwork>* networks,
	std::string* why)
{
	std::vector<WifiNetwork> read;
	bool inside = false;
	WifiNetwork network;
	std::string keys;
	std::set<std::string> seen;
	for (const std::string& raw : Lines(text)) {
		std::string line = Trimmed(raw);
		if (line.empty() || line[0] == '#')
			continue;
		if (!inside) {
			if (line == "network={") {
				inside = true;
				network = WifiNetwork();
				keys.clear();
				seen.clear();
				continue;
			}
			// Settings of the program and not of a network.
			if (line.compare(0, 15, "ctrl_interface=") == 0
				|| line.compare(0, 14, "update_config=") == 0
				|| line.compare(0, 8, "country=") == 0)
				continue;
			*why = "a line that is not known: " + line.substr(0, line.find('='));
			return false;
		}
		if (line == "}") {
			bool open = keys == "NONE";
			if (network.ssid.empty() || open != network.password.empty()
				|| (!open && !keys.empty() && keys != "WPA-PSK"
					&& keys != "WPA-PSK SAE" && keys != "SAE")) {
				*why = "a network with a kind of sign-in that is not known";
				return false;
			}
			inside = false;
			for (size_t i = 0; i < read.size(); i++) {
				if (read[i].ssid == network.ssid)
					read.erase(read.begin() + i--);
			}
			read.push_back(network);
			continue;
		}
		size_t equals = line.find('=');
		std::string key = line.substr(0, equals);
		std::string value = equals == std::string::npos ? ""
			: line.substr(equals + 1);
		bool good = seen.insert(key).second;
		if (key == "ssid")
			good = good && ReadSsid(value, &network.ssid);
		else if (key == "psk")
			good = good && ReadPassword(value, &network.password);
		else if (key == "key_mgmt")
			keys = value;
		else if (key == "scan_ssid") {
			good = good && (value == "0" || value == "1");
			network.hidden = value == "1";
		}
		// "disabled" is not a choice of a person: joining one network
		// switched all the others off.
		else if (key != "priority" && key != "disabled")
			good = false;
		if (!good) {
			// The name of the line only: its value can be a password.
			*why = "a network with a line that is not known: " + key;
			return false;
		}
	}
	if (inside) {
		*why = "the file ends inside a network";
		return false;
	}
	*networks = read;
	return true;
}

} // namespace kanso
