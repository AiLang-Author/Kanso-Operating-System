#ifndef BLUETOOTH_DEVICE_NAMES_H
#define BLUETOOTH_DEVICE_NAMES_H


#include <SupportDefs.h>

#include <string>


// The IEEE's list of who owns which hardware addresses, from hwdata.
extern const char* const kMakerList;

// Who made the device with this address, such as "Skullcandy". Empty when the
// list does not say.
std::string MakerOf(const char* address, const char* list = kMakerList);

// What to call a device that has not told its name: "Skullcandy headphones".
// Empty when nothing is known about it.
std::string DescribeDevice(const std::string& maker, uint32 deviceClass);

// True when an advert says the device has no classic Bluetooth. A device with
// both answers on the same public address.
bool LowEnergyOnly(const uint8* eir, uint16 length);


#endif
