#include "SdpServer.h"

#include <poll.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include <algorithm>
#include <thread>

#include <bt_server.h>

#include "HidHost.h"
#include "SdpRecord.h"

using namespace Bluetooth;


namespace {

typedef std::vector<uint8> Bytes;

const uint32 kFilesHandle = 0x00010001;
const uint32 kSoundHandle = 0x00010002;
const uint8 kErrorHandle = 0x02;
const uint8 kErrorSyntax = 0x03;
const uint8 kErrorContinuation = 0x05;
// The smallest packet every device can take is far below this; phones
// allow 1024. More goes in further parts.
const size_t kPacketRoom = 512;
const nfds_t kClientCap = 8;

struct Entry {
	uint16			id;
	Bytes			value;
};

struct Record {
	uint32			handle;
	// Every service and protocol a device can look for it by.
	std::vector<uint16> uuids;
	// In the order of the attribute numbers.
	std::vector<Entry> entries;
};


Bytes
Join(std::initializer_list<Bytes> parts)
{
	Bytes all;
	for (const Bytes& part : parts)
		all.insert(all.end(), part.begin(), part.end());
	return all;
}


Bytes
Sequence(const Bytes& inner)
{
	Bytes out;
	if (inner.size() < 256)
		out = { 0x35, (uint8)inner.size() };
	else
		out = { 0x36, (uint8)(inner.size() >> 8), (uint8)inner.size() };
	out.insert(out.end(), inner.begin(), inner.end());
	return out;
}


Bytes U8(uint8 v) { return { 0x08, v }; }
Bytes U16(uint16 v) { return { 0x09, (uint8)(v >> 8), (uint8)v }; }
Bytes U32(uint32 v)
{
	return { 0x0a, (uint8)(v >> 24), (uint8)(v >> 16), (uint8)(v >> 8),
		(uint8)v };
}
Bytes Uuid(uint16 v) { return { 0x19, (uint8)(v >> 8), (uint8)v }; }


Bytes
Text(const char* text)
{
	Bytes out = { 0x25, (uint8)strlen(text) };
	out.insert(out.end(), text, text + strlen(text));
	return out;
}


const std::vector<Record>&
Records()
{
	// Object push.
	static const std::vector<Entry> files = {
		{ 0x0000, U32(kFilesHandle) },
		{ 0x0001, Sequence(Uuid(0x1105)) },
		{ 0x0004, Sequence(Join({
			Sequence(Uuid(0x0100)),
			Sequence(Join({ Uuid(0x0003), U8(BT_FILES_CHANNEL) })),
			Sequence(Uuid(0x0008)) })) },
		{ 0x0005, Sequence(Uuid(0x1002)) },
		{ 0x0006, Sequence(Join({ U16(0x656e), U16(0x006a), U16(0x0100) })) },
		{ 0x0009, Sequence(Sequence(Join({ Uuid(0x1105), U16(0x0100) }))) },
		{ 0x0100, Text("Files") },
		// Every kind of file.
		{ 0x0303, Sequence(U8(0xff)) }
	};
	// Plays sound to a speaker or headset, over AVDTP 1.3. Some headsets
	// only call a PC that says so.
	static const std::vector<Entry> sound = {
		{ 0x0000, U32(kSoundHandle) },
		{ 0x0001, Sequence(Uuid(0x110a)) },
		{ 0x0004, Sequence(Join({
			Sequence(Join({ Uuid(0x0100), U16(25) })),
			Sequence(Join({ Uuid(0x0019), U16(0x0103) })) })) },
		{ 0x0005, Sequence(Uuid(0x1002)) },
		{ 0x0006, Sequence(Join({ U16(0x656e), U16(0x006a), U16(0x0100) })) },
		{ 0x0009, Sequence(Sequence(Join({ Uuid(0x110d), U16(0x0103) }))) },
		{ 0x0100, Text("Sound") },
		// What it is: a player.
		{ 0x0311, U16(0x0001) }
	};
	static const std::vector<Record> records = {
		{ kFilesHandle, { 0x1105, 0x1002, 0x0100, 0x0003, 0x0008 }, files },
		{ kSoundHandle, { 0x110a, 0x110d, 0x1002, 0x0100, 0x0019 }, sound }
	};
	return records;
}


bool
HasUuid(const Record& record, const Element& id)
{
	static const uint8 kBase[12] = {
		0, 0, 0x10, 0, 0x80, 0, 0, 0x80, 0x5f, 0x9b, 0x34, 0xfb
	};
	Element head = id;
	size_t size = id.data.end - id.data.at;
	if (size == 16) {
		if (memcmp(id.data.at + 4, kBase, sizeof(kBase)) != 0)
			return false;
		head.data.end = id.data.at + 4;
	}
	return std::find(record.uuids.begin(), record.uuids.end(), Value(head))
		!= record.uuids.end();
}


// Finds the records that have every service the pattern asks for.
bool
Search(Span* body, std::vector<const Record*>* found)
{
	Element pattern;
	if (!Next(body, &pattern) || pattern.type != kSdpSequence)
		return false;
	Element id;
	int count = 0;
	for (const Record& record : Records())
		found->push_back(&record);
	while (Next(&pattern.data, &id)) {
		if (id.type != kSdpUuid || ++count > 12)
			return false;
		found->erase(std::remove_if(found->begin(), found->end(),
			[&id](const Record* record) { return !HasUuid(*record, id); }),
			found->end());
	}
	return count > 0 && pattern.data.at == pattern.data.end;
}


typedef std::vector<std::pair<uint32, uint32>> Ranges;


bool
TakeRanges(Span* body, Ranges* ranges)
{
	Element wanted;
	if (!Next(body, &wanted) || wanted.type != kSdpSequence)
		return false;
	Element one;
	while (Next(&wanted.data, &one)) {
		size_t size = one.data.end - one.data.at;
		if (one.type != kSdpUnsigned || (size != 2 && size != 4))
			return false;
		uint32 value = Value(one);
		if (size == 2)
			ranges->push_back({ value, value });
		else
			ranges->push_back({ value >> 16, value & 0xffff });
	}
	return true;
}


Bytes
Attributes(const Record& record, const Ranges& ranges)
{
	Bytes inner;
	for (const Entry& entry : record.entries) {
		for (const std::pair<uint32, uint32>& range : ranges) {
			if (entry.id < range.first || entry.id > range.second)
				continue;
			Bytes id = U16(entry.id);
			inner.insert(inner.end(), id.begin(), id.end());
			inner.insert(inner.end(), entry.value.begin(), entry.value.end());
			break;
		}
	}
	return Sequence(inner);
}


bool
Take16(Span* body, uint16* value)
{
	if (body->end - body->at < 2)
		return false;
	*value = body->at[0] << 8 | body->at[1];
	body->at += 2;
	return true;
}

}


std::vector<uint8>
SdpAnswer(const uint8* request, size_t size, size_t room)
{
	if (size < 5 || (size_t)(request[3] << 8 | request[4]) != size - 5)
		return Bytes();
	uint8 kind = request[0];
	Span body = { request + 5, request + size };
	Bytes reply = { (uint8)(kind + 1), request[1], request[2], 0, 0 };
	auto fail = [&reply](uint8 code) {
		reply[0] = 0x01;
		reply.resize(5);
		reply[4] = 2;
		reply.push_back(0);
		reply.push_back(code);
		return reply;
	};

	std::vector<const Record*> found;
	Ranges ranges;
	uint16 most = 0;
	Bytes answer;
	if (kind == 0x02) {
		if (!Search(&body, &found) || !Take16(&body, &most) || most == 0
			|| body.at == body.end)
			return fail(kErrorSyntax);
		uint8 count = (uint8)std::min(found.size(), (size_t)most);
		reply.insert(reply.end(), { 0, count, 0, count });
		for (uint8 i = 0; i < count; i++) {
			Bytes handle = U32(found[i]->handle);
			reply.insert(reply.end(), handle.begin() + 1, handle.end());
		}
		reply.push_back(0);
		reply[4] = (uint8)(reply.size() - 5);
		return reply;
	}
	if (kind == 0x04) {
		uint16 high;
		uint16 low;
		if (!Take16(&body, &high) || !Take16(&body, &low)
			|| !Take16(&body, &most) || !TakeRanges(&body, &ranges))
			return fail(kErrorSyntax);
		for (const Record& record : Records()) {
			if (((uint32)high << 16 | low) == record.handle)
				answer = Attributes(record, ranges);
		}
		if (answer.empty())
			return fail(kErrorHandle);
	} else if (kind == 0x06) {
		if (!Search(&body, &found) || !Take16(&body, &most)
			|| !TakeRanges(&body, &ranges))
			return fail(kErrorSyntax);
		Bytes lists;
		for (const Record* record : found) {
			Bytes list = Attributes(*record, ranges);
			lists.insert(lists.end(), list.begin(), list.end());
		}
		answer = Sequence(lists);
	} else
		return fail(kErrorSyntax);

	// The rest of a long answer is asked for by its offset.
	uint16 offset = 0;
	if (body.at == body.end || most < 7)
		return fail(kErrorSyntax);
	uint8 state = *body.at++;
	if ((state != 0 && state != 2) || body.end - body.at != state)
		return fail(kErrorContinuation);
	if (state == 2 && (!Take16(&body, &offset) || offset >= answer.size()))
		return fail(kErrorContinuation);
	size_t part = std::min(answer.size() - offset, (size_t)most);
	part = std::min(part, room > 20 ? room - 10 : 10);
	reply.push_back((uint8)(part >> 8));
	reply.push_back((uint8)part);
	reply.insert(reply.end(), answer.begin() + offset,
		answer.begin() + offset + part);
	size_t next = offset + part;
	if (next < answer.size())
		reply.insert(reply.end(), { 2, (uint8)(next >> 8), (uint8)next });
	else
		reply.push_back(0);
	reply[3] = (uint8)((reply.size() - 5) >> 8);
	reply[4] = (uint8)(reply.size() - 5);
	return reply;
}


void
SdpServer::Start()
{
	std::thread(&SdpServer::Serve).detach();
}


void
SdpServer::Serve()
{
	int listener;
	while ((listener = ListenL2cap(1, false)) < 0)
		sleep(2);
	std::vector<struct pollfd> waiting = { { listener, POLLIN, 0 } };
	for (;;) {
		if (poll(waiting.data(), waiting.size(), -1) < 0) {
			sleep(1);
			continue;
		}
		for (size_t i = waiting.size() - 1; i > 0; i--) {
			if (waiting[i].revents == 0)
				continue;
			uint8 request[1024];
			int fd = waiting[i].fd;
			ssize_t got = recv(fd, request, sizeof(request), MSG_DONTWAIT);
			Bytes answer;
			if (got > 0)
				answer = SdpAnswer(request, got, kPacketRoom);
			if (answer.empty() || send(fd, answer.data(), answer.size(),
					MSG_NOSIGNAL | MSG_DONTWAIT) < 0) {
				close(fd);
				waiting.erase(waiting.begin() + i);
			}
		}
		if (waiting[0].revents != 0) {
			int fd = accept4(listener, NULL, NULL, SOCK_CLOEXEC);
			if (fd < 0) {
				sleep(1);
				continue;
			}
			// A device that never hangs up must not shut the others out.
			if (waiting.size() > kClientCap) {
				close(waiting[1].fd);
				waiting.erase(waiting.begin() + 1);
			}
			waiting.push_back({ fd, POLLIN, 0 });
		}
	}
}
