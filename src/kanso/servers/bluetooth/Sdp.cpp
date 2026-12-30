#include "Sdp.h"

using namespace Bluetooth;


bool
ParseHidRecord(const std::vector<uint8>& lists, Bond* bond)
{
	Span record;
	if (!FirstRecord(lists, &record))
		return false;
	// HIDDescriptorList: a sequence of { type, descriptor } sequences.
	Element list;
	Element pair;
	Element kind;
	Element text;
	if (!Attribute(record, 0x0206, &list) || list.type != kSdpSequence
		|| !Next(&list.data, &pair) || pair.type != kSdpSequence
		|| !Next(&pair.data, &kind) || !Next(&pair.data, &text)
		|| text.type != kSdpString)
		return false;
	size_t size = text.data.end - text.data.at;
	if (size == 0 || size > 4096)
		return false;
	bond->descriptor.assign(text.data.at, text.data.end);
	bond->parser = (uint16)Unsigned(record, 0x0201, 0x0100);
	bond->subclass = (uint8)Unsigned(record, 0x0202, 0);
	bond->country = (uint8)Unsigned(record, 0x0203, 0);
	return true;
}


bool
ParsePnpRecord(const std::vector<uint8>& lists, Bond* bond)
{
	Span record;
	if (!FirstRecord(lists, &record))
		return false;
	bond->vendor = (uint16)Unsigned(record, 0x0201, 0);
	bond->product = (uint16)Unsigned(record, 0x0202, 0);
	bond->version = (uint16)Unsigned(record, 0x0203, 0);
	return true;
}
