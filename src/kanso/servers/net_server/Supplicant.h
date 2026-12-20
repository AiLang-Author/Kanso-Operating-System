/*
 * One wpa_supplicant per wireless interface. net_server is the parent.
 * The child stays in the foreground (no -B). No D-Bus.
 */
#ifndef KANSO_NET_SERVER_SUPPLICANT_H
#define KANSO_NET_SERVER_SUPPLICANT_H

/* Start a supplicant when name is a wireless interface that is still
   present. A wired name, or a supplicant that is already running, is
   left alone. */
void	EnsureWirelessSupplicant(const char* name);

/* Stop the child for this interface. A name with no child is ignored. */
void	StopWirelessSupplicant(const char* name);

void	StopAllWirelessSupplicants();

#endif
