#include "ObexPush.h"

#include <openobex/obex.h>


namespace {

const size_t kChunk = 16 * 1024;
const int kAnswerSeconds = 30;
// The person may have to accept the file on the other device first.
const int kAcceptSeconds = 120;

}


namespace Bluetooth {

std::vector<uint8>
ObexName(const std::string& name)
{
	std::vector<uint8> out;
	auto put = [&out](uint32 unit) {
		out.push_back((uint8)(unit >> 8));
		out.push_back((uint8)unit);
	};
	for (size_t i = 0; i < name.size();) {
		uint8 lead = (uint8)name[i];
		int more = lead < 0x80 ? 0 : (lead & 0xe0) == 0xc0 ? 1
			: (lead & 0xf0) == 0xe0 ? 2 : (lead & 0xf8) == 0xf0 ? 3 : -1;
		uint32 code = more <= 0 ? lead : lead & (0x3f >> more);
		bool valid = more >= 0 && i + more < name.size();
		for (int j = 1; valid && j <= more; j++) {
			uint8 next = (uint8)name[i + j];
			valid = (next & 0xc0) == 0x80;
			code = (code << 6) | (next & 0x3f);
		}
		if (!valid || code > 0x10ffff) {
			code = '_';
			more = 0;
		}
		if (code >= 0x10000) {
			code -= 0x10000;
			put(0xd800 | (code >> 10));
			put(0xdc00 | (code & 0x3ff));
		} else
			put(code);
		i += more + 1;
	}
	put(0);
	return out;
}


ObexPush::ObexPush(int socket, std::function<bool()> canceled)
	:
	ObexLink(socket, canceled),
	fDone(false),
	fResponse(-1)
{
}


int
ObexPush::Connect()
{
	if (fObex == NULL)
		return -1;
	return _Run(OBEX_ObjectNew(fObex, OBEX_CMD_CONNECT), kAnswerSeconds);
}


void
ObexPush::Disconnect()
{
	if (fObex != NULL && !fBroken)
		_Run(OBEX_ObjectNew(fObex, OBEX_CMD_DISCONNECT), 5);
}


int
ObexPush::Put(const std::string& name, uint32 size,
	std::function<ssize_t(uint8*, size_t)> read)
{
	obex_object_t* object
		= fObex != NULL ? OBEX_ObjectNew(fObex, OBEX_CMD_PUT) : NULL;
	if (object == NULL)
		return -1;
	std::vector<uint8> wide = ObexName(name);
	obex_headerdata_t value;
	value.bs = wide.data();
	bool ok = OBEX_ObjectAddHeader(fObex, object, OBEX_HDR_NAME, value,
		wide.size(), 0) >= 0;
	value.bq4 = size;
	ok = ok && OBEX_ObjectAddHeader(fObex, object, OBEX_HDR_LENGTH, value, 4,
		0) >= 0;
	value.bs = NULL;
	ok = ok && OBEX_ObjectAddHeader(fObex, object, OBEX_HDR_BODY, value, 0,
		OBEX_FL_STREAM_START) >= 0;
	if (!ok) {
		OBEX_ObjectDelete(fObex, object);
		return -1;
	}
	fRead = read;
	int response = _Run(object, kAcceptSeconds);
	fRead = nullptr;
	return response;
}


// Runs one request to its answer. The limit is for each wait, not in total.
int
ObexPush::_Run(obex_object_t* object, int seconds)
{
	if (object == NULL)
		return -1;
	fDone = false;
	fResponse = -1;
	if (fBroken || OBEX_Request(fObex, object) < 0) {
		OBEX_ObjectDelete(fObex, object);
		return -1;
	}
	int waited = 0;
	while (!fDone && !fBroken && !fCanceled()) {
		int result = OBEX_HandleInput(fObex, 1);
		if (result < 0)
			fBroken = true;
		else if (result > 0)
			waited = 0;
		else if (++waited >= seconds)
			fBroken = true;
	}
	if (!fDone)
		fBroken = true;
	return fDone ? fResponse : -1;
}


void
ObexPush::Event(obex_object_t* object, int, int event, int response)
{
	switch (event) {
		case OBEX_EV_REQDONE:
			fDone = true;
			fResponse = response;
			break;
		case OBEX_EV_LINKERR:
		case OBEX_EV_PARSEERR:
			fBroken = true;
			break;
		case OBEX_EV_STREAMEMPTY:
		{
			fChunk.resize(kChunk);
			ssize_t got = fRead ? fRead(fChunk.data(), fChunk.size()) : -1;
			if (got < 0) {
				fBroken = true;
				got = 0;
			}
			obex_headerdata_t value;
			value.bs = fChunk.data();
			OBEX_ObjectAddHeader(fObex, object, OBEX_HDR_BODY, value,
				(uint32)got,
				got > 0 ? OBEX_FL_STREAM_DATA : OBEX_FL_STREAM_DATAEND);
			break;
		}
		default:
			break;
	}
}

}
