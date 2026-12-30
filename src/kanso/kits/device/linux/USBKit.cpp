// BUSBRoster and BUSBDevice on the Linux USB interfaces: usbfs nodes under
// /dev/bus/usb, sysfs, and the kernel's uevent socket (Usbfs.cpp). Linux
// enumerates the bus and owns the host controller. Nothing here detaches a
// kernel driver: an interface a driver holds stays with the driver.

#include <USBKit.h>

#include <atomic>
#include <map>
#include <mutex>
#include <new>
#include <set>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <thread>
#include <unistd.h>
#include <vector>

#include <poll.h>
#include <sys/eventfd.h>

#include "Usbfs.h"


namespace usbfs = kanso::usbfs;


static const uint32 kActiveAlternate = 0xffffffff;
static const uint32 kMaxConfigurations = 16;
static const uint32 kMaxInterfaces = 32;
static const uint32 kMaxAlternates = 16;
static const uint32 kMaxEndpoints = 32;
static const uint32 kStringTimeoutMs = 1000;
static const uint32 kIsoTimeoutMs = 10000;
static const uint16 kEnglishUS = 0x0409;


struct AltInfo {
	usb_interface_descriptor			desc;
	std::vector<usb_endpoint_descriptor> endpoints;
	std::vector<std::vector<uint8_t> >	extras;
};


struct CfgInfo {
	usb_configuration_descriptor		desc;
	std::vector<std::vector<AltInfo> >	interfaces;
};


struct DevState {
	int									fd;
	std::vector<CfgInfo>				configs;
	std::set<int>						claimed;
	std::mutex							isoLock;

	DevState()
		:
		fd(-1)
	{
	}
};


static std::mutex gDeviceLock;
static std::map<const BUSBDevice*, DevState*> gDevices;


static DevState*
StateOf(const BUSBDevice* device)
{
	std::lock_guard<std::mutex> lock(gDeviceLock);
	std::map<const BUSBDevice*, DevState*>::iterator it = gDevices.find(device);
	if (it == gDevices.end())
		return NULL;
	return it->second;
}


static const CfgInfo*
ConfigOf(const BUSBDevice* device, uint32 index)
{
	DevState* state = StateOf(device);
	if (state == NULL || index >= state->configs.size())
		return NULL;
	return &state->configs[index];
}


static const AltInfo*
AltOf(const BUSBDevice* device, uint32 config, uint32 interface, uint32 alt)
{
	const CfgInfo* cfg = ConfigOf(device, config);
	if (cfg == NULL || interface >= cfg->interfaces.size())
		return NULL;
	if (alt >= cfg->interfaces[interface].size())
		return NULL;
	return &cfg->interfaces[interface][alt];
}


/* Copies a raw descriptor into a packed struct. The structs are in USB
   wire order, and Kanso is little-endian. */
static void
CopyDescriptor(void* out, size_t outSize, const uint8_t* in, size_t inSize)
{
	memset(out, 0, outSize);
	memcpy(out, in, inSize < outSize ? inSize : outSize);
}


/* Adds one interface descriptor as an alternate of its interface. Returns
   the new alternate, or NULL when a limit is reached. */
static AltInfo*
AddAlternate(CfgInfo& config, std::map<uint8, size_t>& slots,
	const uint8_t* bytes, size_t length)
{
	usb_interface_descriptor desc;
	CopyDescriptor(&desc, sizeof(desc), bytes, length);
	std::map<uint8, size_t>::iterator slot
		= slots.find(desc.interface_number);
	if (slot == slots.end()) {
		if (config.interfaces.size() >= kMaxInterfaces)
			return NULL;
		slot = slots.insert(std::make_pair(desc.interface_number,
			config.interfaces.size())).first;
		config.interfaces.push_back(std::vector<AltInfo>());
	}
	std::vector<AltInfo>& alternates = config.interfaces[slot->second];
	if (alternates.size() >= kMaxAlternates)
		return NULL;
	alternates.push_back(AltInfo());
	AltInfo& alt = alternates.back();
	alt.desc = desc;
	alt.desc.num_endpoints = 0;
	return &alt;
}


/* Parses one configuration descriptor set: the configuration, then its
   interfaces, endpoints and other descriptors in wire order. */
static void
ParseConfiguration(const uint8_t* bytes, size_t length, CfgInfo& config)
{
	CopyDescriptor(&config.desc, sizeof(config.desc), bytes, bytes[0]);
	std::map<uint8, size_t> slots;
	AltInfo* current = NULL;
	for (size_t at = bytes[0]; at + 2 <= length; ) {
		size_t size = bytes[at];
		uint8 type = bytes[at + 1];
		if (size < 2 || at + size > length)
			break;
		if (type == USB_DESCRIPTOR_INTERFACE)
			current = AddAlternate(config, slots, bytes + at, size);
		else if (current != NULL && type == USB_DESCRIPTOR_ENDPOINT) {
			if (current->endpoints.size() < kMaxEndpoints) {
				usb_endpoint_descriptor endpoint;
				CopyDescriptor(&endpoint, sizeof(endpoint), bytes + at, size);
				current->endpoints.push_back(endpoint);
				current->desc.num_endpoints = current->endpoints.size();
			}
		} else if (current != NULL) {
			current->extras.push_back(
				std::vector<uint8_t>(bytes + at, bytes + at + size));
		}
		at += size;
	}
	config.desc.number_interfaces = config.interfaces.size();
}


/* Parses what a usbfs node reads back: the device descriptor, then each
   configuration descriptor set. */
static status_t
ParseDescriptors(const std::vector<uint8_t>& bytes,
	usb_device_descriptor& device, std::vector<CfgInfo>& configs)
{
	if (bytes.size() < sizeof(device) || bytes[1] != USB_DESCRIPTOR_DEVICE)
		return B_BAD_DATA;
	CopyDescriptor(&device, sizeof(device), &bytes[0], bytes[0]);

	size_t at = bytes[0];
	while (configs.size() < device.num_configurations
		&& configs.size() < kMaxConfigurations
		&& at + sizeof(usb_configuration_descriptor) <= bytes.size()
		&& bytes[at + 1] == USB_DESCRIPTOR_CONFIGURATION) {
		size_t total = bytes[at + 2] | (bytes[at + 3] << 8);
		if (total < bytes[at] || at + total > bytes.size())
			total = bytes.size() - at;
		configs.push_back(CfgInfo());
		ParseConfiguration(&bytes[at], total, configs.back());
		at += total;
	}
	device.num_configurations = configs.size();
	return B_OK;
}


static status_t
EnsureClaim(const BUSBDevice* device, int interfaceNumber)
{
	std::lock_guard<std::mutex> lock(gDeviceLock);
	std::map<const BUSBDevice*, DevState*>::iterator it = gDevices.find(device);
	if (it == gDevices.end() || it->second->fd < 0)
		return B_ERROR;
	if (it->second->claimed.count(interfaceNumber) != 0)
		return B_OK;
	status_t status = usbfs::Claim(it->second->fd, interfaceNumber);
	if (status != B_OK)
		return status;
	it->second->claimed.insert(interfaceNumber);
	return B_OK;
}


/* Releases every interface this object claimed. */
static void
ReleaseClaims(DevState* state)
{
	for (std::set<int>::iterator it = state->claimed.begin();
			it != state->claimed.end(); ++it) {
		usbfs::Release(state->fd, *it);
	}
	state->claimed.clear();
}


static int
FdOf(const BUSBDevice* device)
{
	DevState* state = StateOf(device);
	if (state == NULL)
		return -1;
	return state->fd;
}


/* UTF-16LE string descriptor payload to a new UTF-8 string. */
static char*
Utf8FromUtf16(const uint8_t* text, size_t bytes)
{
	std::string out;
	for (size_t i = 0; i + 1 < bytes; i += 2) {
		uint32 unit = text[i] | (text[i + 1] << 8);
		if (unit >= 0xd800 && unit < 0xdc00 && i + 3 < bytes) {
			uint32 low = text[i + 2] | (text[i + 3] << 8);
			if (low >= 0xdc00 && low < 0xe000) {
				unit = 0x10000 + ((unit - 0xd800) << 10) + (low - 0xdc00);
				i += 2;
			}
		}
		if (unit < 0x80)
			out += (char)unit;
		else if (unit < 0x800) {
			out += (char)(0xc0 | (unit >> 6));
			out += (char)(0x80 | (unit & 0x3f));
		} else if (unit < 0x10000) {
			out += (char)(0xe0 | (unit >> 12));
			out += (char)(0x80 | ((unit >> 6) & 0x3f));
			out += (char)(0x80 | (unit & 0x3f));
		} else {
			out += (char)(0xf0 | (unit >> 18));
			out += (char)(0x80 | ((unit >> 12) & 0x3f));
			out += (char)(0x80 | ((unit >> 6) & 0x3f));
			out += (char)(0x80 | (unit & 0x3f));
		}
	}
	char* copy = new(std::nothrow) char[out.size() + 1];
	if (copy != NULL)
		memcpy(copy, out.c_str(), out.size() + 1);
	return copy;
}


/* Reads a string descriptor with a bounded wait. */
static ssize_t
ReadString(int fd, uint8 index, uint16 language, uint8_t* buffer,
	uint16 length)
{
	return usbfs::Control(fd, USB_REQTYPE_DEVICE_IN, USB_REQUEST_GET_DESCRIPTOR,
		(uint16)((USB_DESCRIPTOR_STRING << 8) | index), language, length,
		buffer, kStringTimeoutMs);
}


// #pragma mark - BUSBDevice


BUSBDevice::BUSBDevice(const char* path)
	:
	fPath(NULL),
	fRawFD(-1),
	fConfigurations(NULL),
	fActiveConfiguration(0),
	fManufacturerString(NULL),
	fProductString(NULL),
	fSerialNumberString(NULL)
{
	memset(&fDescriptor, 0, sizeof(fDescriptor));
	if (path != NULL)
		SetTo(path);
}


BUSBDevice::~BUSBDevice()
{
	Unset();
}


status_t
BUSBDevice::InitCheck()
{
	return fDescriptor.length != 0 ? B_OK : B_ERROR;
}


status_t
BUSBDevice::SetTo(const char* path)
{
	Unset();
	if (path == NULL)
		return B_BAD_VALUE;

	usbfs::DeviceId id;
	if (!usbfs::ParsePath(path, &id))
		return B_BAD_VALUE;

	DevState* state = new(std::nothrow) DevState;
	if (state == NULL)
		return B_NO_MEMORY;
	state->fd = usbfs::Open(id);
	std::vector<uint8_t> bytes;
	status_t status = state->fd < 0 ? B_ENTRY_NOT_FOUND
		: usbfs::ReadDescriptors(state->fd, &bytes);
	if (status == B_OK)
		status = ParseDescriptors(bytes, fDescriptor, state->configs);
	std::string node = usbfs::NodePath(id);
	fPath = status == B_OK ? strdup(node.c_str()) : NULL;
	if (status == B_OK && fPath == NULL)
		status = B_NO_MEMORY;
	if (status != B_OK) {
		if (state->fd >= 0)
			close(state->fd);
		delete state;
		memset(&fDescriptor, 0, sizeof(fDescriptor));
		return status;
	}
	fRawFD = state->fd;

	int current = usbfs::ActiveConfigurationValue(id);
	for (uint32 i = 0; i < state->configs.size(); i++) {
		if (state->configs[i].desc.configuration_value == current) {
			fActiveConfiguration = i;
			break;
		}
	}

	{
		std::lock_guard<std::mutex> lock(gDeviceLock);
		gDevices[this] = state;
	}

	if (fDescriptor.num_configurations == 0)
		return B_OK;

	fConfigurations = new(std::nothrow) BUSBConfiguration*[fDescriptor.num_configurations];
	if (fConfigurations == NULL) {
		Unset();
		return B_NO_MEMORY;
	}
	memset(fConfigurations, 0,
		sizeof(BUSBConfiguration*) * fDescriptor.num_configurations);
	for (uint32 i = 0; i < fDescriptor.num_configurations; i++) {
		fConfigurations[i] = new(std::nothrow) BUSBConfiguration(this, i,
			fRawFD);
	}
	return B_OK;
}


void
BUSBDevice::Unset()
{
	if (fConfigurations != NULL) {
		for (uint32 i = 0; i < fDescriptor.num_configurations; i++)
			delete fConfigurations[i];
		delete[] fConfigurations;
		fConfigurations = NULL;
	}

	DevState* state = NULL;
	{
		std::lock_guard<std::mutex> lock(gDeviceLock);
		std::map<const BUSBDevice*, DevState*>::iterator it = gDevices.find(this);
		if (it != gDevices.end()) {
			state = it->second;
			gDevices.erase(it);
		}
	}
	if (state != NULL) {
		if (state->fd >= 0) {
			ReleaseClaims(state);
			close(state->fd);
		}
		delete state;
	}

	free(fPath);
	fPath = NULL;
	delete[] fManufacturerString;
	delete[] fProductString;
	delete[] fSerialNumberString;
	fManufacturerString = NULL;
	fProductString = NULL;
	fSerialNumberString = NULL;
	fActiveConfiguration = 0;
	fRawFD = -1;
	memset(&fDescriptor, 0, sizeof(fDescriptor));
}


const char*
BUSBDevice::Location() const
{
	// "/dev/bus/usb/" is 13 characters. The bus/address starts at index 12.
	if (fPath == NULL || strlen(fPath) < 13)
		return NULL;
	return &fPath[12];
}


bool
BUSBDevice::IsHub() const
{
	return fDescriptor.device_class == 0x09;
}


uint16 BUSBDevice::USBVersion() const { return fDescriptor.usb_version; }
uint8 BUSBDevice::Class() const { return fDescriptor.device_class; }
uint8 BUSBDevice::Subclass() const { return fDescriptor.device_subclass; }
uint8 BUSBDevice::Protocol() const { return fDescriptor.device_protocol; }
uint8 BUSBDevice::MaxEndpoint0PacketSize() const { return fDescriptor.max_packet_size_0; }
uint16 BUSBDevice::VendorID() const { return fDescriptor.vendor_id; }
uint16 BUSBDevice::ProductID() const { return fDescriptor.product_id; }
uint16 BUSBDevice::Version() const { return fDescriptor.device_version; }


static const char*
CachedString(char*& slot, uint8 index, const BUSBDevice* device)
{
	if (index == 0)
		return "";
	if (slot != NULL)
		return slot;
	slot = device->DecodeStringDescriptor(index);
	if (slot == NULL)
		return "";
	return slot;
}


const char*
BUSBDevice::ManufacturerString() const
{
	return CachedString(fManufacturerString, fDescriptor.manufacturer, this);
}


const char*
BUSBDevice::ProductString() const
{
	return CachedString(fProductString, fDescriptor.product, this);
}


const char*
BUSBDevice::SerialNumberString() const
{
	return CachedString(fSerialNumberString, fDescriptor.serial_number, this);
}


const usb_device_descriptor*
BUSBDevice::Descriptor() const
{
	return &fDescriptor;
}


size_t
BUSBDevice::GetStringDescriptor(uint32 index, usb_string_descriptor* descriptor,
	size_t length) const
{
	if (descriptor == NULL || length == 0)
		return B_BAD_VALUE;
	int fd = FdOf(this);
	if (fd < 0)
		return 0;
	if (length > 0xffff)
		length = 0xffff;
	ssize_t got = ReadString(fd, (uint8)index, kEnglishUS,
		(uint8_t*)descriptor, (uint16)length);
	if (got < 0)
		return 0;
	return (size_t)got;
}


char*
BUSBDevice::DecodeStringDescriptor(uint32 index) const
{
	if (index == 0)
		return NULL;
	int fd = FdOf(this);
	if (fd < 0)
		return NULL;

	// String 0 lists the languages. Ask in the first one.
	uint8_t buffer[256];
	uint16 language = kEnglishUS;
	ssize_t got = ReadString(fd, 0, 0, buffer, sizeof(buffer));
	if (got >= 4)
		language = buffer[2] | (buffer[3] << 8);

	got = ReadString(fd, (uint8)index, language, buffer, sizeof(buffer));
	if (got < 2 || buffer[1] != USB_DESCRIPTOR_STRING)
		return NULL;
	size_t size = buffer[0] < got ? buffer[0] : (size_t)got;
	return Utf8FromUtf16(buffer + 2, size - 2);
}


size_t
BUSBDevice::GetDescriptor(uint8 type, uint8 index, uint16 languageID,
	void* data, size_t length) const
{
	if (length > 0 && data == NULL)
		return B_BAD_VALUE;
	int fd = FdOf(this);
	if (fd < 0)
		return 0;
	if (length > 0xffff)
		length = 0xffff;
	ssize_t got = usbfs::Control(fd, USB_REQTYPE_DEVICE_IN,
		USB_REQUEST_GET_DESCRIPTOR, (uint16)((type << 8) | index), languageID,
		(uint16)length, data, 0);
	if (got < 0)
		return 0;
	return (size_t)got;
}


uint32
BUSBDevice::CountConfigurations() const
{
	return fDescriptor.num_configurations;
}


const BUSBConfiguration*
BUSBDevice::ConfigurationAt(uint32 index) const
{
	if (index >= fDescriptor.num_configurations || fConfigurations == NULL)
		return NULL;
	return fConfigurations[index];
}


const BUSBConfiguration*
BUSBDevice::ActiveConfiguration() const
{
	if (fConfigurations == NULL
		|| fActiveConfiguration >= fDescriptor.num_configurations)
		return NULL;
	return fConfigurations[fActiveConfiguration];
}


status_t
BUSBDevice::SetConfiguration(const BUSBConfiguration* configuration)
{
	if (configuration == NULL
		|| configuration->Index() >= fDescriptor.num_configurations)
		return B_BAD_VALUE;
	int fd = FdOf(this);
	if (fd < 0)
		return B_ERROR;

	{
		std::lock_guard<std::mutex> lock(gDeviceLock);
		std::map<const BUSBDevice*, DevState*>::iterator it = gDevices.find(this);
		if (it != gDevices.end())
			ReleaseClaims(it->second);
	}

	uint8 value = configuration->Descriptor()->configuration_value;
	status_t status = usbfs::SetConfiguration(fd, value);
	if (status != B_OK)
		return status;
	fActiveConfiguration = configuration->Index();
	return B_OK;
}


ssize_t
BUSBDevice::ControlTransfer(uint8 requestType, uint8 request, uint16 value,
	uint16 index, uint16 length, void* data) const
{
	if (length > 0 && data == NULL)
		return B_BAD_VALUE;
	int fd = FdOf(this);
	if (fd < 0)
		return B_ERROR;
	return usbfs::Control(fd, requestType, request, value, index, length,
		data, 0);
}


void BUSBDevice::_ReservedUSBDevice1() {}
void BUSBDevice::_ReservedUSBDevice2() {}
void BUSBDevice::_ReservedUSBDevice3() {}
void BUSBDevice::_ReservedUSBDevice4() {}
void BUSBDevice::_ReservedUSBDevice5() {}


// #pragma mark - BUSBConfiguration


BUSBConfiguration::BUSBConfiguration(BUSBDevice* device, uint32 index, int rawFD)
	:
	fDevice(device),
	fIndex(index),
	fRawFD(rawFD),
	fInterfaces(NULL),
	fConfigurationString(NULL)
{
	memset(&fDescriptor, 0, sizeof(fDescriptor));
	const CfgInfo* cfg = ConfigOf(device, index);
	if (cfg != NULL)
		fDescriptor = cfg->desc;
	if (fDescriptor.number_interfaces == 0)
		return;

	fInterfaces = new(std::nothrow) BUSBInterface*[fDescriptor.number_interfaces];
	if (fInterfaces == NULL)
		return;
	memset(fInterfaces, 0, sizeof(BUSBInterface*) * fDescriptor.number_interfaces);
	for (uint32 i = 0; i < fDescriptor.number_interfaces; i++) {
		fInterfaces[i] = new(std::nothrow) BUSBInterface(this, i,
			kActiveAlternate, rawFD);
	}
}


BUSBConfiguration::~BUSBConfiguration()
{
	delete[] fConfigurationString;
	if (fInterfaces != NULL) {
		for (uint32 i = 0; i < fDescriptor.number_interfaces; i++)
			delete fInterfaces[i];
		delete[] fInterfaces;
	}
}


uint32 BUSBConfiguration::Index() const { return fIndex; }
const BUSBDevice* BUSBConfiguration::Device() const { return fDevice; }


const char*
BUSBConfiguration::ConfigurationString() const
{
	return CachedString(fConfigurationString, fDescriptor.configuration, fDevice);
}


const usb_configuration_descriptor*
BUSBConfiguration::Descriptor() const
{
	return &fDescriptor;
}


uint32
BUSBConfiguration::CountInterfaces() const
{
	return fDescriptor.number_interfaces;
}


const BUSBInterface*
BUSBConfiguration::InterfaceAt(uint32 index) const
{
	if (index >= fDescriptor.number_interfaces || fInterfaces == NULL)
		return NULL;
	return fInterfaces[index];
}


// #pragma mark - BUSBInterface


BUSBInterface::BUSBInterface(BUSBConfiguration* config, uint32 index,
	uint32 alternate, int rawFD)
	:
	fConfiguration(config),
	fIndex(index),
	fAlternate(alternate == kActiveAlternate ? 0 : alternate),
	fRawFD(rawFD),
	fEndpoints(NULL),
	fAlternateCount(0),
	fAlternates(NULL),
	fInterfaceString(NULL)
{
	memset(&fDescriptor, 0, sizeof(fDescriptor));
	_UpdateDescriptorAndEndpoints();
}


BUSBInterface::~BUSBInterface()
{
	delete[] fInterfaceString;
	if (fEndpoints != NULL) {
		for (uint32 i = 0; i < fDescriptor.num_endpoints; i++)
			delete fEndpoints[i];
		delete[] fEndpoints;
	}
	if (fAlternates != NULL) {
		for (uint32 i = 0; i < fAlternateCount; i++)
			delete fAlternates[i];
		delete[] fAlternates;
	}
}


uint32 BUSBInterface::Index() const { return fIndex; }
uint32 BUSBInterface::AlternateIndex() const { return fAlternate; }
const BUSBConfiguration* BUSBInterface::Configuration() const { return fConfiguration; }
const BUSBDevice* BUSBInterface::Device() const { return fConfiguration->Device(); }
uint8 BUSBInterface::Class() const { return fDescriptor.interface_class; }
uint8 BUSBInterface::Subclass() const { return fDescriptor.interface_subclass; }
uint8 BUSBInterface::Protocol() const { return fDescriptor.interface_protocol; }


const char*
BUSBInterface::InterfaceString() const
{
	return CachedString(fInterfaceString, fDescriptor.interface, Device());
}


const usb_interface_descriptor*
BUSBInterface::Descriptor() const
{
	return &fDescriptor;
}


status_t
BUSBInterface::OtherDescriptorAt(uint32 index, usb_descriptor* descriptor,
	size_t length) const
{
	if (length == 0 || descriptor == NULL)
		return B_BAD_VALUE;
	const AltInfo* alt = AltOf(Device(), fConfiguration->Index(), fIndex, fAlternate);
	if (alt == NULL || index >= alt->extras.size())
		return B_ERROR;
	size_t copy = alt->extras[index].size();
	if (copy > length)
		copy = length;
	memcpy(descriptor, &alt->extras[index][0], copy);
	return B_OK;
}


uint32
BUSBInterface::CountEndpoints() const
{
	return fDescriptor.num_endpoints;
}


const BUSBEndpoint*
BUSBInterface::EndpointAt(uint32 index) const
{
	if (index >= fDescriptor.num_endpoints || fEndpoints == NULL)
		return NULL;
	return fEndpoints[index];
}


uint32
BUSBInterface::CountAlternates() const
{
	const CfgInfo* cfg = ConfigOf(Device(), fConfiguration->Index());
	if (cfg == NULL || fIndex >= cfg->interfaces.size()
		|| cfg->interfaces[fIndex].empty())
		return 1;
	return (uint32)cfg->interfaces[fIndex].size();
}


const BUSBInterface*
BUSBInterface::AlternateAt(uint32 alternateIndex) const
{
	if (fAlternates != NULL) {
		if (alternateIndex >= fAlternateCount)
			return NULL;
		return fAlternates[alternateIndex];
	}

	fAlternateCount = CountAlternates();
	if (alternateIndex >= fAlternateCount)
		return NULL;

	fAlternates = new(std::nothrow) BUSBInterface*[fAlternateCount];
	if (fAlternates == NULL)
		return NULL;
	memset(fAlternates, 0, sizeof(BUSBInterface*) * fAlternateCount);
	for (uint32 i = 0; i < fAlternateCount; i++) {
		fAlternates[i] = new(std::nothrow) BUSBInterface(fConfiguration,
			fIndex, i, fRawFD);
	}
	return fAlternates[alternateIndex];
}


uint32
BUSBInterface::ActiveAlternateIndex() const
{
	return fAlternate;
}


status_t
BUSBInterface::SetAlternate(uint32 alternateIndex)
{
	const AltInfo* alt = AltOf(Device(), fConfiguration->Index(), fIndex,
		alternateIndex);
	if (alt == NULL)
		return B_BAD_VALUE;
	int fd = FdOf(Device());
	if (fd < 0)
		return B_ERROR;
	status_t status = EnsureClaim(Device(), alt->desc.interface_number);
	if (status == B_OK) {
		status = usbfs::SetInterface(fd, alt->desc.interface_number,
			alt->desc.alternate_setting);
	}
	if (status != B_OK)
		return status;
	fAlternate = alternateIndex;
	_UpdateDescriptorAndEndpoints();
	return B_OK;
}


void
BUSBInterface::_UpdateDescriptorAndEndpoints()
{
	uint32 oldCount = fDescriptor.num_endpoints;
	if (fEndpoints != NULL) {
		for (uint32 i = 0; i < oldCount; i++)
			delete fEndpoints[i];
		delete[] fEndpoints;
		fEndpoints = NULL;
	}

	memset(&fDescriptor, 0, sizeof(fDescriptor));
	const AltInfo* alt = AltOf(Device(), fConfiguration->Index(), fIndex, fAlternate);
	if (alt == NULL)
		return;
	fDescriptor = alt->desc;
	if (fDescriptor.num_endpoints == 0)
		return;

	fEndpoints = new(std::nothrow) BUSBEndpoint*[fDescriptor.num_endpoints];
	if (fEndpoints == NULL)
		return;
	memset(fEndpoints, 0, sizeof(BUSBEndpoint*) * fDescriptor.num_endpoints);
	for (uint32 i = 0; i < fDescriptor.num_endpoints; i++)
		fEndpoints[i] = new(std::nothrow) BUSBEndpoint(this, i, fRawFD);
}


// #pragma mark - BUSBEndpoint


BUSBEndpoint::BUSBEndpoint(BUSBInterface* interface, uint32 index, int rawFD)
	:
	fInterface(interface),
	fIndex(index),
	fRawFD(rawFD)
{
	memset(&fDescriptor, 0, sizeof(fDescriptor));
	const AltInfo* alt = AltOf(interface->Device(),
		interface->Configuration()->Index(), interface->Index(),
		interface->AlternateIndex());
	if (alt == NULL || index >= alt->endpoints.size())
		return;
	fDescriptor = alt->endpoints[index];
}


BUSBEndpoint::~BUSBEndpoint()
{
}


uint32 BUSBEndpoint::Index() const { return fIndex; }
const BUSBInterface* BUSBEndpoint::Interface() const { return fInterface; }
const BUSBConfiguration* BUSBEndpoint::Configuration() const { return fInterface->Configuration(); }
const BUSBDevice* BUSBEndpoint::Device() const { return fInterface->Device(); }


bool
BUSBEndpoint::IsBulk() const
{
	return (fDescriptor.attributes & USB_ENDPOINT_ATTR_MASK) == USB_ENDPOINT_ATTR_BULK;
}


bool
BUSBEndpoint::IsInterrupt() const
{
	return (fDescriptor.attributes & USB_ENDPOINT_ATTR_MASK) == USB_ENDPOINT_ATTR_INTERRUPT;
}


bool
BUSBEndpoint::IsIsochronous() const
{
	return (fDescriptor.attributes & USB_ENDPOINT_ATTR_MASK) == USB_ENDPOINT_ATTR_ISOCHRONOUS;
}


bool
BUSBEndpoint::IsControl() const
{
	return (fDescriptor.attributes & USB_ENDPOINT_ATTR_MASK) == USB_ENDPOINT_ATTR_CONTROL;
}


bool
BUSBEndpoint::IsInput() const
{
	return (fDescriptor.endpoint_address & USB_ENDPOINT_ADDR_DIR_IN) != 0;
}


bool
BUSBEndpoint::IsOutput() const
{
	return !IsInput();
}


uint16 BUSBEndpoint::MaxPacketSize() const { return fDescriptor.max_packet_size; }
uint8 BUSBEndpoint::Interval() const { return fDescriptor.interval; }


const usb_endpoint_descriptor*
BUSBEndpoint::Descriptor() const
{
	return &fDescriptor;
}


ssize_t
BUSBEndpoint::ControlTransfer(uint8 requestType, uint8 request, uint16 value,
	uint16 index, uint16 length, void* data) const
{
	return Device()->ControlTransfer(requestType, request, value, index, length, data);
}


static ssize_t
DataTransfer(const BUSBEndpoint* endpoint, void* data, size_t length)
{
	if (length > 0 && data == NULL)
		return B_BAD_VALUE;
	const BUSBDevice* device = endpoint->Device();
	int fd = FdOf(device);
	if (fd < 0)
		return B_ERROR;
	int interfaceNumber = endpoint->Interface()->Descriptor()->interface_number;
	status_t status = EnsureClaim(device, interfaceNumber);
	if (status != B_OK)
		return status;
	// usbfs runs an interrupt transfer when the endpoint is an interrupt
	// endpoint, a bulk transfer otherwise.
	return usbfs::Bulk(fd, endpoint->Descriptor()->endpoint_address, data,
		length, 0);
}


ssize_t
BUSBEndpoint::InterruptTransfer(void* data, size_t length) const
{
	return DataTransfer(this, data, length);
}


ssize_t
BUSBEndpoint::BulkTransfer(void* data, size_t length) const
{
	return DataTransfer(this, data, length);
}


ssize_t
BUSBEndpoint::IsochronousTransfer(void* data, size_t length,
	usb_iso_packet_descriptor* packetDescriptors, uint32 packetCount) const
{
	if (packetCount == 0 || packetDescriptors == NULL)
		return B_BAD_VALUE;
	if (length > 0 && data == NULL)
		return B_BAD_VALUE;

	size_t sum = 0;
	for (uint32 i = 0; i < packetCount; i++) {
		if (packetDescriptors[i].request_length < 0)
			return B_BAD_VALUE;
		sum += (size_t)packetDescriptors[i].request_length;
	}
	if (sum > length)
		return B_BAD_VALUE;

	const BUSBDevice* device = Device();
	DevState* state = StateOf(device);
	if (state == NULL || state->fd < 0)
		return B_ERROR;
	status_t status = EnsureClaim(device,
		Interface()->Descriptor()->interface_number);
	if (status != B_OK)
		return status;

	// Reaping takes any finished URB on the fd, so one transfer at a time.
	std::lock_guard<std::mutex> lock(state->isoLock);
	return usbfs::Isochronous(state->fd, fDescriptor.endpoint_address, data,
		sum, packetDescriptors, packetCount, kIsoTimeoutMs);
}


bool
BUSBEndpoint::IsStalled() const
{
	uint16 status = 0;
	Device()->ControlTransfer(USB_REQTYPE_ENDPOINT_IN, USB_REQUEST_GET_STATUS,
		USB_FEATURE_ENDPOINT_HALT, fDescriptor.endpoint_address, sizeof(status), &status);
	return status != 0;
}


status_t
BUSBEndpoint::ClearStall() const
{
	int fd = FdOf(Device());
	if (fd < 0)
		return B_ERROR;
	status_t status = EnsureClaim(Device(),
		Interface()->Descriptor()->interface_number);
	if (status != B_OK)
		return status;
	return usbfs::ClearHalt(fd, fDescriptor.endpoint_address);
}


// #pragma mark - BUSBRoster


static const int kRescanMs = 1000;


struct RosterState {
	BUSBRoster*						roster;
	std::atomic<bool>				running;
	std::thread						thread;
	std::map<uint32, BUSBDevice*>	held;
	int								uevents;
	int								wake;

	RosterState()
		:
		roster(NULL),
		running(false),
		uevents(-1),
		wake(-1)
	{
	}
};


static uint32
KeyOf(const usbfs::DeviceId& id)
{
	return (uint32(id.bus) << 8) | uint32(id.address);
}


/* Hands a newly seen device to the roster. */
static void
Arrived(RosterState* state, const usbfs::DeviceId& id)
{
	uint32 key = KeyOf(id);
	if (state->held.find(key) != state->held.end())
		return;
	std::string path = usbfs::NodePath(id);
	BUSBDevice* device = new(std::nothrow) BUSBDevice(path.c_str());
	if (device == NULL)
		return;
	if (device->InitCheck() != B_OK
		|| state->roster->DeviceAdded(device) != B_OK) {
		delete device;
		return;
	}
	state->held[key] = device;
}


/* Tells the roster that a device it kept is gone. */
static void
Left(RosterState* state, const usbfs::DeviceId& id)
{
	std::map<uint32, BUSBDevice*>::iterator it = state->held.find(KeyOf(id));
	if (it == state->held.end())
		return;
	BUSBDevice* device = it->second;
	state->held.erase(it);
	state->roster->DeviceRemoved(device);
	delete device;
}


/* Compares the device nodes with the devices held, both ways. */
static void
Scan(RosterState* state)
{
	std::vector<usbfs::DeviceId> present = usbfs::ListDevices();
	std::set<uint32> seen;
	for (const usbfs::DeviceId& id : present) {
		seen.insert(KeyOf(id));
		Arrived(state, id);
	}
	std::vector<usbfs::DeviceId> gone;
	for (std::map<uint32, BUSBDevice*>::iterator it = state->held.begin();
			it != state->held.end(); ++it) {
		if (seen.count(it->first) == 0) {
			gone.push_back(usbfs::DeviceId{ (int)((it->first >> 8) & 0xff),
				(int)(it->first & 0xff) });
		}
	}
	for (const usbfs::DeviceId& id : gone)
		Left(state, id);
}


/* Reads every queued uevent and passes on the USB device ones. */
static void
DrainUevents(RosterState* state)
{
	usbfs::Uevent event;
	int result;
	while ((result = usbfs::ReadUevent(state->uevents, &event)) >= 0) {
		if (result == 0)
			continue;
		if (event.added)
			Arrived(state, event.id);
		else
			Left(state, event.id);
	}
}


/* Waits on the uevent socket, or rescans now and then without one. The
   wake eventfd ends the wait when Stop() runs. */
static void
RosterThread(RosterState* state)
{
	while (state->running.load()) {
		struct pollfd fds[2] = {
			{ state->wake, POLLIN, 0 },
			{ state->uevents, POLLIN, 0 } };
		int count = state->uevents >= 0 ? 2 : 1;
		int ready = poll(fds, count, state->uevents >= 0 ? -1 : kRescanMs);
		if (!state->running.load())
			break;
		if (ready < 0)
			continue;
		if (state->uevents < 0)
			Scan(state);
		else if ((fds[1].revents & POLLIN) != 0)
			DrainUevents(state);
	}
}


BUSBRoster::BUSBRoster()
	:
	fLooper(NULL)
{
}


BUSBRoster::~BUSBRoster()
{
	Stop();
}


void
BUSBRoster::Start()
{
	if (fLooper != NULL)
		return;

	RosterState* state = new(std::nothrow) RosterState;
	if (state == NULL)
		return;
	state->wake = eventfd(0, EFD_CLOEXEC);
	if (state->wake < 0) {
		delete state;
		return;
	}
	state->roster = this;
	state->running.store(true);
	fLooper = state;

	// Open the socket before the first scan, so no arrival falls between.
	state->uevents = usbfs::OpenUevents();
	Scan(state);

	try {
		state->thread = std::thread(RosterThread, state);
	} catch (...) {
		Stop();
	}
}


void
BUSBRoster::Stop()
{
	RosterState* state = static_cast<RosterState*>(fLooper);
	if (state == NULL)
		return;
	fLooper = NULL;

	state->running.store(false);
	uint64_t one = 1;
	if (write(state->wake, &one, sizeof(one)) < 0) {
		// The thread still sees running == false at its next wake.
	}
	if (state->thread.joinable())
		state->thread.join();

	for (std::map<uint32, BUSBDevice*>::iterator it = state->held.begin();
			it != state->held.end(); ++it) {
		state->roster->DeviceRemoved(it->second);
		delete it->second;
	}
	state->held.clear();
	if (state->uevents >= 0)
		close(state->uevents);
	close(state->wake);
	delete state;
}


void BUSBRoster::_ReservedUSBRoster1() {}
void BUSBRoster::_ReservedUSBRoster2() {}
void BUSBRoster::_ReservedUSBRoster3() {}
void BUSBRoster::_ReservedUSBRoster4() {}
void BUSBRoster::_ReservedUSBRoster5() {}
