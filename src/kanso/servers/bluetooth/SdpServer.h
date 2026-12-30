#ifndef KANSO_SDP_SERVER_H
#define KANSO_SDP_SERVER_H

#include <SupportDefs.h>

#include <vector>

// Tells other devices what this PC offers: it takes files and
// plays sound. Only root may
// listen for these questions, so it is here and not in the session.
class SdpServer {
public:
			void				Start();

private:
	static	void				Serve();
};

// The answer to one request, at most room bytes long. Empty when the bytes
// are not a request.
std::vector<uint8> SdpAnswer(const uint8* request, size_t size, size_t room);

#endif
