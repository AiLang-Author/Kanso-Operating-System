/*
 * Where the network rules are kept: one secret settings node per Wi-Fi
 * network, and the system nodes "wifi/lock" and "wifi/share_new". Every call
 * waits for the database, so make none of them with a lock held.
 */
#ifndef KANSO_NETWORK_STORE_H
#define KANSO_NETWORK_STORE_H

#include <map>
#include <sys/types.h>

#include "NetworkTime.h"
#include "WifiNetworks.h"

namespace kanso {

// False when something could not be read. *rules is then unchanged: an error
// is never taken for "nothing saved".
bool	ReadNetworkRules(uid_t uid, NetworkRules* rules);

bool	SaveNetwork(const WifiNetwork& network);
bool	ForgetNetwork(const WifiNetwork& network);
bool	SaveLock(const NetworkLock& lock);
bool	SaveShareNew(bool share);

// The fixed settings of one interface, for every account. An empty text
// deletes them.
bool	ReadInterfaceNodes(std::map<std::string, std::string>* nodes);
bool	SaveInterfaceNode(const char* device, const std::string& text);

// The clock from the network. True with no row: the choice stays as it is.
bool	ReadTimeChoice(TimeChoice* choice);
bool	SaveTimeChoice(const TimeChoice& choice);

// The networks an adapter saw last, as wpa_supplicant lists them, for the time
// until it has looked again. Saving replaces the whole list.
bool	ReadSeenNetworks(const char* adapter, std::string* list);
bool	SaveSeenNetworks(const char* adapter, const std::string& list);

// Moves the networks of wpa_supplicant's own files to the administrator, for
// every account, because every account uses them today. A file goes away only
// after all of it was read back from the database. True when something moved.
bool	ImportSupplicantFiles(const NetworkRules& rules);

} // namespace kanso

#endif
