#include "DHCPClient.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <syslog.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <linux/if_packet.h>
#include <time.h>

#include <Message.h>
#include <NetServer.h>
#include <NetworkInterface.h>

#include "KansoNetServer.h"


/* RFC 2131 DHCP, RFC 1533 options. The layout matches Kanso's client. */

enum {
	BOOT_REQUEST = 1,
	BOOT_REPLY = 2
};

enum {
	OPTION_PAD = 0,
	OPTION_SUBNET_MASK = 1,
	OPTION_ROUTER_ADDRESS = 3,
	OPTION_DOMAIN_NAME_SERVER = 6,
	OPTION_HOST_NAME = 12,
	OPTION_DOMAIN_NAME = 15,
	OPTION_BROADCAST_ADDRESS = 28,
	OPTION_REQUEST_IP_ADDRESS = 50,
	OPTION_ADDRESS_LEASE_TIME = 51,
	OPTION_MESSAGE_TYPE = 53,
	OPTION_SERVER_ADDRESS = 54,
	OPTION_REQUEST_PARAMETERS = 55,
	OPTION_END = 255,
	OPTION_MAGIC = 0x63825363
};

enum {
	DHCP_DISCOVER = 1,
	DHCP_OFFER = 2,
	DHCP_REQUEST = 3,
	DHCP_ACK = 5,
	DHCP_NACK = 6,
	DHCP_RELEASE = 7
};

enum {
	STATE_INIT = 0,
	STATE_SELECTING,
	STATE_REQUESTING,
	STATE_BOUND,
	STATE_RENEWING
};

struct dhcp_message {
	uint8		opcode;
	uint8		hardware_type;
	uint8		hardware_address_length;
	uint8		hop_count;
	uint32		transaction_id;
	uint16		seconds_since_start;
	uint16		flags;
	in_addr_t	client_address;
	in_addr_t	your_address;
	in_addr_t	server_address;
	in_addr_t	gateway_address;
	uint8		mac_address[16];
	uint8		server_name[64];
	uint8		file[128];
	uint32		options_magic;
	uint8		options[312];
} __attribute__((packed));


/* After a failed negotiation the client waits, doubling the wait up to
   the last value, and tries again for as long as it runs. */
static const int64 kRetryFirstUs = 5000000;
static const int64 kRetryLastUs = 60000000;

static const uint8 kRequestParameters[] = {
	OPTION_SUBNET_MASK,
	OPTION_ROUTER_ADDRESS,
	OPTION_DOMAIN_NAME_SERVER,
	OPTION_BROADCAST_ADDRESS,
	OPTION_DOMAIN_NAME
};


static int64
NowUs()
{
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000;
}


static void
FormatAddress(in_addr_t address, char* buffer, size_t length)
{
	struct in_addr value;
	value.s_addr = address;
	if (inet_ntop(AF_INET, &value, buffer, (socklen_t)length) == NULL)
		snprintf(buffer, length, "0.0.0.0");
}


static uint8*
PutOption(uint8* cursor, uint8 code, const void* data, uint8 size)
{
	cursor[0] = code;
	cursor[1] = size;
	if (size > 0 && data != NULL)
		memcpy(cursor + 2, data, size);
	return cursor + 2 + size;
}


static uint8*
PutByte(uint8* cursor, uint8 code, uint8 data)
{
	return PutOption(cursor, code, &data, 1);
}


static const uint8*
FindOption(const dhcp_message& message, uint8 code, uint8& size)
{
	const uint8* cursor = message.options;
	const uint8* end = message.options + sizeof(message.options);
	while (cursor < end) {
		if (*cursor == OPTION_END)
			return NULL;
		if (*cursor == OPTION_PAD) {
			cursor++;
			continue;
		}
		if (cursor + 2 > end)
			return NULL;
		uint8 length = cursor[1];
		if (cursor + 2 + length > end)
			return NULL;
		if (*cursor == code) {
			size = length;
			return cursor + 2;
		}
		cursor += 2 + length;
	}
	return NULL;
}


static uint16_t
InternetChecksum(const uint8_t* data, size_t length)
{
	uint32_t sum = 0;
	size_t index = 0;
	for (; index + 1 < length; index += 2)
		sum += (uint32_t)((data[index] << 8) | data[index + 1]);
	if (index < length)
		sum += (uint32_t)data[index] << 8;
	while (sum > 0xffff)
		sum = (sum & 0xffff) + (sum >> 16);
	return htons((uint16_t)~sum);
}


/* A UDP sendmsg from an address-less interface is rewritten with some
   other local address as the source. Servers ignore that, and the kernel
   drops a packet whose source is already configured on the far side of the
   cable. The discover and the request go out as IP source 0.0.0.0. */
static status_t
SendAsBroadcast(const char* device, const void* payload, size_t length)
{
	if (device == NULL || payload == NULL || length == 0 || length > 1400)
		return B_BAD_VALUE;

	uint8_t packet[1500];
	size_t packetLength = 20 + 8 + length;
	memset(packet, 0, packetLength);
	packet[0] = 0x45;
	packet[8] = 64;
	packet[9] = IPPROTO_UDP;
	uint16_t total = htons((uint16_t)packetLength);
	memcpy(packet + 2, &total, sizeof(total));
	memset(packet + 16, 0xff, 4);
	uint16_t checksum = InternetChecksum(packet, 20);
	memcpy(packet + 10, &checksum, sizeof(checksum));

	uint16_t sourcePort = htons(68);
	uint16_t destinationPort = htons(67);
	uint16_t udpLength = htons((uint16_t)(8 + length));
	memcpy(packet + 20, &sourcePort, sizeof(sourcePort));
	memcpy(packet + 22, &destinationPort, sizeof(destinationPort));
	memcpy(packet + 24, &udpLength, sizeof(udpLength));
	memcpy(packet + 28, payload, length);

	int fd = ::socket(AF_PACKET, SOCK_DGRAM | SOCK_CLOEXEC, htons(0x0800));
	if (fd < 0)
		return B_FROM_POSIX_ERROR(errno);

	struct sockaddr_ll link;
	memset(&link, 0, sizeof(link));
	link.sll_family = AF_PACKET;
	link.sll_protocol = htons(0x0800);
	link.sll_ifindex = (int)if_nametoindex(device);
	link.sll_halen = 6;
	memset(link.sll_addr, 0xff, 6);
	if (link.sll_ifindex == 0) {
		close(fd);
		return B_NAME_NOT_FOUND;
	}

	ssize_t sent = sendto(fd, packet, packetLength, 0,
		(struct sockaddr*)&link, sizeof(link));
	int error = errno;
	close(fd);
	if (sent < 0)
		return B_FROM_POSIX_ERROR(error);
	return B_OK;
}


/* The offer is a raw broadcast. A UDP socket bound to 0.0.0.0 does not
   see it when the destination address is not configured yet. The socket
   stays open across the send so a fast ACK is not lost. */
static int
OpenDhcpListener(const char* device)
{
	int fd = ::socket(AF_PACKET, SOCK_DGRAM | SOCK_CLOEXEC, htons(0x0800));
	if (fd < 0)
		return -1;

	struct sockaddr_ll link;
	memset(&link, 0, sizeof(link));
	link.sll_family = AF_PACKET;
	link.sll_protocol = htons(0x0800);
	link.sll_ifindex = (int)if_nametoindex(device);
	if (link.sll_ifindex == 0 || bind(fd, (struct sockaddr*)&link,
			sizeof(link)) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}


static ssize_t
RecvDhcp(int fd, void* buffer, size_t capacity, int64 timeoutUs)
{
	struct timeval value;
	value.tv_sec = (time_t)(timeoutUs / 1000000);
	value.tv_usec = (suseconds_t)(timeoutUs % 1000000);
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &value, sizeof(value));

	for (;;) {
		uint8_t frame[1600];
		ssize_t got = recv(fd, frame, sizeof(frame), 0);
		if (got < 0) {
			int error = errno;
			if (error == EINTR)
				return B_INTERRUPTED;
			if (error == EAGAIN || error == EWOULDBLOCK || error == ETIMEDOUT)
				return B_TIMED_OUT;
			return B_FROM_POSIX_ERROR(error);
		}
		if (got < 28 || (frame[0] >> 4) != 4)
			continue;
		size_t header = (size_t)(frame[0] & 0x0f) * 4;
		if (header < 20 || (size_t)got < header + 8)
			continue;
		if (frame[9] != IPPROTO_UDP)
			continue;
		uint16_t destinationPort;
		memcpy(&destinationPort, frame + header + 2, sizeof(destinationPort));
		if (destinationPort != htons(68))
			continue;
		size_t payload = (size_t)got - header - 8;
		if (payload > capacity)
			payload = capacity;
		memcpy(buffer, frame + header + 8, payload);
		return (ssize_t)payload;
	}
}


static size_t
MessageSize(const dhcp_message& message)
{
	const uint8* cursor = message.options;
	const uint8* end = message.options + sizeof(message.options);
	while (cursor < end) {
		if (*cursor == OPTION_END || *cursor == OPTION_PAD) {
			if (*cursor == OPTION_END)
				return (size_t)(cursor - (const uint8*)&message) + 1;
			cursor++;
			continue;
		}
		if (cursor + 1 >= end)
			break;
		cursor += 2 + cursor[1];
	}
	return sizeof(message);
}


DHCPClient::DHCPClient(NetServer* server, const char* device)
	:
	AutoconfigClient(device),
	fServer(server),
	fStop(false),
	fSocket(-1),
	fTransactionID(0),
	fAssignedAddress(0),
	fServerAddress(0),
	fRenewAt(0),
	fStatus(B_OK)
{
	memset(fMAC, 0, sizeof(fMAC));
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	fTransactionID = (uint32)ts.tv_nsec ^ (uint32)getpid();

	BNetworkAddress link;
	BNetworkInterface interface(device);
	fStatus = interface.GetHardwareAddress(link);
	if (fStatus != B_OK)
		return;
	if (link.LinkLevelAddressLength() < sizeof(fMAC)) {
		fStatus = B_BAD_VALUE;
		return;
	}
	memcpy(fMAC, link.LinkLevelAddress(), sizeof(fMAC));
}


DHCPClient::~DHCPClient()
{
	Stop();
}


status_t
DHCPClient::Start()
{
	if (fStatus != B_OK)
		return fStatus;
	if (fThread.joinable())
		return B_BUSY;

	fStop.store(false);
	fThread = std::thread(&DHCPClient::ThreadMain, this);
	return B_OK;
}


void
DHCPClient::Stop()
{
	fStop.store(true);
	int fd = fSocket.load();
	if (fd >= 0)
		shutdown(fd, SHUT_RDWR);
	if (fThread.joinable())
		fThread.join();
}


void
DHCPClient::ThreadMain()
{
	syslog(LOG_INFO, "%s: DHCP negotiator started\n", Device());
	int fd = -1;
	bool reported = false;
	int64 delayUs = kRetryFirstUs;
	while (!fStop.load()) {
		status_t status = B_OK;
		if (fd < 0) {
			status = OpenSocket(fd);
			if (status == B_OK)
				fSocket.store(fd);
		}
		if (status == B_OK)
			status = Negotiate(fd);
		if (fStop.load())
			break;
		if (status == B_OK) {
			/* Bound, then the lease is due: negotiate again. */
			reported = false;
			delayUs = kRetryFirstUs;
			continue;
		}

		/* No lease. The next try starts over with a discover. */
		fAssignedAddress = 0;
		syslog(LOG_WARNING, "%s: DHCP: %s; next try in %d s\n", Device(),
			strerror(status), (int)(delayUs / 1000000));
		if (!reported && fServer != NULL) {
			/* A link-local address until a lease comes. */
			BMessage failed(kMsgAutoConfigureFailed);
			failed.AddString("device", Device());
			BMessage reply;
			fServer->Handle(failed, &reply);
			reported = true;
		}
		WaitUs(delayUs);
		delayUs *= 2;
		if (delayUs > kRetryLastUs)
			delayUs = kRetryLastUs;
	}

	if (fd >= 0) {
		fSocket.store(-1);
		close(fd);
	}
}


void
DHCPClient::WaitUs(int64 us)
{
	int64 until = NowUs() + us;
	while (!fStop.load() && NowUs() < until)
		usleep(200000);
}


status_t
DHCPClient::OpenSocket(int& socket)
{
	socket = ::socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
	if (socket < 0)
		return B_FROM_POSIX_ERROR(errno);

	int option = 1;
	setsockopt(socket, SOL_SOCKET, SO_REUSEADDR, &option, sizeof(option));
	setsockopt(socket, SOL_SOCKET, SO_BROADCAST, &option, sizeof(option));
	setsockopt(socket, IPPROTO_IP, IP_PKTINFO, &option, sizeof(option));

	char name[IFNAMSIZ];
	memset(name, 0, sizeof(name));
	snprintf(name, sizeof(name), "%s", Device());
	if (setsockopt(socket, SOL_SOCKET, SO_BINDTODEVICE, name,
			(socklen_t)strlen(name) + 1) != 0) {
		int error = errno;
		close(socket);
		socket = -1;
		return B_FROM_POSIX_ERROR(error);
	}

	struct sockaddr_in local;
	memset(&local, 0, sizeof(local));
	local.sin_family = AF_INET;
	local.sin_port = htons(68);
	local.sin_addr.s_addr = htonl(INADDR_ANY);
	if (bind(socket, (struct sockaddr*)&local, sizeof(local)) != 0) {
		int error = errno;
		close(socket);
		socket = -1;
		return B_FROM_POSIX_ERROR(error);
	}
	return B_OK;
}


void
DHCPClient::Prepare(dhcp_message& message, int state)
{
	memset(&message, 0, sizeof(message));
	message.opcode = BOOT_REQUEST;
	message.hardware_type = 1;
	message.hardware_address_length = 6;
	message.transaction_id = htonl(fTransactionID);
	memcpy(message.mac_address, fMAC, sizeof(fMAC));
	message.options_magic = htonl(OPTION_MAGIC);

	/* Ask the server to broadcast the offer. The interface has no
	   address yet, so a unicast reply would not reach us. */
	if (state == STATE_INIT || state == STATE_SELECTING
		|| state == STATE_REQUESTING) {
		message.flags = htons(0x8000);
	}

	uint8 type = DHCP_DISCOVER;
	if (state == STATE_REQUESTING || state == STATE_RENEWING)
		type = DHCP_REQUEST;
	uint8* next = message.options;
	next = PutByte(next, OPTION_MESSAGE_TYPE, type);
	uint16 maxSize = htons((uint16)sizeof(dhcp_message));
	next = PutOption(next, 57, &maxSize, sizeof(maxSize));
	next = PutOption(next, OPTION_REQUEST_PARAMETERS, kRequestParameters,
		sizeof(kRequestParameters));

	if (state == STATE_REQUESTING) {
		next = PutOption(next, OPTION_REQUEST_IP_ADDRESS, &fAssignedAddress,
			sizeof(fAssignedAddress));
		next = PutOption(next, OPTION_SERVER_ADDRESS, &fServerAddress,
			sizeof(fServerAddress));
	} else if (state == STATE_RENEWING) {
		message.client_address = fAssignedAddress;
	}

	*next = OPTION_END;
}


status_t
DHCPClient::Send(int socket, dhcp_message& message, bool broadcast,
	in_addr_t destination)
{
	if (broadcast) {
		size_t length = MessageSize(message);
		if (length < 300)
			length = 300;
		return SendAsBroadcast(Device(), &message, length);
	}

	struct sockaddr_in dest;
	memset(&dest, 0, sizeof(dest));
	dest.sin_family = AF_INET;
	dest.sin_port = htons(67);
	dest.sin_addr.s_addr = destination;

	char control[CMSG_SPACE(sizeof(struct in_pktinfo))];
	memset(control, 0, sizeof(control));

	struct iovec iov;
	size_t length = MessageSize(message);
	if (length < 300)
		length = 300;
	iov.iov_base = &message;
	iov.iov_len = length;

	struct msghdr header;
	memset(&header, 0, sizeof(header));
	header.msg_name = &dest;
	header.msg_namelen = sizeof(dest);
	header.msg_iov = &iov;
	header.msg_iovlen = 1;
	header.msg_control = control;
	header.msg_controllen = sizeof(control);

	struct cmsghdr* cmsg = CMSG_FIRSTHDR(&header);
	cmsg->cmsg_level = IPPROTO_IP;
	cmsg->cmsg_type = IP_PKTINFO;
	cmsg->cmsg_len = CMSG_LEN(sizeof(struct in_pktinfo));
	struct in_pktinfo* info = (struct in_pktinfo*)CMSG_DATA(cmsg);
	memset(info, 0, sizeof(*info));
	info->ipi_ifindex = (int)if_nametoindex(Device());
	if (info->ipi_ifindex == 0)
		return B_NAME_NOT_FOUND;

	ssize_t sent = sendmsg(socket, &header, 0);
	if (sent < 0)
		return B_FROM_POSIX_ERROR(errno);
	return B_OK;
}


void
DHCPClient::ParseOptions(dhcp_message& message, BMessage& address,
	BMessage& resolver)
{
	const uint8* cursor = message.options;
	const uint8* end = message.options + sizeof(message.options);
	while (cursor < end) {
		if (*cursor == OPTION_END)
			break;
		if (*cursor == OPTION_PAD) {
			cursor++;
			continue;
		}
		if (cursor + 2 > end)
			break;
		uint8 code = cursor[0];
		uint8 size = cursor[1];
		const uint8* data = cursor + 2;
		if (data + size > end)
			break;
		char text[64];
		switch (code) {
			case OPTION_ROUTER_ADDRESS:
				if (size >= 4) {
					FormatAddress(*(const in_addr_t*)data, text, sizeof(text));
					address.AddString("gateway", text);
				}
				break;
			case OPTION_SUBNET_MASK:
				if (size >= 4) {
					FormatAddress(*(const in_addr_t*)data, text, sizeof(text));
					address.AddString("mask", text);
				}
				break;
			case OPTION_BROADCAST_ADDRESS:
				if (size >= 4) {
					FormatAddress(*(const in_addr_t*)data, text, sizeof(text));
					address.AddString("broadcast", text);
				}
				break;
			case OPTION_DOMAIN_NAME_SERVER:
				for (uint8 i = 0; i + 4 <= size; i += 4) {
					FormatAddress(*(const in_addr_t*)(data + i), text,
						sizeof(text));
					resolver.AddString("nameserver", text);
				}
				break;
			case OPTION_SERVER_ADDRESS:
				if (size >= 4)
					fServerAddress = *(const in_addr_t*)data;
				break;
			case OPTION_ADDRESS_LEASE_TIME:
				if (size >= 4) {
					uint32 seconds = ntohl(*(const uint32*)data);
					if (seconds < 30)
						seconds = 30;
					fRenewAt = NowUs() + (int64)seconds * 1000000LL / 2;
				}
				break;
			case OPTION_DOMAIN_NAME:
				if (size > 0 && size < sizeof(text)) {
					memcpy(text, data, size);
					text[size] = '\0';
					resolver.AddString("domain", text);
				}
				break;
			default:
				break;
		}
		cursor += 2 + size;
	}
}


status_t
DHCPClient::Negotiate(int socket)
{
	int state = fAssignedAddress == 0 ? STATE_INIT : STATE_RENEWING;
	fTransactionID++;
	int listener = OpenDhcpListener(Device());
	if (listener < 0)
		return B_FROM_POSIX_ERROR(errno);
	struct ListenerGuard {
		int fd;
		~ListenerGuard() { if (fd >= 0) close(fd); }
	} listenerGuard = { listener };
	int64 started = NowUs();
	int64 timeoutUs = 250000;
	int tries = 0;
	BMessage offerAddress;
	BMessage offerResolver(kMsgConfigureResolver);

	while (!fStop.load() && state != STATE_BOUND) {
		dhcp_message outgoing;
		int sendState = state == STATE_INIT ? STATE_INIT : state;
		Prepare(outgoing, sendState);
		bool broadcast = state != STATE_RENEWING;
		status_t status = Send(socket, outgoing, broadcast,
			broadcast ? 0 : fServerAddress);
		if (status != B_OK)
			return status;
		if (state == STATE_INIT)
			state = STATE_SELECTING;

		while (!fStop.load()) {
			// Zero is the padding option: what a short answer leaves out
			// reads as nothing, not as what was on the stack.
			char buffer[2048] = {};
			ssize_t got = RecvDhcp(listener, buffer, sizeof(buffer),
				timeoutUs);
			if (got == B_INTERRUPTED)
				continue;
			if (got == B_TIMED_OUT)
				break;
			if (got < 0)
				return (status_t)got;
			if (got < (ssize_t)sizeof(dhcp_message) - (ssize_t)sizeof(
					((dhcp_message*)0)->options)) {
				continue;
			}
			dhcp_message* incoming = (dhcp_message*)buffer;
			if (incoming->transaction_id != htonl(fTransactionID))
				continue;
			if (incoming->options_magic != htonl(OPTION_MAGIC))
				continue;
			if (memcmp(incoming->mac_address, fMAC, 6) != 0)
				continue;

			uint8 typeSize = 0;
			const uint8* type = FindOption(*incoming, OPTION_MESSAGE_TYPE,
				typeSize);
			if (type == NULL || typeSize < 1)
				continue;

			if (state == STATE_SELECTING && type[0] == DHCP_OFFER) {
				fAssignedAddress = incoming->your_address;
				BMessage address;
				BMessage resolver(kMsgConfigureResolver);
				address.AddString("family", "inet");
				char text[64];
				FormatAddress(fAssignedAddress, text, sizeof(text));
				address.AddString("address", text);
				ParseOptions(*incoming, address, resolver);
				offerAddress = address;
				offerResolver = resolver;
				state = STATE_REQUESTING;
				break;
			}
			if ((state == STATE_REQUESTING || state == STATE_RENEWING)
				&& type[0] == DHCP_ACK) {
				BMessage address;
				BMessage resolver(kMsgConfigureResolver);
				ParseOptions(*incoming, address, resolver);
				if (resolver.HasString("nameserver"))
					offerResolver = resolver;
				state = STATE_BOUND;
				break;
			}
			if (type[0] == DHCP_NACK) {
				fAssignedAddress = 0;
				state = STATE_INIT;
				break;
			}
		}

		if (state == STATE_BOUND)
			continue;
		if (state == STATE_REQUESTING) {
			if (NowUs() - started > 20000000)
				return B_TIMED_OUT;
			continue;
		}

		tries++;
		if (tries > 5 || NowUs() - started > 20000000)
			return B_TIMED_OUT;
		if (timeoutUs < 8000000)
			timeoutUs *= 2;
	}

	if (fStop.load())
		return B_INTERRUPTED;
	if (state != STATE_BOUND)
		return B_TIMED_OUT;

	BMessage configuration(kMsgConfigureInterface);
	configuration.AddString("device", Device());
	configuration.AddBool("auto_configured", true);
	configuration.AddMessage("address", &offerAddress);
	offerResolver.what = kMsgConfigureResolver;
	offerResolver.AddString("device", Device());

	if (fServer == NULL)
		return B_NO_INIT;
	BMessage reply;
	status_t status = fServer->Handle(configuration, &reply);
	if (status == B_OK)
		reply.FindInt32("status", &status);
	if (status != B_OK)
		return status;

	reply.MakeEmpty();
	status = fServer->Handle(offerResolver, &reply);
	if (status == B_OK)
		reply.FindInt32("status", &status);
	if (status != B_OK)
		return status;

	/* Renewal stays on this thread. A lease test does not wait for it.
	   Returning B_OK asks ThreadMain to negotiate again. */
	while (!fStop.load()) {
		if (fRenewAt != 0 && NowUs() >= fRenewAt)
			return B_OK;
		usleep(200000);
	}
	return B_INTERRUPTED;
}
