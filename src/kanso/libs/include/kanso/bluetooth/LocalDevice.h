/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _LOCAL_DEVICE_H
#define _LOCAL_DEVICE_H

#include <bluetooth/BluetoothDevice.h>


namespace Bluetooth {

class DiscoveryAgent;

// This PC's Bluetooth adapter. Every call asks bluetooth_server, so the
// answer is current, and what is set here is what the next boot restores.
class LocalDevice : public BluetoothDevice {
public:
	// NULL without an adapter. The kit owns the object.
	static	LocalDevice*		GetLocalDevice();
	static	uint32				GetLocalDeviceCount();

			DiscoveryAgent*		GetDiscoveryAgent();

	virtual	BString				GetFriendlyName();
			status_t			SetFriendlyName(const BString& name);
	virtual	DeviceClass			GetDeviceClass();
			status_t			SetDeviceClass(DeviceClass deviceClass);
	virtual	bdaddr_t			GetBluetoothAddress();

			bool				IsPowered();
			status_t			SetPowered(bool on);
			// Whether devices that are not paired can find this PC.
			bool				GetDiscoverable();
			status_t			SetDiscoverable(bool on);

private:
								LocalDevice() {}
								LocalDevice(const LocalDevice&);
			LocalDevice&		operator=(const LocalDevice&);
};

}


#ifndef _BT_USE_EXPLICIT_NAMESPACE
using Bluetooth::LocalDevice;
#endif

#endif // _LOCAL_DEVICE_H
