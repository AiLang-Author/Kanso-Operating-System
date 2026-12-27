#ifndef KANSO_PRINTER_FINDER_H
#define KANSO_PRINTER_FINDER_H

// Finds printers that announce themselves on the local network, and those on
// a USB cable that ipp-usb announces. One multicast DNS question, no daemon
// and no D-Bus. Plain C++ and sockets, so it also runs in tests on the build
// PC.

#include <string>
#include <vector>

struct FoundPrinter {
	std::string	name;		// what the printer calls itself
	std::string	model;		// "Brother HL-L2350DW series"
	std::string	uuid;		// stays the same when the address changes
	std::string	uri;		// ipp://192.168.1.20:631/ipp/print
	std::string	place;		// "Office", when somebody has set it
	bool		color;
	bool		driverless;	// takes a format that needs no driver
	bool		cable;		// connected by USB
	std::string	deviceId;	// "MFG:Brother;MDL:HL-2270DW series;", to look
							// for a driver
};

class PrinterFinder {
public:
	// Asks on every network and collects answers for waitMs.
	static	std::vector<FoundPrinter>	Find(int waitMs);

	// Reads what ipp-usb wrote (see its package in config/buildroot).
	static	std::vector<FoundPrinter>	ReadCable(const char* folder);

	// A printer may be found in several ways. Keeps one entry for each,
	// with the best way to reach it: without a driver before with one, the
	// cable before the network, encrypted before open.
	static	std::vector<FoundPrinter>	Merge(
									const std::vector<FoundPrinter>& all);

	// Reads answers. Find feeds it packets from the network.
			void				Read(const unsigned char* data, size_t size);
			std::vector<FoundPrinter> Printers() const;

private:
	struct Service {
		std::string	instance;
		std::string	host;
		int			port;
		std::string	type;
		std::vector<std::string> text;
	};
	struct Address {
		std::string	host;
		std::string	ip;
	};
			Service&			ServiceFor(const std::string& instance);

			std::vector<Service> fServices;
			std::vector<Address> fAddresses;
};

#endif
