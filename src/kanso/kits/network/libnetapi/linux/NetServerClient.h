/*
 * Deliver a BMessage to net_server. BMessenger(signature) is used when
 * the registrar can resolve it. Otherwise the message is one SEQPACKET
 * on the abstract service name from ServiceAddress.h.
 */
#ifndef KANSO_NET_SERVER_CLIENT_H
#define KANSO_NET_SERVER_CLIENT_H

#include <SupportDefs.h>

class BMessage;

namespace kanso {

// Waits five seconds. 2026.4 has this one: keep it for programs built then.
status_t	SendToNetServer(BMessage& message, BMessage* reply);
status_t	SendToNetServer(BMessage& message, BMessage* reply,
				int timeoutSeconds);

}

#endif
