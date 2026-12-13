// BUSBRoster and BUSBDevice on libusb. Linux already enumerates the bus and
// owns the host controller. This is not the Haiku usb_raw driver and it does
// not detach kernel drivers.

#include <USBKit.h>

#include <atomic>
#include <condition_variable>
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

#include <libusb.h>


static const uint32 kActiveAlternate = 0xffffffff;
static const uint32 kMaxConfigurations = 16;
static const uint32 kMaxInterfaces = 32;
static const uint32 kMaxAlternates = 16;
static const uint32 kMaxEndpoints = 32;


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
	libusb_device*						dev;
	libusb_device_handle*				handle;
	std::vector<CfgInfo>				configs;
	std::set<int>						claimed;

	DevState()
		:
		dev(NULL),
		handle(NULL)
	{
	}
};


static std::mutex gDeviceLock;
static std::map<const BUSBDevice*, DevState*> gDevices;


static libusb_context*
Context()
{
	static std::once_flag once;
	static libusb_context* ctx = NULL;
	std::call_once(once, []() {
		if (libusb_init(&ctx) != 0)
			ctx = NULL;
	});
	return ctx;
}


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


static bool
ParseBusAddress(const char* path, int* bus, int* address)
{
	if (path == NULL)
		return false;
	const char* prefix = "/dev/bus/usb/";
	size_t prefixLength = strlen(prefix);
	if (strncmp(path, prefix, prefixLength) == 0)
		path += prefixLength;
	if (*path == '/')
		path++;
	int parsedBus = 0;
	int parsedAddress = 0;
	if (sscanf(path, "%d/%d", &parsedBus, &parsedAddress) != 2)
		return false;
	if (parsedBus < 0 || parsedAddress < 0)
		return false;
	*bus = parsedBus;
	*address = parsedAddress;
	return true;
}


static libusb_device*
FindDevice(int bus, int address)
{
	libusb_context* ctx = Context();
	if (ctx == NULL)
		return NULL;

	libusb_device** list = NULL;
	ssize_t count = libusb_get_device_list(ctx, &list);
	libusb_device* found = NULL;
	if (count >= 0) {
		for (ssize_t i = 0; i < count; i++) {
			if (libusb_get_bus_number(list[i]) == bus
				&& libusb_get_device_address(list[i]) == address) {
				found = libusb_ref_device(list[i]);
				break;
			}
		}
		libusb_free_device_list(list, 1);
	}
	return found;
}


static usb_endpoint_descriptor
FillEndpoint(const libusb_endpoint_descriptor& in)
{
	usb_endpoint_descriptor out;
	memset(&out, 0, sizeof(out));
	out.length = in.bLength;
	out.descriptor_type = in.bDescriptorType;
	out.endpoint_address = in.bEndpointAddress;
	out.attributes = in.bmAttributes;
	out.max_packet_size = in.wMaxPacketSize;
	out.interval = in.bInterval;
	return out;
}


static void
FillAlternate(AltInfo& out, const libusb_interface_descriptor& in)
{
	memset(&out.desc, 0, sizeof(out.desc));
	out.desc.length = in.bLength;
	out.desc.descriptor_type = in.bDescriptorType;
	out.desc.interface_number = in.bInterfaceNumber;
	out.desc.alternate_setting = in.bAlternateSetting;
	out.desc.interface_class = in.bInterfaceClass;
	out.desc.interface_subclass = in.bInterfaceSubClass;
	out.desc.interface_protocol = in.bInterfaceProtocol;
	out.desc.interface = in.iInterface;

	uint8 endpointCount = in.bNumEndpoints;
	if (endpointCount > kMaxEndpoints)
		endpointCount = kMaxEndpoints;
	out.desc.num_endpoints = endpointCount;
	for (uint8 i = 0; i < endpointCount; i++)
		out.endpoints.push_back(FillEndpoint(in.endpoint[i]));

	const uint8* extra = in.extra;
	int left = in.extra_length;
	while (extra != NULL && left >= 2) {
		int length = extra[0];
		if (length < 2 || length > left)
			break;
		out.extras.push_back(std::vector<uint8_t>(extra, extra + length));
		extra += length;
		left -= length;
	}
}


static void
LoadConfigs(DevState& state, uint8 count)
{
	if (count > kMaxConfigurations)
		count = kMaxConfigurations;
	state.configs.resize(count);
	for (uint8 i = 0; i < count; i++) {
		libusb_config_descriptor* cfg = NULL;
		if (libusb_get_config_descriptor(state.dev, i, &cfg) != 0 || cfg == NULL)
			continue;

		CfgInfo& out = state.configs[i];
		memset(&out.desc, 0, sizeof(out.desc));
		out.desc.length = cfg->bLength;
		out.desc.descriptor_type = cfg->bDescriptorType;
		out.desc.total_length = cfg->wTotalLength;
		out.desc.configuration_value = cfg->bConfigurationValue;
		out.desc.configuration = cfg->iConfiguration;
		out.desc.attributes = cfg->bmAttributes;
		out.desc.max_power = cfg->MaxPower;

		uint8 interfaceCount = cfg->bNumInterfaces;
		if (interfaceCount > kMaxInterfaces)
			interfaceCount = kMaxInterfaces;
		out.desc.number_interfaces = interfaceCount;
		out.interfaces.resize(interfaceCount);
		for (uint8 interface = 0; interface < interfaceCount; interface++) {
			uint8 altCount = cfg->interface[interface].num_altsetting;
			if (altCount > kMaxAlternates)
				altCount = kMaxAlternates;
			out.interfaces[interface].resize(altCount);
			for (uint8 alt = 0; alt < altCount; alt++) {
				FillAlternate(out.interfaces[interface][alt],
					cfg->interface[interface].altsetting[alt]);
			}
		}
		libusb_free_config_descriptor(cfg);
	}
}


static status_t
EnsureClaim(const BUSBDevice* device, int interfaceNumber)
{
	std::lock_guard<std::mutex> lock(gDeviceLock);
	std::map<const BUSBDevice*, DevState*>::iterator it = gDevices.find(device);
	if (it == gDevices.end() || it->second->handle == NULL)
		return B_ERROR;
	if (it->second->claimed.count(interfaceNumber) != 0)
		return B_OK;
	// Leave the kernel driver attached. A busy interface stays busy.
	int rc = libusb_claim_interface(it->second->handle, interfaceNumber);
	if (rc != 0)
		return B_ERROR;
	it->second->claimed.insert(interfaceNumber);
	return B_OK;
}


static libusb_device_handle*
HandleOf(const BUSBDevice* device)
{
	DevState* state = StateOf(device);
	if (state == NULL)
		return NULL;
	return state->handle;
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

	int bus = 0;
	int address = 0;
	if (!ParseBusAddress(path, &bus, &address))
		return B_BAD_VALUE;

	libusb_device* device = FindDevice(bus, address);
	if (device == NULL)
		return B_ERROR;

	libusb_device_descriptor raw;
	memset(&raw, 0, sizeof(raw));
	if (libusb_get_device_descriptor(device, &raw) != 0) {
		libusb_unref_device(device);
		return B_ERROR;
	}

	DevState* state = new(std::nothrow) DevState;
	if (state == NULL) {
		libusb_unref_device(device);
		return B_NO_MEMORY;
	}
	state->dev = device;
	if (libusb_open(device, &state->handle) != 0)
		state->handle = NULL;

	fDescriptor.length = raw.bLength;
	fDescriptor.descriptor_type = raw.bDescriptorType;
	fDescriptor.usb_version = raw.bcdUSB;
	fDescriptor.device_class = raw.bDeviceClass;
	fDescriptor.device_subclass = raw.bDeviceSubClass;
	fDescriptor.device_protocol = raw.bDeviceProtocol;
	fDescriptor.max_packet_size_0 = raw.bMaxPacketSize0;
	fDescriptor.vendor_id = raw.idVendor;
	fDescriptor.product_id = raw.idProduct;
	fDescriptor.device_version = raw.bcdDevice;
	fDescriptor.manufacturer = raw.iManufacturer;
	fDescriptor.product = raw.iProduct;
	fDescriptor.serial_number = raw.iSerialNumber;
	uint8 configCount = raw.bNumConfigurations;
	if (configCount > kMaxConfigurations)
		configCount = kMaxConfigurations;
	fDescriptor.num_configurations = configCount;
	LoadConfigs(*state, configCount);

	if (state->handle != NULL) {
		int current = 0;
		if (libusb_get_configuration(state->handle, &current) == 0 && current != 0) {
			for (uint32 i = 0; i < state->configs.size(); i++) {
				if (state->configs[i].desc.configuration_value == current) {
					fActiveConfiguration = i;
					break;
				}
			}
		}
	}

	fPath = strdup(path);
	if (fPath == NULL) {
		if (state->handle != NULL)
			libusb_close(state->handle);
		libusb_unref_device(device);
		delete state;
		memset(&fDescriptor, 0, sizeof(fDescriptor));
		return B_NO_MEMORY;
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
		fConfigurations[i] = new(std::nothrow) BUSBConfiguration(this, i, -1);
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
		if (state->handle != NULL) {
			for (std::set<int>::iterator it = state->claimed.begin();
				it != state->claimed.end(); ++it) {
				libusb_release_interface(state->handle, *it);
			}
			libusb_close(state->handle);
		}
		if (state->dev != NULL)
			libusb_unref_device(state->dev);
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
	libusb_device_handle* handle = HandleOf(this);
	if (handle == NULL)
		return 0;
	int rc = libusb_get_string_descriptor(handle, (uint8_t)index, 0x0409,
		(unsigned char*)descriptor, (int)length);
	if (rc < 0)
		return 0;
	return (size_t)rc;
}


char*
BUSBDevice::DecodeStringDescriptor(uint32 index) const
{
	if (index == 0)
		return NULL;
	libusb_device_handle* handle = HandleOf(this);
	if (handle == NULL)
		return NULL;
	unsigned char buffer[256];
	int rc = libusb_get_string_descriptor_ascii(handle, (uint8_t)index,
		buffer, sizeof(buffer));
	if (rc < 0)
		return NULL;
	char* text = new(std::nothrow) char[rc + 1];
	if (text == NULL)
		return NULL;
	memcpy(text, buffer, rc);
	text[rc] = '\0';
	return text;
}


size_t
BUSBDevice::GetDescriptor(uint8 type, uint8 index, uint16 languageID,
	void* data, size_t length) const
{
	if (length > 0 && data == NULL)
		return B_BAD_VALUE;
	libusb_device_handle* handle = HandleOf(this);
	if (handle == NULL)
		return 0;
	int rc = libusb_control_transfer(handle, USB_REQTYPE_DEVICE_IN,
		USB_REQUEST_GET_DESCRIPTOR, (uint16)((type << 8) | index), languageID,
		(unsigned char*)data, (uint16)length, 0);
	if (rc < 0)
		return 0;
	return (size_t)rc;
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
	libusb_device_handle* handle = HandleOf(this);
	if (handle == NULL)
		return B_ERROR;

	{
		std::lock_guard<std::mutex> lock(gDeviceLock);
		std::map<const BUSBDevice*, DevState*>::iterator it = gDevices.find(this);
		if (it != gDevices.end() && it->second->handle != NULL) {
			for (std::set<int>::iterator claimed = it->second->claimed.begin();
				claimed != it->second->claimed.end(); ++claimed) {
				libusb_release_interface(it->second->handle, *claimed);
			}
			it->second->claimed.clear();
		}
	}

	uint8 value = configuration->Descriptor()->configuration_value;
	if (libusb_set_configuration(handle, value) != 0)
		return B_ERROR;
	fActiveConfiguration = configuration->Index();
	return B_OK;
}


ssize_t
BUSBDevice::ControlTransfer(uint8 requestType, uint8 request, uint16 value,
	uint16 index, uint16 length, void* data) const
{
	if (length > 0 && data == NULL)
		return B_BAD_VALUE;
	libusb_device_handle* handle = HandleOf(this);
	if (handle == NULL)
		return B_ERROR;
	int rc = libusb_control_transfer(handle, requestType, request, value, index,
		(unsigned char*)data, length, 0);
	if (rc < 0)
		return B_ERROR;
	return rc;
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
	libusb_device_handle* handle = HandleOf(Device());
	if (handle == NULL)
		return B_ERROR;
	int rc = libusb_set_interface_alt_setting(handle,
		alt->desc.interface_number, alt->desc.alternate_setting);
	if (rc != 0)
		return B_ERROR;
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
DataTransfer(const BUSBEndpoint* endpoint, void* data, size_t length, bool interrupt)
{
	if (length > 0 && data == NULL)
		return B_BAD_VALUE;
	const BUSBDevice* device = endpoint->Device();
	libusb_device_handle* handle = HandleOf(device);
	if (handle == NULL)
		return B_ERROR;
	int interfaceNumber = endpoint->Interface()->Descriptor()->interface_number;
	if (EnsureClaim(device, interfaceNumber) != B_OK)
		return B_ERROR;
	int transferred = 0;
	int rc;
	if (interrupt) {
		rc = libusb_interrupt_transfer(handle, endpoint->Descriptor()->endpoint_address,
			(unsigned char*)data, (int)length, &transferred, 0);
	} else {
		rc = libusb_bulk_transfer(handle, endpoint->Descriptor()->endpoint_address,
			(unsigned char*)data, (int)length, &transferred, 0);
	}
	if (rc != 0)
		return B_ERROR;
	return transferred;
}


ssize_t
BUSBEndpoint::InterruptTransfer(void* data, size_t length) const
{
	return DataTransfer(this, data, length, true);
}


ssize_t
BUSBEndpoint::BulkTransfer(void* data, size_t length) const
{
	return DataTransfer(this, data, length, false);
}


struct IsoWait {
	std::mutex						mu;
	std::condition_variable			cv;
	int								completed;
	int								status;
	int								actual;
	usb_iso_packet_descriptor*		packets;
	uint32							packetCount;

	IsoWait()
		:
		completed(0),
		status(0),
		actual(0),
		packets(NULL),
		packetCount(0)
	{
	}
};


static void LIBUSB_CALL
IsoComplete(libusb_transfer* transfer)
{
	IsoWait* wait = static_cast<IsoWait*>(transfer->user_data);
	std::lock_guard<std::mutex> lock(wait->mu);
	wait->status = transfer->status;
	wait->actual = transfer->actual_length;
	if (wait->packets != NULL) {
		uint32 count = wait->packetCount;
		if ((uint32)transfer->num_iso_packets < count)
			count = (uint32)transfer->num_iso_packets;
		for (uint32 i = 0; i < count; i++) {
			wait->packets[i].actual_length = transfer->iso_packet_desc[i].actual_length;
			wait->packets[i].status = transfer->iso_packet_desc[i].status
				== LIBUSB_TRANSFER_COMPLETED ? B_OK : B_ERROR;
		}
	}
	wait->completed = 1;
	wait->cv.notify_one();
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
	libusb_device_handle* handle = HandleOf(device);
	if (handle == NULL)
		return B_ERROR;
	if (EnsureClaim(device, Interface()->Descriptor()->interface_number) != B_OK)
		return B_ERROR;

	libusb_transfer* transfer = libusb_alloc_transfer((int)packetCount);
	if (transfer == NULL)
		return B_NO_MEMORY;

	IsoWait wait;
	wait.packets = packetDescriptors;
	wait.packetCount = packetCount;
	libusb_fill_iso_transfer(transfer, handle, fDescriptor.endpoint_address,
		(unsigned char*)data, (int)sum, (int)packetCount, IsoComplete, &wait, 10000);
	for (uint32 i = 0; i < packetCount; i++)
		transfer->iso_packet_desc[i].length = packetDescriptors[i].request_length;

	int rc = libusb_submit_transfer(transfer);
	if (rc != 0) {
		libusb_free_transfer(transfer);
		return B_ERROR;
	}

	libusb_context* ctx = Context();
	while (true) {
		{
			std::lock_guard<std::mutex> lock(wait.mu);
			if (wait.completed)
				break;
		}
		struct timeval tv;
		tv.tv_sec = 0;
		tv.tv_usec = 200000;
		if (libusb_handle_events_timeout_completed(ctx, &tv, &wait.completed) != 0)
			break;
	}
	int status;
	int actual;
	{
		std::lock_guard<std::mutex> lock(wait.mu);
		status = wait.status;
		actual = wait.actual;
	}
	libusb_free_transfer(transfer);
	if (status != LIBUSB_TRANSFER_COMPLETED)
		return B_ERROR;
	return actual;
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
	ssize_t result = Device()->ControlTransfer(USB_REQTYPE_ENDPOINT_OUT,
		USB_REQUEST_CLEAR_FEATURE, USB_FEATURE_ENDPOINT_HALT,
		fDescriptor.endpoint_address, 0, NULL);
	if (result < 0)
		return (status_t)result;
	return B_OK;
}


// #pragma mark - BUSBRoster


struct HotEvent {
	bool	arrived;
	int		bus;
	int		address;
};


struct RosterState {
	BUSBRoster*						roster;
	std::atomic<bool>				running;
	std::thread						thread;
	std::mutex						mu;
	std::vector<HotEvent>			queue;
	std::map<uint32, BUSBDevice*>	held;
	bool							hotplug;
	libusb_hotplug_callback_handle	hotplugHandle;
	int								completed;

	RosterState()
		:
		roster(NULL),
		running(false),
		hotplug(false),
		hotplugHandle(0),
		completed(0)
	{
	}
};


static void Deliver(RosterState* state);


static int LIBUSB_CALL
OnHotplug(libusb_context*, libusb_device* device, libusb_hotplug_event event, void* user)
{
	RosterState* state = static_cast<RosterState*>(user);
	HotEvent item;
	item.arrived = event == LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED;
	item.bus = libusb_get_bus_number(device);
	item.address = libusb_get_device_address(device);
	std::lock_guard<std::mutex> lock(state->mu);
	state->queue.push_back(item);
	return 0;
}


static void
Scan(RosterState* state)
{
	libusb_device** list = NULL;
	ssize_t count = libusb_get_device_list(Context(), &list);
	std::set<uint32> seen;
	if (count >= 0) {
		for (ssize_t i = 0; i < count; i++) {
			int bus = libusb_get_bus_number(list[i]);
			int address = libusb_get_device_address(list[i]);
			uint32 key = (uint32(bus) << 8) | uint32(address);
			seen.insert(key);
			if (state->held.find(key) == state->held.end()) {
				HotEvent item;
				item.arrived = true;
				item.bus = bus;
				item.address = address;
				std::lock_guard<std::mutex> lock(state->mu);
				state->queue.push_back(item);
			}
		}
		libusb_free_device_list(list, 1);
	}
	for (std::map<uint32, BUSBDevice*>::iterator it = state->held.begin();
		it != state->held.end(); ++it) {
		if (seen.count(it->first) != 0)
			continue;
		HotEvent item;
		item.arrived = false;
		item.bus = (int)((it->first >> 8) & 0xff);
		item.address = (int)(it->first & 0xff);
		std::lock_guard<std::mutex> lock(state->mu);
		state->queue.push_back(item);
	}
}


static void
Deliver(RosterState* state)
{
	std::vector<HotEvent> batch;
	{
		std::lock_guard<std::mutex> lock(state->mu);
		batch.swap(state->queue);
	}
	for (size_t i = 0; i < batch.size(); i++) {
		const HotEvent& event = batch[i];
		uint32 key = (uint32(event.bus) << 8) | uint32(event.address);
		if (event.arrived) {
			if (state->held.find(key) != state->held.end())
				continue;
			char path[64];
			snprintf(path, sizeof(path), "/dev/bus/usb/%03u/%03u",
				event.bus, event.address);
			BUSBDevice* device = new(std::nothrow) BUSBDevice(path);
			if (device == NULL)
				continue;
			if (device->InitCheck() != B_OK
				|| state->roster->DeviceAdded(device) != B_OK) {
				delete device;
				continue;
			}
			state->held[key] = device;
		} else {
			std::map<uint32, BUSBDevice*>::iterator it = state->held.find(key);
			if (it == state->held.end())
				continue;
			BUSBDevice* device = it->second;
			state->held.erase(it);
			state->roster->DeviceRemoved(device);
			delete device;
		}
	}
}


static void
RosterThread(RosterState* state)
{
	while (state->running.load()) {
		if (state->hotplug) {
			struct timeval tv;
			tv.tv_sec = 0;
			tv.tv_usec = 200000;
			libusb_handle_events_timeout_completed(Context(), &tv, &state->completed);
		} else {
			usleep(200000);
			if (!state->running.load())
				break;
			Scan(state);
		}
		Deliver(state);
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
	if (Context() == NULL)
		return;

	RosterState* state = new(std::nothrow) RosterState;
	if (state == NULL)
		return;
	state->roster = this;
	state->running.store(true);
	fLooper = state;

	if (libusb_has_capability(LIBUSB_CAP_HAS_HOTPLUG) != 0) {
		int rc = libusb_hotplug_register_callback(Context(),
			LIBUSB_HOTPLUG_EVENT_DEVICE_ARRIVED | LIBUSB_HOTPLUG_EVENT_DEVICE_LEFT,
			LIBUSB_HOTPLUG_ENUMERATE,
			LIBUSB_HOTPLUG_MATCH_ANY, LIBUSB_HOTPLUG_MATCH_ANY,
			LIBUSB_HOTPLUG_MATCH_ANY, OnHotplug, state, &state->hotplugHandle);
		state->hotplug = rc == 0;
	}
	if (!state->hotplug)
		Scan(state);
	Deliver(state);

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
	state->completed = 1;
	if (state->hotplug) {
		libusb_hotplug_deregister_callback(Context(), state->hotplugHandle);
		libusb_interrupt_event_handler(Context());
	}
	if (state->thread.joinable())
		state->thread.join();

	for (std::map<uint32, BUSBDevice*>::iterator it = state->held.begin();
		it != state->held.end(); ++it) {
		state->roster->DeviceRemoved(it->second);
		delete it->second;
	}
	state->held.clear();
	delete state;
}


void BUSBRoster::_ReservedUSBRoster1() {}
void BUSBRoster::_ReservedUSBRoster2() {}
void BUSBRoster::_ReservedUSBRoster3() {}
void BUSBRoster::_ReservedUSBRoster4() {}
void BUSBRoster::_ReservedUSBRoster5() {}
