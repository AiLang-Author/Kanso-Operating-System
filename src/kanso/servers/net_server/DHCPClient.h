/*
 * Kanso DHCP client (RFC 2131) over a UDP socket. Addresses are applied
 * by NetServer::Handle, which uses BNetworkInterface / rtnetlink.
 * The negotiator is a std::thread. Stop() shuts the socket down and
 * joins. It does not suspend another thread.
 * Original Kanso authors: Axel Dörfler, Vegard Wærp, Philippe Houdoin.
 * MIT license.
 */
#ifndef KANSO_DHCP_CLIENT_H
#define KANSO_DHCP_CLIENT_H

#include "AutoconfigClient.h"

#include <atomic>
#include <thread>

#include <netinet/in.h>

class NetServer;


class DHCPClient : public AutoconfigClient {
public:
								DHCPClient(NetServer* server,
									const char* device);
	virtual						~DHCPClient();

	virtual	status_t			Start();
	virtual	void				Stop();

private:
			void				ThreadMain();
			void				WaitUs(int64 us);
			status_t			Negotiate(int socket);
			status_t			OpenSocket(int& socket);
			void				Prepare(struct dhcp_message& message,
									int state);
			status_t			Send(int socket, struct dhcp_message& message,
									bool broadcast, in_addr_t destination);
			void				ParseOptions(struct dhcp_message& message,
									class BMessage& address,
									class BMessage& resolver);

			NetServer*			fServer;
			std::thread			fThread;
			std::atomic<bool>	fStop;
			std::atomic<int>	fSocket;
			uint8				fMAC[6];
			uint32				fTransactionID;
			in_addr_t			fAssignedAddress;
			in_addr_t			fServerAddress;
			int64				fRenewAt;
			status_t			fStatus;
};

#endif
