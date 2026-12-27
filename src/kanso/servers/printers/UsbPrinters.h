#ifndef KANSO_USB_PRINTERS_H
#define KANSO_USB_PRINTERS_H

// Tells which printers are plugged in, from the kernel's list of devices.
// Reading it does not disturb a printer, so it can be done all the time.

#include <string>
#include <vector>

struct UsbPrinter {
	std::string	device;		// "1-2", changes when it is plugged in again
	std::string	serial;
	std::string	name;		// "Brother HL-2270DW series"
	bool		driverless;	// speaks IPP over USB, for ipp-usb
};

std::vector<UsbPrinter> FindUsbPrinters(
	const char* folder = "/sys/bus/usb/devices");

#endif
