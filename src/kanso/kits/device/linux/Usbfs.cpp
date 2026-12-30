/*
 * The Linux USB interfaces under the USB Kit. See Usbfs.h.
 */

#include "Usbfs.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <linux/netlink.h>
#include <linux/usbdevice_fs.h>

#include <algorithm>

#include <Errors.h>


namespace kanso {
namespace usbfs {


static const char kNodeRoot[] = "/dev/bus/usb";
static const char kSysfsRoot[] = "/sys/bus/usb/devices";
static const size_t kMaxDescriptorBytes = 65536;
// usbfs refuses an isochronous URB with more packets than this.
static const uint32 kMaxIsoPacketsPerUrb = 128;


static status_t
FromErrno(int error)
{
	return B_FROM_POSIX_ERROR(error);
}


bool
ParsePath(const char* path, DeviceId* id)
{
	if (path == NULL || id == NULL)
		return false;
	const char* prefix = "/dev/bus/usb/";
	size_t prefixLength = strlen(prefix);
	if (strncmp(path, prefix, prefixLength) == 0)
		path += prefixLength;
	if (*path == '/')
		path++;
	int bus = 0;
	int address = 0;
	if (sscanf(path, "%d/%d", &bus, &address) != 2)
		return false;
	if (bus <= 0 || bus > 255 || address <= 0 || address > 255)
		return false;
	id->bus = bus;
	id->address = address;
	return true;
}


std::string
NodePath(const DeviceId& id)
{
	char path[64];
	snprintf(path, sizeof(path), "%s/%03d/%03d", kNodeRoot, id.bus,
		id.address);
	return path;
}


int
Open(const DeviceId& id)
{
	std::string path = NodePath(id);
	int fd = open(path.c_str(), O_RDWR | O_CLOEXEC);
	if (fd < 0 && (errno == EACCES || errno == EPERM))
		fd = open(path.c_str(), O_RDONLY | O_CLOEXEC);
	return fd;
}


status_t
ReadDescriptors(int fd, std::vector<uint8_t>* bytes)
{
	bytes->clear();
	if (lseek(fd, 0, SEEK_SET) < 0)
		return FromErrno(errno);
	uint8_t chunk[4096];
	while (bytes->size() < kMaxDescriptorBytes) {
		ssize_t got = read(fd, chunk, sizeof(chunk));
		if (got < 0) {
			if (errno == EINTR)
				continue;
			return FromErrno(errno);
		}
		if (got == 0)
			break;
		bytes->insert(bytes->end(), chunk, chunk + got);
	}
	return bytes->empty() ? B_ERROR : B_OK;
}


/* One getdents64 record. Kanso's <dirent.h> has Haiku's layout, which does
   not match what glibc's readdir() fills in. */
struct LinuxDirent {
	uint64_t		d_ino;
	int64_t			d_off;
	unsigned short	d_reclen;
	unsigned char	d_type;
	char			d_name[];
};


/* The names in a folder, without "." and "..". Empty when it is missing. */
static std::vector<std::string>
FolderNames(const std::string& path)
{
	std::vector<std::string> names;
	int fd = open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
	if (fd < 0)
		return names;
	alignas(LinuxDirent) char buffer[8192];
	long got;
	while ((got = syscall(SYS_getdents64, fd, buffer, sizeof(buffer))) > 0) {
		for (long at = 0; at < got; ) {
			const LinuxDirent* entry = (const LinuxDirent*)(buffer + at);
			if (strcmp(entry->d_name, ".") != 0
				&& strcmp(entry->d_name, "..") != 0) {
				names.push_back(entry->d_name);
			}
			at += entry->d_reclen;
		}
	}
	close(fd);
	return names;
}


/* Reads a small decimal sysfs attribute, -1 when it is missing. */
static int
ReadSysfsNumber(const std::string& dir, const char* name)
{
	std::string path = dir + "/" + name;
	FILE* file = fopen(path.c_str(), "r");
	if (file == NULL)
		return -1;
	int value = -1;
	if (fscanf(file, "%d", &value) != 1)
		value = -1;
	fclose(file);
	return value;
}


/* The sysfs folder of a device, found by its bus and address. */
static std::string
SysfsFolder(const DeviceId& id)
{
	for (const std::string& name : FolderNames(kSysfsRoot)) {
		// Interfaces are "1-2:1.0"; devices have no colon.
		if (name.find(':') != std::string::npos)
			continue;
		std::string folder = std::string(kSysfsRoot) + "/" + name;
		if (ReadSysfsNumber(folder, "busnum") == id.bus
			&& ReadSysfsNumber(folder, "devnum") == id.address) {
			return folder;
		}
	}
	return "";
}


int
ActiveConfigurationValue(const DeviceId& id)
{
	std::string folder = SysfsFolder(id);
	if (folder.empty())
		return 0;
	int value = ReadSysfsNumber(folder, "bConfigurationValue");
	return value > 0 ? value : 0;
}


ssize_t
Control(int fd, uint8 requestType, uint8 request, uint16 value, uint16 index,
	uint16 length, void* data, uint32 timeoutMs)
{
	struct usbdevfs_ctrltransfer transfer;
	memset(&transfer, 0, sizeof(transfer));
	transfer.bRequestType = requestType;
	transfer.bRequest = request;
	transfer.wValue = value;
	transfer.wIndex = index;
	transfer.wLength = length;
	transfer.timeout = timeoutMs;
	transfer.data = data;
	int result;
	do {
		result = ioctl(fd, USBDEVFS_CONTROL, &transfer);
	} while (result < 0 && errno == EINTR);
	if (result < 0)
		return FromErrno(errno);
	return result;
}


ssize_t
Bulk(int fd, uint8 endpoint, void* data, size_t length, uint32 timeoutMs)
{
	if (length > 0xffffffffu)
		return B_BAD_VALUE;
	struct usbdevfs_bulktransfer transfer;
	memset(&transfer, 0, sizeof(transfer));
	transfer.ep = endpoint;
	transfer.len = (unsigned int)length;
	transfer.timeout = timeoutMs;
	transfer.data = data;
	int result;
	do {
		result = ioctl(fd, USBDEVFS_BULK, &transfer);
	} while (result < 0 && errno == EINTR);
	if (result < 0)
		return FromErrno(errno);
	return result;
}


/* One isochronous URB and the packets it covers. */
struct IsoUrb {
	struct usbdevfs_urb*	urb;
	uint32					first;
	uint32					count;
	bool					reaped;
};


/* Builds the URB for packets [first, first + count) of the transfer. */
static struct usbdevfs_urb*
NewIsoUrb(uint8 endpoint, uint8_t* buffer,
	const usb_iso_packet_descriptor* packets, uint32 first, uint32 count)
{
	size_t size = sizeof(struct usbdevfs_urb)
		+ count * sizeof(struct usbdevfs_iso_packet_desc);
	struct usbdevfs_urb* urb = (struct usbdevfs_urb*)calloc(1, size);
	if (urb == NULL)
		return NULL;
	urb->type = USBDEVFS_URB_TYPE_ISO;
	urb->endpoint = endpoint;
	urb->flags = USBDEVFS_URB_ISO_ASAP;
	urb->buffer = buffer;
	urb->number_of_packets = (int)count;
	int length = 0;
	for (uint32 i = 0; i < count; i++) {
		urb->iso_frame_desc[i].length = packets[first + i].request_length;
		length += packets[first + i].request_length;
	}
	urb->buffer_length = length;
	return urb;
}


/* Copies one reaped URB's results into the caller's packets. */
static int
TakeIsoResults(const IsoUrb& item, usb_iso_packet_descriptor* packets)
{
	int actual = 0;
	for (uint32 i = 0; i < item.count; i++) {
		const struct usbdevfs_iso_packet_desc& frame
			= item.urb->iso_frame_desc[i];
		usb_iso_packet_descriptor& packet = packets[item.first + i];
		packet.actual_length = (int16)frame.actual_length;
		packet.status = frame.status == 0 ? B_OK : FromErrno(-frame.status);
		actual += (int)frame.actual_length;
	}
	return actual;
}


/* Marks the URB that the kernel handed back. */
static void
MarkReaped(std::vector<IsoUrb>& urbs, void* done)
{
	for (IsoUrb& item : urbs) {
		if (item.urb == done)
			item.reaped = true;
	}
}


/* Waits for every submitted URB. After the timeout the rest are discarded
   and reaped. Returns false when the timeout hit. */
static bool
ReapIsoUrbs(int fd, std::vector<IsoUrb>& urbs, uint32 timeoutMs)
{
	bool timedOut = false;
	size_t left = urbs.size();
	while (left > 0 && !timedOut) {
		void* done = NULL;
		if (ioctl(fd, USBDEVFS_REAPURBNDELAY, &done) == 0) {
			MarkReaped(urbs, done);
			left--;
			continue;
		}
		if (errno != EAGAIN && errno != EINTR)
			break;
		struct pollfd waiter = { fd, POLLOUT, 0 };
		int ready = poll(&waiter, 1, (int)timeoutMs);
		if (ready == 0)
			timedOut = true;
	}
	for (IsoUrb& item : urbs) {
		if (item.reaped)
			continue;
		ioctl(fd, USBDEVFS_DISCARDURB, item.urb);
	}
	for (IsoUrb& item : urbs) {
		while (!item.reaped) {
			void* done = NULL;
			if (ioctl(fd, USBDEVFS_REAPURB, &done) != 0) {
				if (errno == EINTR)
					continue;
				item.reaped = true;
				break;
			}
			MarkReaped(urbs, done);
		}
	}
	return !timedOut;
}


ssize_t
Isochronous(int fd, uint8 endpoint, void* data, size_t length,
	usb_iso_packet_descriptor* packets, uint32 packetCount, uint32 timeoutMs)
{
	uint8_t* buffer = (uint8_t*)data;
	size_t offset = 0;
	std::vector<IsoUrb> urbs;
	status_t status = B_OK;
	for (uint32 first = 0; first < packetCount && status == B_OK;
			first += kMaxIsoPacketsPerUrb) {
		uint32 count = std::min(kMaxIsoPacketsPerUrb, packetCount - first);
		IsoUrb item = { NewIsoUrb(endpoint, buffer + offset, packets, first,
			count), first, count, false };
		if (item.urb == NULL) {
			status = B_NO_MEMORY;
			break;
		}
		offset += (size_t)item.urb->buffer_length;
		if (offset > length
			|| ioctl(fd, USBDEVFS_SUBMITURB, item.urb) != 0) {
			status = offset > length ? B_BAD_VALUE : FromErrno(errno);
			free(item.urb);
			break;
		}
		urbs.push_back(item);
	}

	bool finished = ReapIsoUrbs(fd, urbs, timeoutMs);
	int actual = 0;
	for (IsoUrb& item : urbs) {
		actual += TakeIsoResults(item, packets);
		free(item.urb);
	}
	if (status != B_OK)
		return status;
	if (!finished)
		return B_TIMED_OUT;
	return actual;
}


status_t
Claim(int fd, int interface)
{
	unsigned int number = (unsigned int)interface;
	if (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &number) != 0)
		return FromErrno(errno);
	return B_OK;
}


status_t
Release(int fd, int interface)
{
	unsigned int number = (unsigned int)interface;
	if (ioctl(fd, USBDEVFS_RELEASEINTERFACE, &number) != 0)
		return FromErrno(errno);
	return B_OK;
}


status_t
SetConfiguration(int fd, int value)
{
	unsigned int number = (unsigned int)value;
	if (ioctl(fd, USBDEVFS_SETCONFIGURATION, &number) != 0)
		return FromErrno(errno);
	return B_OK;
}


status_t
SetInterface(int fd, int interface, int alternate)
{
	struct usbdevfs_setinterface setting;
	setting.interface = (unsigned int)interface;
	setting.altsetting = (unsigned int)alternate;
	if (ioctl(fd, USBDEVFS_SETINTERFACE, &setting) != 0)
		return FromErrno(errno);
	return B_OK;
}


status_t
ClearHalt(int fd, uint8 endpoint)
{
	unsigned int number = endpoint;
	if (ioctl(fd, USBDEVFS_CLEAR_HALT, &number) != 0)
		return FromErrno(errno);
	return B_OK;
}


/* A three-digit bus or address folder name, 0 when it is not one. */
static int
NodeNumber(const std::string& name)
{
	if (name.size() != 3)
		return 0;
	for (int i = 0; i < 3; i++) {
		if (name[i] < '0' || name[i] > '9')
			return 0;
	}
	return atoi(name.c_str());
}


std::vector<DeviceId>
ListDevices()
{
	std::vector<DeviceId> devices;
	for (const std::string& bus : FolderNames(kNodeRoot)) {
		int busNumber = NodeNumber(bus);
		if (busNumber <= 0)
			continue;
		for (const std::string& node
				: FolderNames(std::string(kNodeRoot) + "/" + bus)) {
			int address = NodeNumber(node);
			if (address > 0)
				devices.push_back(DeviceId{ busNumber, address });
		}
	}
	return devices;
}


int
OpenUevents()
{
	int fd = socket(AF_NETLINK, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK,
		NETLINK_KOBJECT_UEVENT);
	if (fd < 0)
		return -1;
	struct sockaddr_nl address;
	memset(&address, 0, sizeof(address));
	address.nl_family = AF_NETLINK;
	address.nl_groups = 1;	// the kernel's own events, not udev's
	if (bind(fd, (struct sockaddr*)&address, sizeof(address)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


int
ReadUevent(int fd, Uevent* event)
{
	char buffer[8192];
	struct sockaddr_nl sender;
	socklen_t senderLength = sizeof(sender);
	ssize_t got = recvfrom(fd, buffer, sizeof(buffer) - 1, 0,
		(struct sockaddr*)&sender, &senderLength);
	if (got < 0 && errno == EINTR)
		return 0;
	if (got <= 0)
		return -1;
	if (sender.nl_pid != 0)
		return 0;
	buffer[got] = '\0';

	const char* action = NULL;
	bool usbDevice = false;
	bool usbSubsystem = false;
	int bus = 0;
	int address = 0;
	// "action@devpath", then KEY=VALUE strings, each NUL-terminated.
	for (ssize_t at = 0; at < got; at += (ssize_t)strlen(buffer + at) + 1) {
		const char* field = buffer + at;
		if (strncmp(field, "ACTION=", 7) == 0)
			action = field + 7;
		else if (strcmp(field, "SUBSYSTEM=usb") == 0)
			usbSubsystem = true;
		else if (strcmp(field, "DEVTYPE=usb_device") == 0)
			usbDevice = true;
		else if (strncmp(field, "BUSNUM=", 7) == 0)
			bus = atoi(field + 7);
		else if (strncmp(field, "DEVNUM=", 7) == 0)
			address = atoi(field + 7);
	}
	if (action == NULL || !usbSubsystem || !usbDevice || bus <= 0
		|| address <= 0) {
		return 0;
	}
	if (strcmp(action, "add") == 0)
		event->added = true;
	else if (strcmp(action, "remove") == 0)
		event->added = false;
	else
		return 0;
	event->id.bus = bus;
	event->id.address = address;
	return 1;
}


}	// namespace usbfs
}	// namespace kanso
