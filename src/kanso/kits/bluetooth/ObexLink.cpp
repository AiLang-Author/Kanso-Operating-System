#include "ObexLink.h"

#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <unistd.h>

#include <openobex/obex.h>


namespace {

const uint16 kMtu = 32767;
const int kStallSeconds = 30;


Bluetooth::ObexLink*
Self(void* data)
{
	return static_cast<Bluetooth::ObexLink*>(data);
}


void
OnEvent(obex_t* handle, obex_object_t* object, int, int event, int command,
	int response)
{
	Self(OBEX_GetUserData(handle))->Event(object, command, event,
		response);
}


int
OnConnect(obex_t*, void*)
{
	return 0;
}


int
OnWrite(obex_t*, void* data, uint8_t* buffer, int size)
{
	return Self(data)->Write(buffer, size);
}


int
OnRead(obex_t*, void* data, uint8_t* buffer, int size)
{
	return Self(data)->Read(buffer, size);
}


int
OnInput(obex_t*, void* data, int seconds)
{
	return Self(data)->WaitInput(seconds);
}

}


namespace Bluetooth {

ObexLink::ObexLink(int socket, std::function<bool()> canceled)
	:
	fSocket(socket),
	fObex(OBEX_Init(OBEX_TRANS_CUSTOM, OnEvent, 0)),
	fCanceled(canceled),
	fBroken(false)
{
	obex_ctrans_t transport = {};
	transport.connect = OnConnect;
	transport.disconnect = OnConnect;
	transport.write = OnWrite;
	transport.read = OnRead;
	transport.handleinput = OnInput;
	transport.customdata = this;
	if (fObex == NULL)
		return;
	OBEX_SetUserData(fObex, this);
	if (OBEX_RegisterCTransport(fObex, &transport) < 0
		|| OBEX_SetTransportMTU(fObex, kMtu, kMtu) < 0
		|| OBEX_TransportConnect(fObex, NULL, 0) < 0) {
		OBEX_Cleanup(fObex);
		fObex = NULL;
	}
}


ObexLink::~ObexLink()
{
	if (fObex != NULL)
		OBEX_Cleanup(fObex);
	close(fSocket);
}


int
ObexLink::Write(const uint8* data, int size)
{
	int sent = 0;
	int waited = 0;
	while (sent < size) {
		if (fBroken || fCanceled())
			return -1;
		struct pollfd ready = { fSocket, POLLOUT, 0 };
		int count = poll(&ready, 1, 1000);
		if (count == 0 && ++waited >= kStallSeconds)
			return -1;
		if (count <= 0)
			continue;
		ssize_t wrote = send(fSocket, data + sent, size - sent,
			MSG_NOSIGNAL | MSG_DONTWAIT);
		if (wrote > 0) {
			sent += wrote;
			waited = 0;
		} else if (errno != EAGAIN && errno != EINTR)
			return -1;
	}
	return sent;
}


int
ObexLink::WaitInput(int seconds)
{
	if (fBroken)
		return -1;
	struct pollfd ready = { fSocket, POLLIN, 0 };
	int count = poll(&ready, 1, seconds * 1000);
	return count < 0 && errno == EINTR ? 0 : count;
}


int
ObexLink::Read(uint8* data, int size)
{
	ssize_t got = recv(fSocket, data, size, MSG_DONTWAIT);
	if (got > 0)
		return got;
	if (got < 0 && (errno == EAGAIN || errno == EINTR))
		return 0;
	fBroken = true;
	return -1;
}

}
