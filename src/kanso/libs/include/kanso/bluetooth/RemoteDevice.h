/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _REMOTE_DEVICE_H
#define _REMOTE_DEVICE_H

#include <bluetooth/BluetoothDevice.h>

#include <ObjectList.h>


class BMessage;


// Services a device can offer, for RemoteDevice::HasService().
enum {
	B_BT_SERVICE_OBJECT_PUSH		= 0x1105,	// takes files
	B_BT_SERVICE_AUDIO_SOURCE		= 0x110a,
	B_BT_SERVICE_AUDIO_SINK			= 0x110b,
	B_BT_SERVICE_INTERNET			= 0x1116,	// shares its connection
	B_BT_SERVICE_HANDS_FREE_PHONE	= 0x111f,
	B_BT_SERVICE_INPUT				= 0x1124,
	B_BT_SERVICE_PHONE_BOOK			= 0x112f
};


namespace Bluetooth {

class RemoteDevice;
typedef BObjectList<RemoteDevice, true> RemoteDevicesList;


// A device this PC is paired with or has just found. The state is the one
// at the time the object was made. Update() reads it again.
class RemoteDevice : public BluetoothDevice {
public:
	enum ConnectionState {
		CONNECTED,
		CONNECTING,
		DISCONNECTED
	};

	explicit					RemoteDevice(const BString& address);
	explicit					RemoteDevice(const bdaddr_t& address);
	virtual						~RemoteDevice();

	// Every device bluetooth_server knows. The list owns the objects.
	static	status_t			GetRemoteDevices(RemoteDevicesList& list);

			status_t			Update();

	// The address when the device has not told its name.
	virtual	BString				GetFriendlyName();
	virtual	DeviceClass			GetDeviceClass();
	virtual	bdaddr_t			GetBluetoothAddress();
			bool				Equals(const RemoteDevice* other) const;

			bool				IsTrustedDevice() const { return fPaired; }
									// paired
			bool				IsInputDevice() const { return fInput; }
			ConnectionState		GetConnectionState() const { return fState; }

	// These return once the request is on its way. Pairing can need the
	// person's answer, which the Bluetooth preferences ask for.
			status_t			Authenticate();
			status_t			Connect();
			status_t			Disconnect(bool removeDevice = false);

	// Asks the device itself. This can take several seconds, so do not call
	// it in a window's thread. An error means the device was not reached.
			status_t			HasService(uint16 service, bool* _has);

private:
	friend class DiscoveryListener;

			bool				_SetTo(const BMessage& state, int32 index);
			status_t			_Request(uint32 what);

			BString				fName;
			int32				fType;
			bool				fPaired;
			bool				fInput;
			ConnectionState		fState;
};

}


#ifndef _BT_USE_EXPLICIT_NAMESPACE
using Bluetooth::RemoteDevice;
using Bluetooth::RemoteDevicesList;
#endif

#endif // _REMOTE_DEVICE_H
