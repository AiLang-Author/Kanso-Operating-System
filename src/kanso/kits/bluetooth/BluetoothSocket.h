#ifndef KANSO_BLUETOOTH_SOCKET_H
#define KANSO_BLUETOOTH_SOCKET_H

#include <bluetooth/bluetooth.h>

#include <vector>

namespace Bluetooth {

// A connected socket to a service on the device, or a negative error.
// Neither needs root. An RFCOMM link is encrypted.
int DialL2cap(const bdaddr_t& address, uint16 psm);
// The channel for a network link, from a paired device.
int DialNetwork(const bdaddr_t& address);
int DialRfcomm(const bdaddr_t& address, uint8 channel);

// Only paired devices get through to a listening RFCOMM channel.
int ListenRfcomm(uint8 channel);
int AcceptRfcomm(int listener, bdaddr_t* address);

// Asks the device for its records of one service.
status_t QueryService(const bdaddr_t& address, uint16 service,
	std::vector<uint8>* lists);

}

#endif
