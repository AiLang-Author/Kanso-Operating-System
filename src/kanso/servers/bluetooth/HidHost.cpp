#include "HidHost.h"
#include "Sdp.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/ioctl.h>
#include <sys/socket.h>

#include <thread>


namespace {

// linux/ does not export the Bluetooth socket ABI. These are its values.
const int kFamily = 31;
const int kProtoL2cap = 0;
const int kProtoHidp = 6;
const int kSolBluetooth = 274;
const int kOptSecurity = 4;
const uint8 kSecurityMedium = 2;

const uint16 kPsmSdp = 1;
const uint16 kPsmControl = 17;
const uint16 kPsmInterrupt = 19;

struct L2capAddress {
	sa_family_t		family;
	uint16			psm;
	uint8			address[6];
	uint16			cid;
	uint8			type;
};

struct Security {
	uint8			level;
	uint8			keySize;
};

struct HidpRequest {
	int				control;
	int				interrupt;
	uint16			parser;
	uint16			descriptorSize;
	const uint8*	descriptor;
	uint8			country;
	uint8			subclass;
	uint16			vendor;
	uint16			product;
	uint16			version;
	uint32			flags;
	uint32			idle;
	char			name[128];
};

const unsigned long kHidpAdd = _IOW('H', 200, int);


class Socket {
public:
	explicit Socket(int fd = -1) : fFd(fd) {}
	~Socket() { Reset(-1); }
	Socket(const Socket&) = delete;
	Socket& operator=(const Socket&) = delete;

	void Reset(int fd)
	{
		if (fFd >= 0)
			close(fFd);
		fFd = fd;
	}
	int Get() const { return fFd; }

private:
	int				fFd;
};


int
OpenChannel(uint8 security)
{
	int fd = socket(kFamily, SOCK_SEQPACKET | SOCK_CLOEXEC, kProtoL2cap);
	if (fd < 0)
		return -1;
	Security wanted = { security, 0 };
	if (security != 0 && setsockopt(fd, kSolBluetooth, kOptSecurity, &wanted,
			sizeof(wanted)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


bool
ParseAddress(const std::string& text, uint8 raw[6])
{
	unsigned int byte[6];
	if (sscanf(text.c_str(), "%02x:%02x:%02x:%02x:%02x:%02x", &byte[0],
			&byte[1], &byte[2], &byte[3], &byte[4], &byte[5]) != 6)
		return false;
	for (int i = 0; i < 6; i++)
		raw[5 - i] = (uint8)byte[i];
	return true;
}


int
DialChannel(const std::string& address, uint16 psm, uint8 security)
{
	L2capAddress remote = {};
	remote.family = kFamily;
	remote.psm = psm;
	if (!ParseAddress(address, remote.address))
		return -1;
	int fd = OpenChannel(security);
	if (fd < 0)
		return -1;
	struct timeval limit = { 12, 0 };
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof(limit));
	if (connect(fd, (struct sockaddr*)&remote, sizeof(remote)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


int
ListenChannel(uint16 psm, uint8 security = kSecurityMedium)
{
	L2capAddress local = {};
	local.family = kFamily;
	local.psm = psm;
	int fd = OpenChannel(security);
	if (fd < 0)
		return -1;
	if (bind(fd, (struct sockaddr*)&local, sizeof(local)) != 0
		|| listen(fd, 4) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


int
AcceptChannel(int listener, std::string* address)
{
	L2capAddress remote = {};
	socklen_t size = sizeof(remote);
	int fd = accept4(listener, (struct sockaddr*)&remote, &size, SOCK_CLOEXEC);
	if (fd < 0)
		return -1;
	const uint8* a = remote.address;
	char text[18];
	snprintf(text, sizeof(text), "%02X:%02X:%02X:%02X:%02X:%02X", a[5], a[4],
		a[3], a[2], a[1], a[0]);
	*address = text;
	return fd;
}


std::string
Shown(const Bond& bond)
{
	return bond.name.empty() ? bond.address : bond.name;
}

}  // namespace


int
ListenL2cap(uint16 psm, bool paired)
{
	return ListenChannel(psm, paired ? kSecurityMedium : 0);
}


int
AcceptL2cap(int listener, std::string* address)
{
	return AcceptChannel(listener, address);
}


int
DialL2cap(const std::string& address, uint16 psm)
{
	return DialChannel(address, psm, kSecurityMedium);
}


HidHost::HidHost(BondStore* store)
	:
	fStore(store),
	fStarted(false)
{
}


void
HidHost::Start()
{
	if (fStarted)
		return;
	fStarted = true;
	std::thread(&HidHost::ListenLoop, this).detach();
	std::thread(&HidHost::DialLoop, this).detach();
}


void
HidHost::Connect(const std::string& address)
{
	std::lock_guard<std::mutex> locked(fLock);
	for (const std::string& queued : fQueue) {
		if (queued == address)
			return;
	}
	fQueue.push_back(address);
	fWake.notify_one();
}


std::string
HidHost::TakeNote()
{
	std::lock_guard<std::mutex> locked(fLock);
	std::string note;
	note.swap(fNote);
	return note;
}


void
HidHost::Note(const std::string& text)
{
	fprintf(stderr, "bluetooth_server: %s\n", text.c_str());
	std::lock_guard<std::mutex> locked(fLock);
	fNote = text;
}


void
HidHost::ListenLoop()
{
	Socket controls(ListenChannel(kPsmControl));
	Socket interrupts(ListenChannel(kPsmInterrupt));
	while (controls.Get() < 0 || interrupts.Get() < 0) {
		sleep(2);
		if (controls.Get() < 0)
			controls.Reset(ListenChannel(kPsmControl));
		if (interrupts.Get() < 0)
			interrupts.Reset(ListenChannel(kPsmInterrupt));
	}

	Socket control;
	std::string caller;
	for (;;) {
		struct pollfd waiting[2] = {
			{ controls.Get(), POLLIN, 0 }, { interrupts.Get(), POLLIN, 0 }
		};
		if (poll(waiting, 2, -1) < 0) {
			if (errno != EINTR)
				sleep(1);
			continue;
		}
		if (waiting[0].revents != 0) {
			std::string address;
			int fd = AcceptChannel(controls.Get(), &address);
			if (fd < 0)
				sleep(1);
			// A stranger must not become a keyboard. Only bonded devices
			// get past here.
			else if (!fStore->Find(address, NULL))
				close(fd);
			else {
				control.Reset(fd);
				caller = address;
			}
		}
		if (waiting[1].revents != 0) {
			std::string address;
			Socket interrupt(AcceptChannel(interrupts.Get(), &address));
			Bond bond;
			if (interrupt.Get() < 0)
				sleep(1);
			else if (control.Get() >= 0 && address == caller
				&& fStore->Find(address, &bond)) {
				if (!bond.descriptor.empty() || Learn(&bond))
					Attach(bond, control.Get(), interrupt.Get());
				control.Reset(-1);
			}
		}
	}
}


void
HidHost::DialLoop()
{
	for (;;) {
		std::string address;
		{
			std::unique_lock<std::mutex> locked(fLock);
			fWake.wait(locked, [this] { return !fQueue.empty(); });
			address = fQueue.front();
		}
		Dial(address);
		std::lock_guard<std::mutex> locked(fLock);
		fQueue.pop_front();
	}
}


void
HidHost::Dial(const std::string& address)
{
	Bond bond;
	if (!fStore->Find(address, &bond))
		return;
	for (int attempt = 0; attempt < 2; attempt++) {
		if (attempt > 0)
			sleep(1);
		if (bond.descriptor.empty()) {
			Socket sdp(DialChannel(address, kPsmSdp, 0));
			if (sdp.Get() < 0)
				continue;
			std::vector<uint8> lists;
			if (!Bluetooth::SdpQuery(sdp.Get(), kSdpHidService, &lists))
				continue;
			sdp.Reset(-1);
			if (!ParseHidRecord(lists, &bond)) {
				Note(Shown(bond) + " is paired, but it is not a controller, "
					"keyboard or mouse. Kanso cannot use it yet.");
				return;
			}
			Learn(&bond);
		}
		Socket control(DialChannel(address, kPsmControl, kSecurityMedium));
		if (control.Get() < 0)
			continue;
		Socket interrupt(DialChannel(address, kPsmInterrupt, kSecurityMedium));
		if (interrupt.Get() < 0)
			continue;
		if (Attach(bond, control.Get(), interrupt.Get()))
			return;
	}
	Note("Could not reach " + Shown(bond)
		+ ". Switch it on, then choose Connect.");
}


// Reads the HID and PnP records and keeps them with the bond, so the device
// can call in later without another query.
bool
HidHost::Learn(Bond* bond)
{
	std::vector<uint8> lists;
	Socket sdp(DialChannel(bond->address, kPsmSdp, 0));
	if (sdp.Get() < 0)
		return !bond->descriptor.empty();
	if (bond->descriptor.empty()
		&& (!Bluetooth::SdpQuery(sdp.Get(), kSdpHidService, &lists)
			|| !ParseHidRecord(lists, bond)))
		return false;
	if (Bluetooth::SdpQuery(sdp.Get(), kSdpPnpService, &lists))
		ParsePnpRecord(lists, bond);
	// The device may have been forgotten meanwhile.
	if (!fStore->Find(bond->address, NULL))
		return false;
	fStore->Put(*bond);
	return true;
}


bool
HidHost::Attach(const Bond& bond, int control, int interrupt)
{
	Socket hidp(socket(kFamily, SOCK_RAW | SOCK_CLOEXEC, kProtoHidp));
	if (hidp.Get() < 0) {
		Note("This kernel has no Bluetooth input driver.");
		return false;
	}
	HidpRequest request = {};
	request.control = control;
	request.interrupt = interrupt;
	request.parser = bond.parser;
	request.descriptor = bond.descriptor.data();
	request.descriptorSize = (uint16)bond.descriptor.size();
	request.country = bond.country;
	request.subclass = bond.subclass;
	request.vendor = bond.vendor;
	request.product = bond.product;
	request.version = bond.version;
	snprintf(request.name, sizeof(request.name), "%s", Shown(bond).c_str());
	if (ioctl(hidp.Get(), kHidpAdd, &request) != 0 && errno != EEXIST) {
		Note("Could not start " + Shown(bond) + " (" + strerror(errno) + ").");
		return false;
	}
	Note(Shown(bond) + " is ready.");
	return true;
}
