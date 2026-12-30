#include <bluetooth/RemoteDevice.h>

#include <unistd.h>

#include <bt_server.h>

#include "BluetoothSocket.h"
#include "KitSupport.h"
#include "SdpRecord.h"


namespace Bluetooth {

RemoteDevice::RemoteDevice(const BString& address)
	:
	fType(0),
	fPaired(false),
	fInput(false),
	fState(DISCONNECTED)
{
	fBdaddr = bdaddrUtils::FromString(address);
	Update();
}


RemoteDevice::RemoteDevice(const bdaddr_t& address)
	:
	fType(0),
	fPaired(false),
	fInput(false),
	fState(DISCONNECTED)
{
	fBdaddr = address;
	Update();
}


RemoteDevice::~RemoteDevice()
{
}


status_t
RemoteDevice::GetRemoteDevices(RemoteDevicesList& list)
{
	list.MakeEmpty();
	BMessage request(BTSV_GET_STATE);
	BMessage state;
	status_t status = AskServer(request, state);
	if (status != B_OK)
		return status;
	BString address;
	for (int32 i = 0; state.FindString("device_address", i, &address) == B_OK;
			i++) {
		RemoteDevice* device = new RemoteDevice(bdaddrUtils::NullAddress());
		device->_SetTo(state, i);
		list.AddItem(device);
	}
	return B_OK;
}


status_t
RemoteDevice::Update()
{
	if (bdaddrUtils::Compare(fBdaddr, bdaddrUtils::NullAddress()))
		return B_BAD_VALUE;
	BMessage request(BTSV_GET_STATE);
	BMessage state;
	status_t status = AskServer(request, state);
	if (status != B_OK)
		return status;
	BString address;
	for (int32 i = 0; state.FindString("device_address", i, &address) == B_OK;
			i++) {
		if (bdaddrUtils::Compare(bdaddrUtils::FromString(address), fBdaddr)) {
			_SetTo(state, i);
			return B_OK;
		}
	}
	fPaired = false;
	fState = DISCONNECTED;
	return B_NAME_NOT_FOUND;
}


bool
RemoteDevice::_SetTo(const BMessage& state, int32 index)
{
	BString address;
	if (state.FindString("device_address", index, &address) != B_OK)
		return false;
	fBdaddr = bdaddrUtils::FromString(address);
	fName = state.GetString("device_name", index, "");
	fType = state.GetInt32("device_type", index, 0);
	fPaired = state.GetBool("device_paired", index, false);
	fInput = state.GetBool("device_input", index, false);
	fState = state.GetBool("device_connected", index, false)
		? CONNECTED : DISCONNECTED;
	uint32 record = (uint32)state.GetInt32("device_class", index, 0);
	uint8 bytes[3] = {
		(uint8)record, (uint8)(record >> 8), (uint8)(record >> 16)
	};
	fDeviceClass.SetRecord(bytes);
	return true;
}


BString
RemoteDevice::GetFriendlyName()
{
	return fName.IsEmpty() ? bdaddrUtils::ToString(fBdaddr) : fName;
}


DeviceClass
RemoteDevice::GetDeviceClass()
{
	return fDeviceClass;
}


bdaddr_t
RemoteDevice::GetBluetoothAddress()
{
	return fBdaddr;
}


bool
RemoteDevice::Equals(const RemoteDevice* other) const
{
	return other != NULL && bdaddrUtils::Compare(fBdaddr, other->fBdaddr);
}


status_t
RemoteDevice::_Request(uint32 what)
{
	BMessage request(what);
	request.AddString("address", bdaddrUtils::ToString(fBdaddr));
	request.AddInt32("type", fType);
	BMessage reply;
	return AskServer(request, reply);
}


status_t
RemoteDevice::Authenticate()
{
	return _Request(BTSV_PAIR);
}


status_t
RemoteDevice::Connect()
{
	return _Request(BTSV_CONNECT);
}


status_t
RemoteDevice::Disconnect(bool removeDevice)
{
	return _Request(removeDevice ? BTSV_UNPAIR : BTSV_DISCONNECT);
}


status_t
RemoteDevice::HasService(uint16 service, bool* _has)
{
	std::vector<uint8> lists;
	status_t status = QueryService(fBdaddr, service, &lists);
	if (status == B_OK)
		*_has = SdpHasRecord(lists);
	return status;
}

}
