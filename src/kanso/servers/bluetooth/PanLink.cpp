#include "PanLink.h"

#include <errno.h>
#include <net/if.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <unistd.h>

#include <chrono>
#include <thread>

#include <bluetooth/bdaddrUtils.h>

#include "BluetoothSocket.h"


namespace {

// linux/ does not export the Bluetooth socket ABI. These are its values.
const int kFamily = 31;
const int kProtoBnep = 4;
const uint16 kRoleUser = 0x1115;
const uint16 kRoleAccessPoint = 0x1116;

struct AddRequest {
	int				socket;
	uint32			flags;
	uint16			role;
	char			device[16];
};

struct RemoveRequest {
	uint32			flags;
	uint8			address[6];
};

struct Info {
	uint32			flags;
	uint16			role;
	uint16			state;
	uint8			address[6];
	char			device[16];
};

const unsigned long kBnepAdd = _IOW('B', 200, int);
const unsigned long kBnepRemove = _IOW('B', 201, int);
const unsigned long kBnepInfo = _IOR('B', 211, int);


int
OpenBnep()
{
	return socket(kFamily, SOCK_RAW | SOCK_CLOEXEC, kProtoBnep);
}


// The driver wants the address in the order it is written.
bool
WrittenOrder(const std::string& text, uint8 raw[6])
{
	unsigned int byte[6];
	if (sscanf(text.c_str(), "%02x:%02x:%02x:%02x:%02x:%02x", &byte[0],
			&byte[1], &byte[2], &byte[3], &byte[4], &byte[5]) != 6)
		return false;
	for (int i = 0; i < 6; i++)
		raw[i] = (uint8)byte[i];
	return true;
}


bool
BringUp(const char* device)
{
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	struct ifreq request = {};
	snprintf(request.ifr_name, sizeof(request.ifr_name), "%s", device);
	bool ok = ioctl(fd, SIOCGIFFLAGS, &request) == 0;
	if (ok) {
		request.ifr_flags |= IFF_UP;
		ok = ioctl(fd, SIOCSIFFLAGS, &request) == 0;
	}
	close(fd);
	return ok;
}

}


int
BnepJoin(int fd, int timeout)
{
	const uint8 request[] = { 0x01, 0x01, 0x02,
		kRoleAccessPoint >> 8, kRoleAccessPoint & 0xff,
		kRoleUser >> 8, kRoleUser & 0xff };
	if (send(fd, request, sizeof(request), MSG_NOSIGNAL)
			!= (ssize_t)sizeof(request))
		return -1;
	auto end = std::chrono::steady_clock::now()
		+ std::chrono::milliseconds(timeout);
	for (;;) {
		int left = (int)std::chrono::duration_cast<std::chrono::milliseconds>(
			end - std::chrono::steady_clock::now()).count();
		struct pollfd waiting = { fd, POLLIN, 0 };
		if (left <= 0)
			return -1;
		int ready = poll(&waiting, 1, left);
		if (ready < 0 && errno == EINTR)
			continue;
		if (ready <= 0)
			return -1;
		uint8 packet[1700];
		ssize_t got = recv(fd, packet, sizeof(packet), MSG_DONTWAIT);
		if (got <= 0)
			return -1;
		// Anything but the answer to the request may come first.
		if (got >= 4 && (packet[0] & 0x7f) == 0x01 && packet[1] == 0x02)
			return packet[2] << 8 | packet[3];
	}
}


PanLink::PanLink(BondStore* store)
	:
	fStore(store),
	fBusy(false)
{
}


void
PanLink::Join(const std::string& address)
{
	{
		std::lock_guard<std::mutex> locked(fLock);
		if (fBusy)
			return;
		fBusy = true;
	}
	std::thread([this, address] {
		_Join(address);
		std::lock_guard<std::mutex> locked(fLock);
		fBusy = false;
	}).detach();
}


void
PanLink::Leave(const std::string& address)
{
	RemoveRequest request = {};
	int fd = OpenBnep();
	if (fd < 0)
		return;
	if (WrittenOrder(address, request.address)
		&& ioctl(fd, kBnepRemove, &request) == 0)
		_Note("The phone's internet is off.");
	close(fd);
}


bool
PanLink::IsOn(const std::string& address)
{
	Info info = {};
	int fd = OpenBnep();
	if (fd < 0)
		return false;
	bool on = WrittenOrder(address, info.address)
		&& ioctl(fd, kBnepInfo, &info) == 0;
	close(fd);
	return on;
}


std::string
PanLink::TakeNote()
{
	std::lock_guard<std::mutex> locked(fLock);
	std::string note;
	note.swap(fNote);
	return note;
}


void
PanLink::_Note(const std::string& text)
{
	fprintf(stderr, "bluetooth_server: %s\n", text.c_str());
	std::lock_guard<std::mutex> locked(fLock);
	fNote = text;
}


void
PanLink::_Join(const std::string& address)
{
	Bond bond;
	if (!fStore->Find(address, &bond))
		return;
	std::string name = bond.name.empty() ? bond.address : bond.name;
	int link = Bluetooth::DialNetwork(
		bdaddrUtils::FromString(address.c_str()));
	int answer = link >= 0 ? BnepJoin(link, 10000) : -1;
	const std::string refused = "Turn on Bluetooth tethering on " + name
		+ ", then try again.";
	if (answer != 0) {
		if (link >= 0)
			close(link);
		_Note(refused);
		return;
	}

	AddRequest request = {};
	request.socket = link;
	request.role = kRoleUser;
	snprintf(request.device, sizeof(request.device), "bnep%%d");
	int control = OpenBnep();
	bool ok = control >= 0 && ioctl(control, kBnepAdd, &request) == 0;
	int error = errno;
	if (control >= 0)
		close(control);
	// The driver holds the link itself from here.
	close(link);
	if (!ok) {
		_Note("Could not start the network link to " + name + " ("
			+ strerror(error) + ").");
		return;
	}
	if (!BringUp(request.device)) {
		Leave(address);
		_Note("Could not switch on the network link to " + name + ".");
		return;
	}
	// Android agrees first and hangs up a moment later when its tethering is
	// off.
	for (int i = 0; i < 16; i++) {
		usleep(250000);
		if (!IsOn(address)) {
			_Note(refused);
			return;
		}
	}
	_Note("Connected to the internet of " + name + ".");
}
