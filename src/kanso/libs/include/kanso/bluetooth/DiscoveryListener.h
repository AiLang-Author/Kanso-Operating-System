/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _DISCOVERY_LISTENER_H
#define _DISCOVERY_LISTENER_H

#include <Looper.h>
#include <StringList.h>

#include <bluetooth/RemoteDevice.h>

#define BT_INQUIRY_COMPLETED	0x01
#define BT_INQUIRY_TERMINATED	0x02
#define BT_INQUIRY_ERROR		0x03


class BMessageRunner;


namespace Bluetooth {

// Receives what a search finds, in its own thread. Quit it as any looper.
class DiscoveryListener : public BLooper {
public:
	// Once for each device, when its name is known or the search ends.
	virtual	void				DeviceDiscovered(RemoteDevice* device,
									DeviceClass deviceClass);
	virtual	void				InquiryStarted(status_t status);
	virtual	void				InquiryCompleted(int type);

protected:
								DiscoveryListener();
	virtual						~DiscoveryListener();

	virtual	void				MessageReceived(BMessage* message);

private:
	friend class DiscoveryAgent;

			void				_Report(bool last);
			void				_Finish(int type);

			BMessageRunner*		fTick;
			bigtime_t			fEnd;
			BStringList			fReported;
};

}


#ifndef _BT_USE_EXPLICIT_NAMESPACE
using Bluetooth::DiscoveryListener;
#endif

#endif // _DISCOVERY_LISTENER_H
