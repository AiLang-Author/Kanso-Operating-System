#ifndef KANSO_OBEX_RECEIVER_H
#define KANSO_OBEX_RECEIVER_H

#include <string>

#include "ObexLink.h"

namespace Bluetooth {

// Where received files go. The name comes from the other device; it is one
// that is safe to use for a file, and never empty.
class ObexSink {
public:
	virtual						~ObexSink() {}
	// size is 0 when the device did not say. False refuses the file.
	virtual	bool				Begin(const std::string& name, uint32 size) = 0;
	// False stops the transfer, as when the disk is full.
	virtual	bool				Write(const uint8* data, size_t size) = 0;
	// Follows every Begin() that was not refused. False when it could not be
	// kept, so that the device does not report success.
	virtual	bool				End(bool whole) = 0;
};


// The object push server: takes files.
class ObexReceiver : public ObexLink {
public:
								ObexReceiver(int socket, ObexSink* sink,
									std::function<bool()> canceled);

			// Returns when the device hangs up or goes quiet.
			void				Run();

	virtual	void				Event(struct obex_object* object, int command,
									int event, int response);

private:
			void				_ReadHeaders(struct obex_object* object);
			bool				_Begin();
			bool				_Finish(bool whole);

			ObexSink*			fSink;
			std::string			fName;
			uint32				fSize;
			uint64				fGot;
			bool				fOpen;
			bool				fRefused;
};

// The name to give a file that a device calls this. Big-endian UTF-16.
std::string SafeFileName(const uint8* name, size_t size);
// The same for UTF-8.
std::string SafeFileName(std::string name);

}

#endif
