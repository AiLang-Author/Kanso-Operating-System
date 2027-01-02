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

status_t	SendToNetServer(BMessage& message, BMessage* reply,
				int timeoutSeconds = 5);

}

#endif
