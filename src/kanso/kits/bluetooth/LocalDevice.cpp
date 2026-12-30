#include <bluetooth/DiscoveryAgent.h>
#include <bluetooth/LocalDevice.h>

#include <Messenger.h>

#include <bt_server.h>

#include "KitSupport.h"


namespace Bluetooth {

status_t
AskServer(BMessage& request, BMessage& reply)
{
	BMessenger server(BTSV_SIGNATURE_TYPE);
	if (!server.IsValid())
		return B_SERVER_NOT_FOUND;
	status_t status = server.SendMessage(&request, &reply, 5000000, 20000000);
	if (status != B_OK)
		return status;
	if (reply.what == 'okok')
		return B_OK;
	int32 error = B_ERROR;
	reply.FindInt32("error", &error);
	return error != B_OK ? error : B_ERROR;
}


static BMessage
State()
{
	BMessage request(BTSV_GET_STATE);
	BMessage reply;
	AskServer(request, reply);
	return reply;
}


static status_t
Set(uint32 what, const char* field, bool on)
{
	BMessage request(what);
	request.AddBool(field, on);
	BMessage reply;
	return AskServer(request, reply);
}


LocalDevice*
LocalDevice::GetLocalDevice()
{
	static LocalDevice device;
	return GetLocalDeviceCount() > 0 ? &device : NULL;
}


uint32
LocalDevice::GetLocalDeviceCount()
{
	int32 count = State().GetInt32("count", 0);
	return count > 0 ? count : 0;
}


DiscoveryAgent*
LocalDevice::GetDiscoveryAgent()
{
	static DiscoveryAgent agent;
	return &agent;
}


BString
LocalDevice::GetFriendlyName()
{
	return State().GetString("name", "");
}


status_t
LocalDevice::SetFriendlyName(const BString& name)
{
	BMessage request(BTSV_SET_NAME);
	request.AddString("name", name);
	BMessage reply;
	return AskServer(request, reply);
}


DeviceClass
LocalDevice::GetDeviceClass()
{
	BMessage state = State();
	uint8 record[3] = {
		(uint8)state.GetInt32("class0", 0),
		(uint8)state.GetInt32("class1", 0),
		(uint8)state.GetInt32("class2", 0)
	};
	return DeviceClass(record);
}


status_t
LocalDevice::SetDeviceClass(DeviceClass deviceClass)
{
	BMessage request(BTSV_SET_CLASS);
	request.AddInt32("major", deviceClass.MajorDeviceClass());
	request.AddInt32("minor", deviceClass.MinorDeviceClass());
	BMessage reply;
	return AskServer(request, reply);
}


bdaddr_t
LocalDevice::GetBluetoothAddress()
{
	return bdaddrUtils::FromString(State().GetString("address", ""));
}


bool
LocalDevice::IsPowered()
{
	return State().GetBool("powered", false);
}


status_t
LocalDevice::SetPowered(bool on)
{
	return Set(BTSV_SET_POWERED, "powered", on);
}


bool
LocalDevice::GetDiscoverable()
{
	return State().GetBool("discoverable", false);
}


status_t
LocalDevice::SetDiscoverable(bool on)
{
	return Set(BTSV_SET_DISCOVERABLE, "discoverable", on);
}

}
