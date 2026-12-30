#include "BluetoothSocket.h"

#include <errno.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "SdpRecord.h"


namespace {

// linux/ does not export the Bluetooth socket ABI. These are its values.
const int kFamily = 31;
const int kProtoL2cap = 0;
const int kProtoRfcomm = 3;
const int kSolL2cap = 6;
const int kL2capOptions = 1;
const int kSolBluetooth = 274;
const int kOptSecurity = 4;
const uint8 kSecurityMedium = 2;
const uint16 kPsmNetwork = 15;
// The least the network profile allows: an Ethernet frame and its header.
const uint16 kNetworkPacket = 1691;
const time_t kConnectSeconds = 12;
// The devices may have to pair again first, and a person has to answer that.
// Giving up earlier ends the pairing too.
const time_t kPairSeconds = 45;

struct L2capAddress {
	sa_family_t		family;
	uint16			psm;
	bdaddr_t		address;
	uint16			cid;
	uint8			type;
};

struct L2capOptions {
	uint16			sendSize;
	uint16			receiveSize;
	uint16			flushAfter;
	uint8			mode;
	uint8			checksum;
	uint8			tries;
	uint16			window;
};

struct RfcommAddress {
	sa_family_t		family;
	bdaddr_t		address;
	uint8			channel;
};

struct Security {
	uint8			level;
	uint8			keySize;
};


int
Connect(int fd, const void* address, socklen_t size, time_t seconds)
{
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	struct timeval limit = { seconds, 0 };
	setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof(limit));
	if (connect(fd, (const struct sockaddr*)address, size) == 0)
		return fd;
	int saved = errno;
	close(fd);
	return B_FROM_POSIX_ERROR(saved);
}


int
SecureRfcomm()
{
	int fd = socket(kFamily, SOCK_STREAM | SOCK_CLOEXEC, kProtoRfcomm);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	Security wanted = { kSecurityMedium, 0 };
	if (setsockopt(fd, kSolBluetooth, kOptSecurity, &wanted, sizeof(wanted))
			== 0)
		return fd;
	int saved = errno;
	close(fd);
	return B_FROM_POSIX_ERROR(saved);
}

}


namespace Bluetooth {

int
DialL2cap(const bdaddr_t& address, uint16 psm)
{
	L2capAddress remote = {};
	remote.family = kFamily;
	remote.psm = psm;
	remote.address = address;
	return Connect(socket(kFamily, SOCK_SEQPACKET | SOCK_CLOEXEC, kProtoL2cap),
		&remote, sizeof(remote), kConnectSeconds);
}


int
DialNetwork(const bdaddr_t& address)
{
	int fd = socket(kFamily, SOCK_SEQPACKET | SOCK_CLOEXEC, kProtoL2cap);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	Security wanted = { kSecurityMedium, 0 };
	L2capOptions options = {};
	socklen_t size = sizeof(options);
	bool ok = setsockopt(fd, kSolBluetooth, kOptSecurity, &wanted,
			sizeof(wanted)) == 0
		&& getsockopt(fd, kSolL2cap, kL2capOptions, &options, &size) == 0;
	options.sendSize = options.receiveSize = kNetworkPacket;
	if (!ok || setsockopt(fd, kSolL2cap, kL2capOptions, &options, size) != 0) {
		int saved = errno;
		close(fd);
		return B_FROM_POSIX_ERROR(saved);
	}
	L2capAddress remote = {};
	remote.family = kFamily;
	remote.psm = kPsmNetwork;
	remote.address = address;
	return Connect(fd, &remote, sizeof(remote), kPairSeconds);
}


int
DialRfcomm(const bdaddr_t& address, uint8 channel)
{
	int fd = SecureRfcomm();
	if (fd < 0)
		return fd;
	RfcommAddress remote = {};
	remote.family = kFamily;
	remote.address = address;
	remote.channel = channel;
	return Connect(fd, &remote, sizeof(remote), kPairSeconds);
}


int
ListenRfcomm(uint8 channel)
{
	int fd = SecureRfcomm();
	if (fd < 0)
		return fd;
	RfcommAddress local = {};
	local.family = kFamily;
	local.channel = channel;
	if (bind(fd, (struct sockaddr*)&local, sizeof(local)) == 0
		&& listen(fd, 2) == 0)
		return fd;
	int saved = errno;
	close(fd);
	return B_FROM_POSIX_ERROR(saved);
}


int
AcceptRfcomm(int listener, bdaddr_t* address)
{
	RfcommAddress remote = {};
	socklen_t size = sizeof(remote);
	int fd = accept4(listener, (struct sockaddr*)&remote, &size, SOCK_CLOEXEC);
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);
	*address = remote.address;
	return fd;
}


status_t
QueryService(const bdaddr_t& address, uint16 service,
	std::vector<uint8>* lists)
{
	int fd = DialL2cap(address, 1);
	if (fd < 0)
		return fd;
	bool ok = SdpQuery(fd, service, lists);
	close(fd);
	return ok ? B_OK : B_IO_ERROR;
}

}
