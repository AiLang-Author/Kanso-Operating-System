/*
 * Distributed under the terms of the MIT License.
 */
#ifndef _BLUETOOTH_FILE_SENDER_H
#define _BLUETOOTH_FILE_SENDER_H

#include <Entry.h>
#include <Messenger.h>
#include <String.h>

#include <atomic>
#include <thread>
#include <vector>


// Both messages carry the "address" of the device.
enum {
	// "name", int32 "index" and "count", int64 "sent" and "size"
	B_BLUETOOTH_SEND_PROGRESS	= '_BSP',
	// int32 "error" (B_CANCELED after Cancel()), int32 "sent" (whole files),
	// "text", a sentence for the person when error is not B_OK
	B_BLUETOOTH_SEND_DONE		= '_BSD'
};


namespace Bluetooth {

// Sends files to a paired phone or computer. It runs in its own thread with
// the rights of the program that uses it, and reports to the target.
class FileSender {
public:
								FileSender(const BString& address,
									const BMessenger& target);
	// Cancels a transfer that is still running and waits for it to stop.
								~FileSender();

			status_t			AddFile(const entry_ref& ref);
			status_t			Start();
			void				Cancel();

private:
								FileSender(const FileSender&);
			FileSender&			operator=(const FileSender&);

			void				_Run();
			status_t			_Send(BString* text, int32* sent);

			BString				fAddress;
			BMessenger			fTarget;
			std::vector<entry_ref> fFiles;
			std::thread			fThread;
			std::atomic<bool>	fCancel;
};

}


#ifndef _BT_USE_EXPLICIT_NAMESPACE
using Bluetooth::FileSender;
#endif

#endif // _BLUETOOTH_FILE_SENDER_H
