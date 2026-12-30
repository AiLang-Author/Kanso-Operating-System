#include "SdpRecord.h"

#include <errno.h>
#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>


namespace {

const size_t kReplyLimit = 32 * 1024;
const int kReplyWaitMs = 6000;


// Linux 6.6 holds the socket lock while recv() waits, and the reply needs that
// lock to be delivered. So wait with poll() and never block in recv().
ssize_t
Receive(int fd, uint8* buffer, size_t size)
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	const int64 end = (int64)now.tv_sec * 1000 + now.tv_nsec / 1000000
		+ kReplyWaitMs;
	for (;;) {
		clock_gettime(CLOCK_MONOTONIC, &now);
		int64 left = end - ((int64)now.tv_sec * 1000 + now.tv_nsec / 1000000);
		if (left <= 0)
			return -1;
		struct pollfd waiting = { fd, POLLIN, 0 };
		int ready = poll(&waiting, 1, (int)left);
		if (ready == 0 || (ready < 0 && errno != EINTR))
			return -1;
		if (ready < 0)
			continue;
		ssize_t got = recv(fd, buffer, size, MSG_DONTWAIT);
		if (got >= 0 || (errno != EAGAIN && errno != EINTR))
			return got;
	}
}

}


namespace Bluetooth {

bool
Next(Span* span, Element* out)
{
	if (span->at >= span->end)
		return false;
	uint8 header = *span->at++;
	uint8 sizeIndex = header & 7;
	size_t left = span->end - span->at;
	size_t size = 0;
	if (sizeIndex < 5) {
		size = (header >> 3) == 0 ? 0 : (size_t)1 << sizeIndex;
	} else {
		size_t bytes = (size_t)1 << (sizeIndex - 5);
		if (left < bytes)
			return false;
		for (size_t i = 0; i < bytes; i++)
			size = (size << 8) | *span->at++;
		left -= bytes;
	}
	if (size > left)
		return false;
	out->type = header >> 3;
	out->data.at = span->at;
	out->data.end = span->at + size;
	span->at += size;
	return true;
}


uint32
Value(const Element& element)
{
	uint32 value = 0;
	for (const uint8* p = element.data.at; p < element.data.end; p++)
		value = (value << 8) | *p;
	return value;
}


bool
Attribute(Span record, uint16 wanted, Element* out)
{
	Element id;
	while (Next(&record, &id) && Next(&record, out)) {
		if (id.type == kSdpUnsigned && Value(id) == wanted)
			return true;
	}
	return false;
}


uint32
Unsigned(Span record, uint16 wanted, uint32 fallback)
{
	Element value;
	if (Attribute(record, wanted, &value) && value.type == kSdpUnsigned)
		return Value(value);
	return fallback;
}


bool
FirstRecord(const std::vector<uint8>& lists, Span* record)
{
	Span all = { lists.data(), lists.data() + lists.size() };
	Element outer;
	Element first;
	if (!Next(&all, &outer) || outer.type != kSdpSequence
		|| !Next(&outer.data, &first) || first.type != kSdpSequence)
		return false;
	*record = first.data;
	return record->at < record->end;
}


bool
SdpQuery(int fd, uint16 service, std::vector<uint8>* lists)
{
	lists->clear();
	uint8 state[17] = { 0 };
	for (uint16 transaction = 1; transaction < 256; transaction++) {
		// ServiceSearchAttributeRequest for every attribute of one UUID.
		uint8 packet[40] = {
			0x06, 0, (uint8)transaction, 0, 0,
			0x35, 0x03, 0x19, (uint8)(service >> 8), (uint8)service,
			0xff, 0xff,
			0x35, 0x05, 0x0a, 0x00, 0x00, 0xff, 0xff
		};
		size_t size = 19;
		memcpy(packet + size, state, (size_t)state[0] + 1);
		size += (size_t)state[0] + 1;
		packet[4] = (uint8)(size - 5);
		if (send(fd, packet, size, MSG_NOSIGNAL) != (ssize_t)size)
			return false;

		uint8 reply[4096];
		ssize_t got = Receive(fd, reply, sizeof(reply));
		if (got < 8 || reply[0] != 0x07 || reply[2] != packet[2])
			return false;
		size_t count = ((size_t)reply[5] << 8) | reply[6];
		if (7 + count + 1 > (size_t)got
			|| lists->size() + count > kReplyLimit)
			return false;
		lists->insert(lists->end(), reply + 7, reply + 7 + count);
		uint8 stateSize = reply[7 + count];
		if (stateSize == 0)
			return true;
		if (stateSize > 16 || 7 + count + 1 + stateSize > (size_t)got)
			return false;
		memcpy(state, reply + 7 + count, (size_t)stateSize + 1);
	}
	return false;
}


bool
SdpHasRecord(const std::vector<uint8>& lists)
{
	Span record;
	return FirstRecord(lists, &record);
}


uint8
SdpRfcommChannel(const std::vector<uint8>& lists)
{
	Span record;
	Element stack;
	if (!FirstRecord(lists, &record) || !Attribute(record, 0x0004, &stack)
		|| stack.type != kSdpSequence)
		return 0;
	Element layer;
	while (Next(&stack.data, &layer)) {
		Element id;
		Element channel;
		if (layer.type == kSdpSequence && Next(&layer.data, &id)
			&& id.type == kSdpUuid && Value(id) == 0x0003
			&& Next(&layer.data, &channel) && channel.type == kSdpUnsigned
			&& Value(channel) >= 1 && Value(channel) <= 30)
			return (uint8)Value(channel);
	}
	return 0;
}

}
