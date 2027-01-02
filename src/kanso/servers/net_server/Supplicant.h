/*
 * One wpa_supplicant per wireless interface. net_server is the parent.
 * The child stays in the foreground (no -B). No D-Bus.
 */
#ifndef KANSO_NET_SERVER_SUPPLICANT_H
#define KANSO_NET_SERVER_SUPPLICANT_H

#include <string>

#include <SupportDefs.h>

/* Start a supplicant when name is a wireless interface that is still
   present. A wired name, or a supplicant that is already running, is
   left alone. */
void	EnsureWirelessSupplicant(const char* name);

/* Stop the child for this interface. A name with no child is ignored. */
void	StopWirelessSupplicant(const char* name);

void	StopAllWirelessSupplicants();

/* The networks every supplicant may join, from kanso::SupplicantConfig().
   With reload the running ones take over a change now, which drops the
   connection for a moment. Without, it counts from their next start. */
void	SetWirelessConfig(const std::string& text, bool reload);

/* Takes a network out of the running ones. Only who is on it loses the
   connection. */
void	ForgetWirelessNetwork(const std::string& ssid);

/* The answer to SCAN_RESULTS. A supplicant that has just started has not looked
   at every channel yet: until it has, the last one's list fills the gaps. */
status_t	WirelessScanResults(const char* name, std::string& list);

/* Makes a running supplicant read its networks again. */
void	ReloadWirelessConfig(const char* name);

#endif
