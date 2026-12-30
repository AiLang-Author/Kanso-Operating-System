#ifndef KANSO_SDP_RECORD_H
#define KANSO_SDP_RECORD_H

#include <SupportDefs.h>

#include <vector>

// The service records a Bluetooth device gives out. Every byte comes from
// that device, so nothing here reads past the end of what it sent.
namespace Bluetooth {

const uint8 kSdpUnsigned = 1;
const uint8 kSdpUuid = 3;
const uint8 kSdpString = 4;
const uint8 kSdpSequence = 6;

struct Span {
	const uint8*	at;
	const uint8*	end;
};

struct Element {
	uint8			type;
	Span			data;
};

bool Next(Span* span, Element* out);
uint32 Value(const Element& element);
bool Attribute(Span record, uint16 wanted, Element* out);
uint32 Unsigned(Span record, uint16 wanted, uint32 fallback);
bool FirstRecord(const std::vector<uint8>& lists, Span* record);

// Asks for one service over a connected L2CAP socket on PSM 1.
bool SdpQuery(int fd, uint16 service, std::vector<uint8>* lists);

bool SdpHasRecord(const std::vector<uint8>& lists);
// The RFCOMM channel of the first record, or 0.
uint8 SdpRfcommChannel(const std::vector<uint8>& lists);

}

#endif
