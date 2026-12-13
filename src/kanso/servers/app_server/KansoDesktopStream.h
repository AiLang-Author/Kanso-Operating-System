#ifndef KANSO_DESKTOP_STREAM_H
#define KANSO_DESKTOP_STREAM_H


#include "HwInputEventStream.h"
#include "InputProtocolEventStream.h"

#include "../../libs/hw/InputManager.h"


// Direct evdev until input_server connects on the protocol socket. Once that
// connection is up, protocol batches are the only source (input_server owns
// the devices). If the connection drops, local evdev resumes.
class KansoDesktopStream : public EventStream {
public:
								KansoDesktopStream(int screenWidth,
									int screenHeight);
	virtual						~KansoDesktopStream();

	virtual	bool				IsValid();
	virtual	void				SendQuit();
	virtual	void				UpdateScreenBounds(BRect bounds);
	virtual	bool				GetNextEvent(BMessage** _event);
	virtual	status_t			InsertEvent(BMessage* event);
	virtual	BMessage*			PeekLatestMouseMoved();

private:
			bool				DropWhileReleased(BMessage** _event);

			kanso::InputManager	fManager;
			HwInputEventStream	fHardware;
			InputProtocolEventStream
								fProtocol;
			BMessageQueue		fInserted;
			int					fQuitFd;
			bool				fQuitting;
			bool				fUsingProtocol;
};


#endif
