// Names from the USB ID Repository list, usb.ids. Devices reads the same
// files. A missing file or an unknown id leaves the name empty, and the
// caller keeps the kernel string.
#ifndef KANSO_CAMERA_USB_IDS_H
#define KANSO_CAMERA_USB_IDS_H

#include <stdint.h>

#include <string>

namespace kanso {
namespace camera {

// "Logitech, Inc. HD Webcam C910" when the vendor and the product are
// both in the list. Empty otherwise.
std::string usb_device_name(uint32_t vendor, uint32_t product);

// idVendor, idProduct, and iSerial of the USB device that owns a
// /dev/videoN node. False when that node is not a USB camera.
bool usb_identity(const std::string& videoNode, uint32_t* vendor,
	uint32_t* product, std::string* serial);

// Walk up from a sysfs directory to the USB device that owns it.
// busId is usb-<controller>-<port>, the same string V4L2 stores as
// bus_info. cameraMic is true when that device also has a video
// interface. Either out pointer may be null. False when the directory
// is not under a USB device.
bool usb_identity_from(const std::string& sysfsDir, uint32_t* vendor,
	uint32_t* product, std::string* serial, std::string* busId,
	bool* cameraMic);

}  // namespace camera
}  // namespace kanso

#endif
