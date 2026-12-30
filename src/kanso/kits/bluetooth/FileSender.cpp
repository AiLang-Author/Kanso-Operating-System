#include <bluetooth/FileSender.h>

#include <bluetooth/bdaddrUtils.h>
#include <bluetooth/RemoteDevice.h>

#include <File.h>
#include <Message.h>

#include "BluetoothSocket.h"
#include "ObexPush.h"
#include "SdpRecord.h"


namespace {

const bigtime_t kReportEvery = 250000;

}


namespace Bluetooth {

FileSender::FileSender(const BString& address, const BMessenger& target)
	:
	fAddress(address),
	fTarget(target),
	fCancel(false)
{
}


FileSender::~FileSender()
{
	Cancel();
	if (fThread.joinable())
		fThread.join();
}


status_t
FileSender::AddFile(const entry_ref& ref)
{
	if (fThread.joinable())
		return B_NOT_ALLOWED;
	BEntry entry(&ref, true);
	if (!entry.IsFile())
		return B_BAD_TYPE;
	entry_ref target;
	status_t status = entry.GetRef(&target);
	if (status == B_OK)
		fFiles.push_back(target);
	return status;
}


status_t
FileSender::Start()
{
	if (fThread.joinable())
		return B_NOT_ALLOWED;
	if (fFiles.empty())
		return B_BAD_VALUE;
	fThread = std::thread(&FileSender::_Run, this);
	return B_OK;
}


void
FileSender::Cancel()
{
	fCancel = true;
}


void
FileSender::_Run()
{
	BString text;
	int32 sent = 0;
	status_t status = _Send(&text, &sent);
	if (fCancel && status != B_OK) {
		status = B_CANCELED;
		text = "Sending was stopped.";
	}
	BMessage done(B_BLUETOOTH_SEND_DONE);
	done.AddString("address", fAddress);
	done.AddInt32("error", status);
	done.AddInt32("sent", sent);
	done.AddString("text", text);
	fTarget.SendMessage(&done);
}


status_t
FileSender::_Send(BString* text, int32* sent)
{
	BString device = RemoteDevice(fAddress).GetFriendlyName();
	bdaddr_t address = bdaddrUtils::FromString(fAddress);
	std::vector<uint8> lists;
	status_t status = QueryService(address, B_BT_SERVICE_OBJECT_PUSH, &lists);
	if (status != B_OK) {
		text->SetToFormat("Could not reach %s. Check that its Bluetooth is "
			"on.", device.String());
		return status;
	}
	uint8 channel = SdpRfcommChannel(lists);
	if (channel == 0) {
		text->SetToFormat("%s does not take files over Bluetooth.",
			device.String());
		return B_NOT_SUPPORTED;
	}
	if (fCancel)
		return B_CANCELED;
	int socket = DialRfcomm(address, channel);
	if (socket < 0) {
		text->SetToFormat("%s did not open the connection for files. If it "
			"asks to pair, accept that and send again.", device.String());
		return socket;
	}

	ObexPush push(socket, [this] { return fCancel.load(); });
	if (push.Connect() != ObexPush::kSuccess) {
		text->SetToFormat("%s did not agree to take files.", device.String());
		return B_IO_ERROR;
	}

	for (size_t i = 0; i < fFiles.size(); i++) {
		const char* name = fFiles[i].name;
		BFile file(&fFiles[i], B_READ_ONLY);
		off_t size = 0;
		status = file.InitCheck();
		if (status == B_OK)
			status = file.GetSize(&size);
		if (status != B_OK) {
			text->SetToFormat("Could not read \"%s\".", name);
			return status;
		}
		if (size > (off_t)UINT32_MAX) {
			text->SetToFormat("\"%s\" is larger than 4 GB, the most Bluetooth "
				"can send.", name);
			return B_NOT_SUPPORTED;
		}

		BMessage progress(B_BLUETOOTH_SEND_PROGRESS);
		progress.AddString("address", fAddress);
		progress.AddString("name", name);
		progress.AddInt32("index", (int32)i);
		progress.AddInt32("count", (int32)fFiles.size());
		progress.AddInt64("size", size);
		progress.AddInt64("sent", 0);
		fTarget.SendMessage(&progress);

		off_t done = 0;
		bool readFailed = false;
		bigtime_t reported = system_time();
		int response = push.Put(name, (uint32)size,
			[&](uint8* buffer, size_t room) -> ssize_t {
				// The device was told the size. Do not send a file that
				// changes on the way.
				if ((off_t)room > size - done)
					room = size - done;
				if (room == 0)
					return 0;
				ssize_t got = file.Read(buffer, room);
				if (got <= 0) {
					readFailed = true;
					return -1;
				}
				done += got;
				if (system_time() - reported >= kReportEvery) {
					reported = system_time();
					progress.ReplaceInt64("sent", done);
					fTarget.SendMessage(&progress);
				}
				return got;
			});
		if (response == ObexPush::kSuccess) {
			(*sent)++;
			continue;
		}
		if (readFailed)
			text->SetToFormat("Could not read \"%s\" to its end.", name);
		else if (response < 0)
			text->SetToFormat("The connection to %s was lost.",
				device.String());
		else if (response == 0x4f)
			text->SetToFormat("%s does not take files like \"%s\".",
				device.String(), name);
		else
			text->SetToFormat("%s refused \"%s\".", device.String(), name);
		return response < 0 ? B_IO_ERROR : B_NOT_ALLOWED;
	}
	push.Disconnect();
	return B_OK;
}

}
