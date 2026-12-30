#include "Avdtp.h"

#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <time.h>


namespace {

enum {
	kDiscover = 1,
	kGetCapabilities,
	kSetConfiguration,
	kGetConfiguration,
	kReconfigure,
	kOpenStream,
	kStartStream,
	kCloseStream,
	kSuspendStream,
	kAbort,
	kSecurity,
	kGetAllCapabilities,
	kDelayReport
};

enum { kCommand = 0, kUnknownCommand, kAccept, kReject };
enum { kSingle = 0, kFirst, kMiddle, kLast };

const uint8 kTransport = 1;
const uint8 kCodec = 7;
const uint8 kDelayReporting = 8;

const uint8 kBadLength = 0x11;
const uint8 kBadInput = 0x12;
const uint8 kInputInUse = 0x13;
const uint8 kBadCategory = 0x17;
const uint8 kBadFormat = 0x18;
const uint8 kUnsupportedFormat = 0x29;
const uint8 kBadState = 0x31;

// The number of our only output.
const uint8 kLocal = 1;
const int kAnswerTime = 6000;
const size_t kMostInputs = 16;
const size_t kMostBody = 4096;


int64
Now()
{
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	return (int64)now.tv_sec * 1000 + now.tv_nsec / 1000000;
}


// Finds the SBC formats in a list of capabilities. False when the list is
// damaged. *sbc stays empty when the input takes something else.
bool
ReadCapabilities(const uint8* at, const uint8* end, Avdtp::Bytes* sbc,
	bool* delay)
{
	sbc->clear();
	*delay = false;
	while (at < end) {
		if (end - at < 2 || end - at - 2 < at[1])
			return false;
		const uint8* data = at + 2;
		// Sound, SBC, and the four bytes that describe it.
		if (at[0] == kCodec && at[1] == 6 && data[0] >> 4 == 0 && data[1] == 0)
			sbc->assign(data + 2, data + 6);
		else if (at[0] == kDelayReporting)
			*delay = true;
		at = data + at[1];
	}
	return true;
}


bool
OneBit(uint8 bits)
{
	return bits != 0 && (bits & (bits - 1)) == 0;
}


// A format is one choice from each group of the formats on offer.
bool
IsChoiceOf(const Avdtp::Bytes& format, const Avdtp::Bytes& offered)
{
	return format.size() == 4 && offered.size() == 4
		&& (format[0] & ~offered[0]) == 0 && (format[1] & ~offered[1]) == 0
		&& OneBit(format[0] >> 4) && OneBit(format[0] & 0x0f)
		&& OneBit(format[1] >> 4) && OneBit(format[1] >> 2 & 3)
		&& OneBit(format[1] & 3)
		&& format[2] >= offered[2] && format[3] <= offered[3]
		&& format[2] <= format[3];
}

}


Avdtp::Avdtp(int channel, const Bytes& ours, const Chooser& choose)
	:
	fChannel(channel),
	fOurs(ours),
	fChoose(choose),
	fState(kIdle),
	fLabel(0),
	fRemote(0),
	fDelay(-1),
	fPartsLeft(0)
{
}


void
Avdtp::_Reset()
{
	fState = kIdle;
	fRemote = 0;
	fFormat.clear();
	fDelay = -1;
}


bool
Avdtp::_Send(uint8 label, uint8 kind, uint8 signal, const Bytes& body)
{
	// Everything sent here is far below the smallest packet size.
	Bytes packet = { (uint8)(label << 4 | kSingle << 2 | kind), signal };
	packet.insert(packet.end(), body.begin(), body.end());
	if (send(fChannel, packet.data(), packet.size(),
			MSG_NOSIGNAL | MSG_DONTWAIT) == (ssize_t)packet.size())
		return true;
	fState = kGone;
	return false;
}


// Waits for one whole message. False when there was none in time.
bool
Avdtp::_Receive(int milliseconds, Packet* packet)
{
	int64 end = Now() + milliseconds;
	while (fState != kGone) {
		int64 left = end - Now();
		struct pollfd waiting = { fChannel, POLLIN, 0 };
		int ready = poll(&waiting, 1, left > 0 ? (int)left : 0);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready == 0)
			return false;
		uint8 data[2048];
		// Kernel 6.6.18 loses the wakeup of a blocking recv() here.
		ssize_t got = recv(fChannel, data, sizeof(data), MSG_DONTWAIT);
		if (got < 0 && (errno == EAGAIN || errno == EINTR))
			continue;
		if (got <= 0) {
			fState = kGone;
			return false;
		}

		uint8 part = data[0] >> 2 & 3;
		uint8 label = data[0] >> 4;
		uint8 kind = data[0] & 3;
		if (part == kSingle || part == kFirst) {
			ssize_t head = part == kSingle ? 2 : 3;
			fPartsLeft = 0;
			if (got < head)
				continue;
			fPartial.label = label;
			fPartial.kind = kind;
			fPartial.signal = data[head - 1] & 0x3f;
			fPartial.body.assign(data + head, data + got);
			if (part == kFirst) {
				fPartsLeft = data[1] - 1;
				continue;
			}
		} else {
			if (fPartsLeft <= 0 || label != fPartial.label
				|| kind != fPartial.kind
				|| (part == kLast) != (fPartsLeft == 1)
				|| fPartial.body.size() + got > kMostBody) {
				fPartsLeft = 0;
				continue;
			}
			fPartial.body.insert(fPartial.body.end(), data + 1, data + got);
			if (--fPartsLeft > 0)
				continue;
		}
		*packet = fPartial;
		return true;
	}
	return false;
}


status_t
Avdtp::_Ask(uint8 signal, const Bytes& body, Bytes* answer)
{
	if (fState == kGone)
		return B_IO_ERROR;
	fLabel = (fLabel + 1) & 0x0f;
	uint8 label = fLabel;
	if (!_Send(label, kCommand, signal, body))
		return B_IO_ERROR;
	int64 end = Now() + kAnswerTime;
	for (int64 left = kAnswerTime; left > 0; left = end - Now()) {
		Packet packet;
		if (!_Receive((int)left, &packet))
			break;
		if (packet.kind == kCommand) {
			_Answer(packet);
			continue;
		}
		if (packet.label != label || packet.signal != signal)
			continue;
		if (packet.kind != kAccept)
			return B_NOT_ALLOWED;
		if (answer != NULL)
			*answer = packet.body;
		return B_OK;
	}
	if (fState == kGone)
		return B_IO_ERROR;
	return B_TIMED_OUT;
}


status_t
Avdtp::_Configure(uint8 input)
{
	Bytes body;
	Bytes offered;
	Bytes chosen;
	bool delay = false;
	uint8 id = (uint8)(input << 2);
	// Older devices only know the first question.
	status_t status = _Ask(kGetAllCapabilities, { id }, &body);
	if (status == B_NOT_ALLOWED)
		status = _Ask(kGetCapabilities, { id }, &body);
	if (status != B_OK)
		return status;
	if (!ReadCapabilities(body.data(), body.data() + body.size(), &offered,
			&delay)
		|| offered.empty() || !fChoose(offered, &chosen)
		|| !IsChoiceOf(chosen, offered))
		return B_NOT_SUPPORTED;
	// The device may have set a format itself while it was being asked.
	if (fState != kIdle)
		return B_BUSY;

	Bytes wanted = { id, kLocal << 2, kTransport, 0, kCodec, 6, 0, 0 };
	wanted.insert(wanted.end(), chosen.begin(), chosen.end());
	if (delay)
		wanted.insert(wanted.end(), { kDelayReporting, 0 });
	// The device reports its delay before it answers, so be ready for it.
	fRemote = input;
	fFormat = chosen;
	fState = kConfigured;
	status = _Ask(kSetConfiguration, wanted, NULL);
	if (status != B_OK && fState == kConfigured)
		_Reset();
	return status;
}


status_t
Avdtp::Open()
{
	if (fState == kGone)
		return B_IO_ERROR;
	if (fState == kIdle) {
		Bytes inputs;
		status_t status = _Ask(kDiscover, Bytes(), &inputs);
		if (status != B_OK)
			return status;
		status = B_NOT_SUPPORTED;
		for (size_t i = 0; i + 1 < inputs.size() && i / 2 < kMostInputs;
				i += 2) {
			bool busy = (inputs[i] & 2) != 0;
			bool sound = inputs[i + 1] >> 4 == 0;
			bool takes = (inputs[i + 1] & 8) != 0;
			if (busy || !sound || !takes)
				continue;
			status = _Configure(inputs[i] >> 2);
			if (status == B_OK || fState != kIdle)
				break;
		}
		if (status != B_OK)
			return status;
	}
	if (fState != kConfigured)
		return fState == kGone ? B_IO_ERROR : B_OK;
	status_t status = _Ask(kOpenStream, { (uint8)(fRemote << 2) }, NULL);
	if (status == B_OK && fState == kConfigured)
		fState = kOpen;
	return status;
}


status_t
Avdtp::Start()
{
	if (fState == kStreaming)
		return B_OK;
	if (fState != kOpen)
		return B_NOT_ALLOWED;
	status_t status = _Ask(kStartStream, { (uint8)(fRemote << 2) }, NULL);
	if (status == B_OK && fState == kOpen)
		fState = kStreaming;
	// Both sides may start at once. Then the device refuses ours.
	return fState == kStreaming ? B_OK : status;
}


status_t
Avdtp::Suspend()
{
	if (fState != kStreaming)
		return fState == kGone ? B_IO_ERROR : B_OK;
	status_t status = _Ask(kSuspendStream, { (uint8)(fRemote << 2) }, NULL);
	if (status == B_OK && fState == kStreaming)
		fState = kOpen;
	return fState == kOpen ? B_OK : status;
}


void
Avdtp::Close()
{
	if (fState == kIdle || fState == kGone)
		return;
	uint8 signal = fState == kConfigured ? kAbort : kCloseStream;
	_Ask(signal, { (uint8)(fRemote << 2) }, NULL);
	if (fState != kGone)
		_Reset();
}


Avdtp::State
Avdtp::Serve(int milliseconds)
{
	State before = fState;
	int64 end = Now() + milliseconds;
	do {
		int64 left = end - Now();
		Packet packet;
		if (!_Receive(left > 0 ? (int)left : 0, &packet))
			break;
		if (packet.kind == kCommand)
			_Answer(packet);
	} while (fState == before);
	return fState;
}


void
Avdtp::_Answer(const Packet& request)
{
	const Bytes& body = request.body;
	auto accept = [&](const Bytes& answer) {
		return _Send(request.label, kAccept, request.signal, answer);
	};
	auto refuse = [&](const Bytes& why) {
		_Send(request.label, kReject, request.signal, why);
	};
	// Most questions start with the number of our output.
	bool ours = !body.empty() && body[0] >> 2 == kLocal;
	uint8 wrong = body.empty() ? kBadLength : kBadInput;

	switch (request.signal) {
		case kDiscover:
			// One output for sound, and whether it is taken.
			accept({ (uint8)(kLocal << 2 | (fState != kIdle ? 2 : 0)), 0 });
			break;

		case kGetCapabilities:
		case kGetAllCapabilities:
		{
			if (!ours) {
				refuse({ wrong });
				break;
			}
			Bytes answer = { kTransport, 0, kCodec, 6, 0, 0 };
			answer.insert(answer.end(), fOurs.begin(), fOurs.end());
			if (request.signal == kGetAllCapabilities)
				answer.insert(answer.end(), { kDelayReporting, 0 });
			accept(answer);
			break;
		}

		case kSetConfiguration:
		{
			Bytes format;
			bool delay;
			if (!ours || body.size() < 2)
				refuse({ 0, wrong });
			else if (fState != kIdle)
				refuse({ 0, kInputInUse });
			else if (!ReadCapabilities(body.data() + 2,
					body.data() + body.size(), &format, &delay))
				refuse({ 0, kBadLength });
			else if (!IsChoiceOf(format, fOurs))
				refuse({ kCodec, format.empty() ? kUnsupportedFormat
					: kBadFormat });
			else if (accept(Bytes())) {
				fRemote = body[1] >> 2;
				fFormat = format;
				fState = kConfigured;
			}
			break;
		}

		case kGetConfiguration:
		{
			if (!ours || fState == kIdle) {
				refuse({ ours ? kBadState : wrong });
				break;
			}
			Bytes answer = { kTransport, 0, kCodec, 6, 0, 0 };
			answer.insert(answer.end(), fFormat.begin(), fFormat.end());
			accept(answer);
			break;
		}

		case kReconfigure:
			// The sound channel is already set up for the first format. The
			// device then closes the stream and starts over.
			refuse({ kBadCategory, ours ? kBadState : wrong });
			break;

		case kOpenStream:
			if (!ours || fState != kConfigured)
				refuse({ ours ? kBadState : wrong });
			else if (accept(Bytes()))
				fState = kOpen;
			break;

		case kStartStream:
			if (!ours || (fState != kOpen && fState != kStreaming))
				refuse({ body.empty() ? (uint8)0 : body[0],
					ours ? kBadState : wrong });
			else if (accept(Bytes()))
				fState = kStreaming;
			break;

		case kSuspendStream:
			if (!ours || fState != kStreaming)
				refuse({ body.empty() ? (uint8)0 : body[0],
					ours ? kBadState : wrong });
			else if (accept(Bytes()))
				fState = kOpen;
			break;

		case kCloseStream:
			if (!ours || (fState != kOpen && fState != kStreaming))
				refuse({ ours ? kBadState : wrong });
			else if (accept(Bytes()))
				_Reset();
			break;

		case kAbort:
			// An unknown number gets no answer at all.
			if (ours && accept(Bytes()))
				_Reset();
			break;

		case kDelayReport:
			if (!ours || body.size() < 3 || fState == kIdle)
				refuse({ ours ? kBadState : wrong });
			else if (accept(Bytes()))
				fDelay = (body[1] << 8 | body[2]) * 100;
			break;

		default:
			_Send(request.label, kUnknownCommand, request.signal, Bytes());
			break;
	}
}
