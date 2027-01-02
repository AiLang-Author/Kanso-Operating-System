/*
 * wpa_supplicant Unix datagram control socket. Text commands, no D-Bus.
 * The socket directory is KANSO_WPA_CTRL_DIR or /var/run/wpa_supplicant.
 */
#ifndef KANSO_WPA_H
#define KANSO_WPA_H

#include <SupportDefs.h>

#include <atomic>
#include <string>

namespace kanso {

bool		SysfsWireless(const char* name);
bool		WpaControlPresent(const char* name);

/* sysfs wireless or phy80211, or (only when KANSO_WPA_CTRL_DIR is set)
   a control socket for this name. The environment check lets a test
   answer for a name that is not a real phy. */
bool		IsWirelessName(const char* name);

status_t	WpaCommand(const char* name, const char* command, std::string& reply);

/* The same for a program that may not open the socket: net_server asks. Only
   SCAN, SCAN_RESULTS and STATUS. */
status_t	WpaQuery(const char* name, const char* command, std::string& reply);

/* wpa_supplicant writes a network name with \xNN and the like in it. */
std::string	WpaUnescape(const std::string& text);

/* The steps below need root, or a test's socket. An empty password joins an
   open network. WpaJoin waits up to 12 seconds, less when cancel is set, and
   returns B_PERMISSION_DENIED for a wrong password. */
status_t	WpaJoin(const char* name, const std::string& ssid,
				const std::string& password, bool hidden,
				const std::atomic<bool>* cancel = NULL);
status_t	WpaDisconnect(const char* name);
/* Takes the network out of the running program, not out of any file. */
status_t	WpaForget(const char* name, const std::string& ssid);

} // namespace kanso

#endif
