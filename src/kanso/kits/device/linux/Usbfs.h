/*
 * The Linux USB interfaces under the USB Kit: usbfs device nodes
 * (/dev/bus/usb/BBB/DDD), sysfs, and the kernel's uevent socket. One
 * function per operation. Errors come back as Kanso status codes.
 */
#ifndef KANSO_USBFS_H
#define KANSO_USBFS_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include <string>
#include <vector>

#include <SupportDefs.h>
#include <USB_isochronous.h>


namespace kanso {
namespace usbfs {


struct DeviceId {
	int	bus;
	int	address;
};


// "/dev/bus/usb/BBB/DDD", or "BBB/DDD", to a bus and address.
bool ParsePath(const char* path, DeviceId* id);

// The node path for a bus and address.
std::string NodePath(const DeviceId& id);

// Opens the node read-write. A node the caller may only read is opened
// read-only: descriptors still work, transfers do not.
int Open(const DeviceId& id);

// The device descriptor followed by every configuration descriptor set,
// as the kernel cached them at enumeration.
status_t ReadDescriptors(int fd, std::vector<uint8_t>* bytes);

// The bConfigurationValue in sysfs, 0 when unconfigured or unknown.
int ActiveConfigurationValue(const DeviceId& id);

ssize_t Control(int fd, uint8 requestType, uint8 request, uint16 value,
	uint16 index, uint16 length, void* data, uint32 timeoutMs);

// A bulk or interrupt transfer; usbfs picks the kind from the endpoint.
ssize_t Bulk(int fd, uint8 endpoint, void* data, size_t length,
	uint32 timeoutMs);

// One isochronous URB, submitted and reaped on this fd. The caller
// serialises isochronous transfers per fd.
ssize_t Isochronous(int fd, uint8 endpoint, void* data, size_t length,
	usb_iso_packet_descriptor* packets, uint32 packetCount,
	uint32 timeoutMs);

// Claims an interface. A kernel driver that holds it keeps it: the claim
// fails with B_BUSY and nothing is detached.
status_t Claim(int fd, int interface);
status_t Release(int fd, int interface);
status_t SetConfiguration(int fd, int value);
status_t SetInterface(int fd, int interface, int alternate);

// Clears a stalled endpoint, on the device and in the host controller.
status_t ClearHalt(int fd, uint8 endpoint);

// Every USB device node now present.
std::vector<DeviceId> ListDevices();


struct Uevent {
	bool		added;
	DeviceId	id;
};

// A socket on the kernel's uevent multicast group, or -1.
int OpenUevents();

// Reads one datagram from the non-blocking socket. Returns 1 and fills
// event for the arrival or removal of a USB device (not an interface), 0
// for any other datagram, and -1 when nothing more is queued.
int ReadUevent(int fd, Uevent* event);


}	// namespace usbfs
}	// namespace kanso

#endif
