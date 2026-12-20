/*
 * Join from the Network: menu. An encrypted network asks for a password.
 * A wrong password is reported here. Cancel leaves the radio alone.
 */
#ifndef KANSO_WIFI_JOIN_H
#define KANSO_WIFI_JOIN_H

#include <NetworkDevice.h>
#include <SupportDefs.h>

status_t	JoinWirelessFromMenu(const char* device, const char* name,
				const BNetworkAddress& address);

#endif
