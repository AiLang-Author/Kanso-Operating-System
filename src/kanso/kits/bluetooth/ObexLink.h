#ifndef KANSO_OBEX_LINK_H
#define KANSO_OBEX_LINK_H

#include <SupportDefs.h>

#include <functional>

struct obex;
struct obex_object;

namespace Bluetooth {

// openobex on a connected socket. ObexPush and ObexReceiver add the client
// and the server on top.
class ObexLink {
public:
	// Takes the socket. The calls give up soon after canceled() is true.
								ObexLink(int socket,
									std::function<bool()> canceled);
	virtual						~ObexLink();

			// The callbacks of openobex.
	virtual	void				Event(struct obex_object* object, int command,
									int event, int response) = 0;
			int					Write(const uint8* data, int size);
			int					Read(uint8* data, int size);
			int					WaitInput(int seconds);

protected:
			int					fSocket;
			struct obex*		fObex;
			std::function<bool()> fCanceled;
			bool				fBroken;

private:
								ObexLink(const ObexLink&);
			ObexLink&			operator=(const ObexLink&);
};

}

#endif
