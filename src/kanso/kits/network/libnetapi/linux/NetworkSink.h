/*
 * net_server's in-process network monitor delivery. The sink gets every
 * event; start_watching_network() targets get the events their flags ask
 * for, by BMessenger.
 */
#ifndef KANSO_NETWORK_SINK_H
#define KANSO_NETWORK_SINK_H

#include <Message.h>

namespace kanso {

class NetworkEventSink {
public:
	virtual			~NetworkEventSink() {}
	virtual	void	Deliver(const BMessage& event) = 0;
};

void	SetNetworkEventSink(NetworkEventSink* sink);

} // namespace kanso

#endif
