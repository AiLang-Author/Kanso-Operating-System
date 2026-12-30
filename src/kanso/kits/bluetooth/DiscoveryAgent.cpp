#include <bluetooth/DiscoveryAgent.h>

#include <MessageRunner.h>

#include <bt_server.h>

#include "KitSupport.h"


namespace {

const uint32 kStarted = '_BIs';
const uint32 kTick = '_BIt';
const uint32 kCancel = '_BIc';

}


namespace Bluetooth {

status_t
DiscoveryAgent::StartInquiry(DiscoveryListener* listener, bigtime_t duration)
{
	if (listener == NULL || duration <= 0)
		return B_BAD_VALUE;
	BMessage request(BTSV_START_INQUIRY);
	BMessage reply;
	status_t status = AskServer(request, reply);
	if (listener->Thread() < 0)
		listener->Run();
	BMessage started(kStarted);
	started.AddInt32("status", status);
	started.AddInt64("duration", duration);
	listener->PostMessage(&started);
	return status;
}


status_t
DiscoveryAgent::CancelInquiry(DiscoveryListener* listener)
{
	BMessage request(BTSV_STOP_INQUIRY);
	BMessage reply;
	status_t status = AskServer(request, reply);
	if (listener != NULL)
		listener->PostMessage(kCancel);
	return status;
}


DiscoveryListener::DiscoveryListener()
	:
	BLooper("bluetooth search"),
	fTick(NULL),
	fEnd(0)
{
}


DiscoveryListener::~DiscoveryListener()
{
	delete fTick;
}


void
DiscoveryListener::DeviceDiscovered(RemoteDevice*, DeviceClass)
{
}


void
DiscoveryListener::InquiryStarted(status_t)
{
}


void
DiscoveryListener::InquiryCompleted(int)
{
}


void
DiscoveryListener::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kStarted:
		{
			status_t status = message->GetInt32("status", B_ERROR);
			InquiryStarted(status);
			if (status != B_OK) {
				_Finish(BT_INQUIRY_ERROR);
				break;
			}
			fReported.MakeEmpty();
			fEnd = system_time() + message->GetInt64("duration", 0);
			delete fTick;
			BMessage tick(kTick);
			fTick = new BMessageRunner(BMessenger(this), &tick, 1000000);
			break;
		}
		case kTick:
			// One can still be queued when the search is over.
			if (fTick != NULL)
				_Report(false);
			break;
		case kCancel:
			if (fTick != NULL)
				_Finish(BT_INQUIRY_TERMINATED);
			break;
		default:
			BLooper::MessageReceived(message);
			break;
	}
}


void
DiscoveryListener::_Report(bool last)
{
	BMessage request(BTSV_GET_STATE);
	BMessage state;
	if (AskServer(request, state) != B_OK) {
		_Finish(BT_INQUIRY_ERROR);
		return;
	}
	bool timeUp = system_time() >= fEnd;
	bool over = last || timeUp || !state.GetBool("discovering", false);
	BString address;
	for (int32 i = 0; state.FindString("device_address", i, &address) == B_OK;
			i++) {
		if (fReported.HasString(address)
			|| state.GetBool("device_paired", i, false)
			|| (!over && state.GetString("device_name", i, "")[0] == '\0'))
			continue;
		fReported.Add(address);
		RemoteDevice device(bdaddrUtils::NullAddress());
		device._SetTo(state, i);
		DeviceDiscovered(&device, device.GetDeviceClass());
	}
	if (over) {
		if (timeUp) {
			BMessage stop(BTSV_STOP_INQUIRY);
			BMessage reply;
			AskServer(stop, reply);
		}
		_Finish(BT_INQUIRY_COMPLETED);
	}
}


void
DiscoveryListener::_Finish(int type)
{
	delete fTick;
	fTick = NULL;
	InquiryCompleted(type);
}

}
