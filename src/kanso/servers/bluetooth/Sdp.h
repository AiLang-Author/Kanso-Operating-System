#ifndef KANSO_SDP_H
#define KANSO_SDP_H

#include <SupportDefs.h>

#include <vector>

#include "BondStore.h"
#include "SdpRecord.h"

// The two service records a HID host needs. Each takes the attribute lists
// of a ServiceSearchAttribute reply and returns false when the service is
// not in it. The bytes come from the remote device.
bool ParseHidRecord(const std::vector<uint8>& lists, Bond* bond);
bool ParsePnpRecord(const std::vector<uint8>& lists, Bond* bond);

const uint16 kSdpHidService = 0x1124;
const uint16 kSdpPnpService = 0x1200;

#endif
