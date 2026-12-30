#include "ObexReceiver.h"

#include <openobex/obex.h>


namespace {

const int kQuietSeconds = 60;
const size_t kLongestName = 200;

}


namespace Bluetooth {

std::string
SafeFileName(const uint8* name, size_t size)
{
	std::string out;
	for (size_t i = 0; i + 1 < size; i += 2) {
		uint32 code = name[i] << 8 | name[i + 1];
		if (code == 0)
			break;
		if (code >= 0xd800 && code < 0xdc00 && i + 3 < size
			&& (name[i + 2] & 0xfc) == 0xdc) {
			code = 0x10000 + ((code & 0x3ff) << 10)
				+ ((name[i + 2] & 3) << 8 | name[i + 3]);
			i += 2;
		} else if (code >= 0xd800 && code < 0xe000)
			code = '_';
		if (code == '/' || code == '\\') {
			// Some devices send a whole path.
			out.clear();
			continue;
		}
		if (code < 0x80)
			out += (char)code;
		else if (code < 0x800) {
			out += (char)(0xc0 | code >> 6);
			out += (char)(0x80 | (code & 0x3f));
		} else if (code < 0x10000) {
			out += (char)(0xe0 | code >> 12);
			out += (char)(0x80 | (code >> 6 & 0x3f));
			out += (char)(0x80 | (code & 0x3f));
		} else {
			out += (char)(0xf0 | code >> 18);
			out += (char)(0x80 | (code >> 12 & 0x3f));
			out += (char)(0x80 | (code >> 6 & 0x3f));
			out += (char)(0x80 | (code & 0x3f));
		}
	}
	return SafeFileName(out);
}


std::string
SafeFileName(std::string out)
{
	for (char& c : out) {
		if ((uint8)c < 0x20 || c == 0x7f || c == '/')
			c = '_';
	}
	// Not hidden, and not "." or "..".
	size_t start = out.find_first_not_of(". ");
	out.erase(0, start == std::string::npos ? out.size() : start);
	if (out.size() > kLongestName) {
		size_t dot = out.rfind('.');
		std::string end = dot != std::string::npos && out.size() - dot <= 12
			? out.substr(dot) : "";
		size_t keep = kLongestName - end.size();
		while (keep > 0 && ((uint8)out[keep] & 0xc0) == 0x80)
			keep--;
		out = out.substr(0, keep) + end;
	}
	return out.empty() ? "Received file" : out;
}


ObexReceiver::ObexReceiver(int socket, ObexSink* sink,
	std::function<bool()> canceled)
	:
	ObexLink(socket, canceled),
	fSink(sink),
	fSize(0),
	fGot(0),
	fOpen(false),
	fRefused(false)
{
}


void
ObexReceiver::Run()
{
	int quiet = 0;
	while (fObex != NULL && !fBroken && !fCanceled()) {
		int result = OBEX_HandleInput(fObex, 1);
		if (result < 0 || (result == 0 && ++quiet >= kQuietSeconds))
			break;
		if (result > 0)
			quiet = 0;
	}
	_Finish(false);
}


void
ObexReceiver::Event(obex_object_t* object, int command, int event, int)
{
	switch (event) {
		case OBEX_EV_REQHINT:
			fName.clear();
			fSize = 0;
			fGot = 0;
			fRefused = false;
			if (command == OBEX_CMD_PUT) {
				OBEX_ObjectReadStream(fObex, object, NULL);
				OBEX_ObjectSetRsp(object, OBEX_RSP_CONTINUE, OBEX_RSP_SUCCESS);
			} else if (command == OBEX_CMD_CONNECT
				|| command == OBEX_CMD_DISCONNECT) {
				OBEX_ObjectSetRsp(object, OBEX_RSP_SUCCESS, OBEX_RSP_SUCCESS);
			} else {
				OBEX_ObjectSetRsp(object, OBEX_RSP_NOT_IMPLEMENTED,
					OBEX_RSP_NOT_IMPLEMENTED);
			}
			break;
		case OBEX_EV_REQCHECK:
			if (command == OBEX_CMD_PUT)
				_ReadHeaders(object);
			break;
		case OBEX_EV_STREAMAVAIL:
		{
			const uint8* data = NULL;
			int size = OBEX_ObjectReadStream(fObex, object, &data);
			if (size <= 0 || fRefused)
				break;
			if (!fOpen && fName.empty())
				_ReadHeaders(object);
			if (!_Begin()) {
				fRefused = true;
				OBEX_ObjectSetRsp(object, OBEX_RSP_FORBIDDEN,
					OBEX_RSP_FORBIDDEN);
			} else if (!fSink->Write(data, size)) {
				fRefused = true;
				_Finish(false);
				OBEX_ObjectSetRsp(object, OBEX_RSP_DATABASE_FULL,
					OBEX_RSP_DATABASE_FULL);
			} else
				fGot += size;
			break;
		}
		case OBEX_EV_REQ:
			if (command != OBEX_CMD_PUT || fRefused)
				break;
			if (!fOpen && fName.empty())
				_ReadHeaders(object);
			// An empty file has no data that would have opened it.
			if (!_Begin() || !_Finish(fSize == 0 || fGot >= fSize)) {
				OBEX_ObjectSetRsp(object, OBEX_RSP_FORBIDDEN,
					OBEX_RSP_FORBIDDEN);
			}
			break;
		case OBEX_EV_LINKERR:
		case OBEX_EV_PARSEERR:
			fBroken = true;
			_Finish(false);
			break;
		case OBEX_EV_ABORT:
			_Finish(false);
			break;
		default:
			break;
	}
}


void
ObexReceiver::_ReadHeaders(obex_object_t* object)
{
	uint8_t id;
	obex_headerdata_t value;
	uint32_t size;
	while (OBEX_ObjectGetNextHeader(fObex, object, &id, &value, &size) > 0) {
		if (id == OBEX_HDR_NAME)
			fName = SafeFileName(value.bs, size);
		else if (id == OBEX_HDR_LENGTH)
			fSize = value.bq4;
	}
}


bool
ObexReceiver::_Begin()
{
	if (fOpen)
		return true;
	fOpen = fSink->Begin(fName.empty() ? SafeFileName(NULL, 0) : fName, fSize);
	return fOpen;
}


bool
ObexReceiver::_Finish(bool whole)
{
	if (!fOpen)
		return false;
	fOpen = false;
	return fSink->End(whole) && whole;
}

}
