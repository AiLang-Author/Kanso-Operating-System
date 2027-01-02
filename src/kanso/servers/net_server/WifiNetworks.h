/*
 * The saved Wi-Fi networks: what one holds, which account may use which,
 * and the text wpa_supplicant reads. Only data, no sockets and no database,
 * so a test can run all of it. GROK_SETTINGS_V6.md, step 2, has the rules.
 */
#ifndef KANSO_WIFI_NETWORKS_H
#define KANSO_WIFI_NETWORKS_H

#include <string>
#include <vector>

namespace kanso {

struct WifiNetwork {
	// The account that joined it.
	std::string	owner;
	// Bytes, not text.
	std::string	ssid;
	// A passphrase of 8 to 63 characters, or 64 hex digits. Empty: open.
	std::string	password;
	// Other accounts may use it. Counts only when the owner is an
	// administrator.
	bool		shared = false;
	// Does not announce its name.
	bool		hidden = false;
	// When somebody last chose it, in seconds since 1970. 0: never.
	long long	chosen = 0;
};

struct WifiAccount {
	std::string	name;
	bool		admin = false;
	unsigned	uid = 0;
};


std::string	HexOf(const std::string& bytes);
bool		BytesOf(const std::string& hex, std::string* bytes);

bool		ValidSsid(const std::string& ssid);
bool		ValidPassword(const std::string& password);

// The value of a network's settings node. The owner and the name of the node
// are not in it. Reading refuses anything it does not know.
std::string	WifiNodeValue(const WifiNetwork& network);
bool		ReadWifiNode(const std::string& value, WifiNetwork* network);

// The administrator's lock: "Other accounts can only use networks I approve".
struct NetworkLock {
	bool		on = false;
	// Hardware addresses of the adapters that other accounts may use.
	std::vector<std::string>
				adapters;
};

std::string	LockNodeValue(const NetworkLock& lock);
bool		ReadLockNode(const std::string& value, NetworkLock* lock);


// Everything that decides who gets online, as it was last read.
struct NetworkRules {
	// False until the database answered. Then nobody but root may change
	// anything, and no adapter comes up that was not up.
	bool		known = false;
	// The account on the screen. Empty when nobody is signed in.
	std::string	account;
	std::vector<WifiAccount>
				accounts;
	// Of that account and of the administrator.
	std::vector<WifiNetwork>
				saved;
	NetworkLock	lock;
	// What a network that the administrator joins starts with.
	bool		shareNew = true;

	bool		Admin() const;
	// Nobody signed in, in the one-time window or a development image: the
	// networks the administrator shares.
	std::vector<WifiNetwork>
				Allowed() const;
	bool		MayJoinNew() const;
	// Does an adapter that is not Wi-Fi have to stay down?
	bool		AdapterWaits(const std::string& hardwareAddress) const;
};


// What the account may connect to, its own networks first, and of those the
// one that was chosen last. A network of its
// own hides another one with the same name. With the lock on, an account that
// is not an administrator gets the networks an administrator marked and
// nothing else. Networks of accounts that are gone are left out.
std::vector<WifiNetwork>
			AllowedNetworks(const std::vector<WifiNetwork>& saved,
				const std::vector<WifiAccount>& accounts,
				const std::string& account, bool locked);

// May this account join a network that is not saved?
bool		MayJoinNew(const std::vector<WifiAccount>& accounts,
				const std::string& account, bool locked);

// A complete configuration for wpa_supplicant. It never writes the file.
std::string	SupplicantConfig(const std::vector<WifiNetwork>& networks);

// The channels, in MHz, of the network in use and of the ones around it, from
// the supplicant's answers to STATUS and SCAN_RESULTS. At most 8.
std::vector<int>	ChannelsInUse(const std::string& status,
						const std::string& scan);

// One list from two answers to SCAN_RESULTS. A station that is in both counts
// as the newer one says.
std::string		MergedScan(const std::string& newer, const std::string& older);

// Reads a configuration that wpa_supplicant saved, for the one-time import.
// A name that is in it twice was joined twice: the last one counts.
// False when there is anything in it that a saved network cannot hold: the
// file is then somebody's only copy and has to stay.
bool		ReadSupplicantConfig(const std::string& text,
				std::vector<WifiNetwork>* networks, std::string* why);

} // namespace kanso

#endif
