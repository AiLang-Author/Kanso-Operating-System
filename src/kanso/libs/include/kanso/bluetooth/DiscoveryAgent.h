/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _DISCOVERY_AGENT_H
#define _DISCOVERY_AGENT_H

#include <bluetooth/DiscoveryListener.h>


namespace Bluetooth {

// Searches for devices in range. Get it from LocalDevice.
class DiscoveryAgent {
public:
			status_t			StartInquiry(DiscoveryListener* listener,
									bigtime_t duration = 15000000);
			status_t			CancelInquiry(DiscoveryListener* listener);

private:
	friend class LocalDevice;
								DiscoveryAgent() {}
};

}


#ifndef _BT_USE_EXPLICIT_NAMESPACE
using Bluetooth::DiscoveryAgent;
#endif

#endif // _DISCOVERY_AGENT_H
