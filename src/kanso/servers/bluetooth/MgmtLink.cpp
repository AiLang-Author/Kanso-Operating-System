#include "MgmtLink.h"

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/wait.h>

#include <OS.h>


namespace {

const int kFamily = 31;
const int kProtoHci = 1;
const unsigned short kDevNone = 0xffff;
const unsigned short kChannelControl = 3;

const uint16 kIndexNone = 0xffff;
const uint16 kOpReadVersion = 0x0001;
const uint16 kOpReadIndexList = 0x0003;
const uint16 kOpReadInfo = 0x0004;
const uint16 kOpSetPowered = 0x0005;
const uint16 kOpSetDiscoverable = 0x0006;
const uint16 kOpSetBondable = 0x0009;
const uint16 kOpSetLocalName = 0x000f;
const uint16 kOpStartDiscovery = 0x0023;
const uint16 kOpStopDiscovery = 0x0024;

const uint16 kEvCmdComplete = 0x0001;
const uint16 kEvCmdStatus = 0x0002;
const uint16 kEvDeviceFound = 0x0012;
const uint16 kEvDiscovering = 0x0013;

const uint32 kSettingPowered = 1u << 0;
const uint32 kSettingDiscoverable = 1u << 3;
const uint32 kSettingBondable = 1u << 4;

const uint8 kNameComplete = 0x09;
const uint8 kNameShort = 0x08;
const uint8 kScanBredrAndLe = 0x07;

const int kRemoteCap = 32;
const uint16 kNameField = 249;
const uint16 kShortField = 11;


void
CopyText(char* out, size_t outSize, const uint8* in, uint16 len)
{
	if (outSize == 0)
		return;
	if (len >= outSize)
		len = (uint16)(outSize - 1);
	memcpy(out, in, len);
	out[len] = '\0';
}


void
FormatAddress(char* out, size_t outSize, const uint8* raw)
{
	snprintf(out, outSize, "%02X:%02X:%02X:%02X:%02X:%02X",
		raw[5], raw[4], raw[3], raw[2], raw[1], raw[0]);
}


const char*
KindName(uint8 type)
{
	if (type == 0)
		return "BR/EDR";
	if (type == 1 || type == 2)
		return "LE";
	return "other";
}


void
NameFromEir(const uint8* eir, uint16 len, char* name, size_t nameSize)
{
	name[0] = '\0';
	char shortName[64];
	shortName[0] = '\0';
	uint16 i = 0;
	while (i + 1 < len) {
		uint8 field = eir[i];
		if (field == 0 || (uint16)(i + 1 + field) > len)
			break;
		uint8 type = eir[i + 1];
		uint8 dataLen = (uint8)(field - 1);
		if ((type == kNameComplete || type == kNameShort) && dataLen > 0) {
			char tmp[249];
			CopyText(tmp, sizeof(tmp), eir + i + 2, dataLen);
			if (type == kNameComplete) {
				snprintf(name, nameSize, "%s", tmp);
				return;
			}
			snprintf(shortName, sizeof(shortName), "%s", tmp);
		}
		i = (uint16)(i + 1 + field);
	}
	if (name[0] == '\0' && shortName[0] != '\0')
		snprintf(name, nameSize, "%s", shortName);
}


const char*
StatusText(uint8 status)
{
	switch (status) {
		case 0x0c:
			return "The adapter does not support that.";
		case 0x0f:
			return "The adapter is not powered.";
		case 0x12:
			return "A radio kill switch is on.";
		case 0x14:
			return "The kernel denied that control.";
		default:
			return NULL;
	}
}

}  // namespace


MgmtLink::MgmtLink()
	:
	fFd(-1),
	fVersion(0),
	fRevision(0),
	fCount(0),
	fIndex(0),
	fPowered(false),
	fDiscoverable(false),
	fPairable(false),
	fDiscovering(false),
	fRemoteCount(0)
{
	fDetail[0] = '\0';
	fAddress[0] = '\0';
	fName[0] = '\0';
}


MgmtLink::~MgmtLink()
{
	Close();
}


const char*
MgmtLink::RemoteLine(int index) const
{
	if (index < 0 || index >= fRemoteCount)
		return "";
	return fRemote[index].line;
}


void
MgmtLink::SetDetail(const char* text)
{
	snprintf(fDetail, sizeof(fDetail), "%s", text != NULL ? text : "");
}


void
MgmtLink::Put16(uint8* out, uint16 value)
{
	out[0] = (uint8)(value & 0xff);
	out[1] = (uint8)((value >> 8) & 0xff);
}


uint16
MgmtLink::Get16(const uint8* in)
{
	return (uint16)(in[0] | ((uint16)in[1] << 8));
}


uint32
MgmtLink::Get32(const uint8* in)
{
	return (uint32)in[0]
		| ((uint32)in[1] << 8)
		| ((uint32)in[2] << 16)
		| ((uint32)in[3] << 24);
}


void
MgmtLink::Close()
{
	if (fFd >= 0)
		close(fFd);
	fFd = -1;
}


void
MgmtLink::ExplainErrno()
{
	if (errno == EAFNOSUPPORT || errno == EPROTONOSUPPORT)
		SetDetail("The Bluetooth kernel module is not loaded.");
	else if (errno == EPERM || errno == EACCES)
		SetDetail("The kernel refused the control socket.");
	else
		snprintf(fDetail, sizeof(fDetail),
			"The control socket did not open (%s).", strerror(errno));
}


bool
MgmtLink::OpenSocket()
{
	fFd = socket(kFamily, SOCK_RAW, kProtoHci);
	if (fFd < 0)
		return false;
	int flags = fcntl(fFd, F_GETFL, 0);
	if (flags >= 0)
		fcntl(fFd, F_SETFL, flags | O_NONBLOCK);
	fcntl(fFd, F_SETFD, FD_CLOEXEC);

	struct sockaddr_hci {
		unsigned short family;
		unsigned short dev;
		unsigned short channel;
	} address;
	memset(&address, 0, sizeof(address));
	address.family = (unsigned short)kFamily;
	address.dev = kDevNone;
	address.channel = kChannelControl;
	if (bind(fFd, (struct sockaddr*)&address, sizeof(address)) != 0) {
		int saved = errno;
		Close();
		errno = saved;
		return false;
	}
	return true;
}


bool
MgmtLink::LoadModule()
{
	const char* paths[] = { "/sbin/modprobe", "/bin/modprobe", NULL };
	const char* path = NULL;
	for (int i = 0; paths[i] != NULL; i++) {
		if (access(paths[i], X_OK) == 0) {
			path = paths[i];
			break;
		}
	}
	if (path == NULL)
		return false;
	pid_t pid = fork();
	if (pid < 0)
		return false;
	if (pid == 0) {
		execl(path, "modprobe", "bluetooth", (char*)NULL);
		_exit(127);
	}
	int status = 0;
	if (waitpid(pid, &status, 0) < 0)
		return false;
	return status == 0;
}


bool
MgmtLink::Ensure()
{
	if (fFd >= 0)
		return true;
	if (OpenSocket())
		return true;
	int saved = errno;
	if ((saved == EAFNOSUPPORT || saved == EPROTONOSUPPORT) && LoadModule()) {
		if (OpenSocket())
			return true;
		saved = errno;
	}
	errno = saved;
	ExplainErrno();
	return false;
}


void
MgmtLink::Absorb(uint16 opcode, const uint8* body, uint16 len)
{
	if (opcode == kEvDeviceFound) {
		NoteDevice(body, len);
		return;
	}
	if (opcode == kEvDiscovering && len >= 2)
		fDiscovering = body[1] != 0;
}


void
MgmtLink::NoteDevice(const uint8* body, uint16 len)
{
	// addr(6) type(1) rssi(1) flags(4) eir_len(2) eir
	if (len < 14)
		return;
	char address[18];
	FormatAddress(address, sizeof(address), body);
	uint8 type = body[6];
	int rssi = (int)(int8)body[7];
	uint16 eirLen = Get16(body + 12);
	if ((uint16)(14 + eirLen) > len)
		eirLen = (uint16)(len - 14);
	char name[128];
	NameFromEir(body + 14, eirLen, name, sizeof(name));

	int slot = -1;
	for (int i = 0; i < fRemoteCount; i++) {
		if (fRemote[i].type == type
			&& strcmp(fRemote[i].address, address) == 0) {
			slot = i;
			break;
		}
	}
	if (slot < 0) {
		if (fRemoteCount >= kRemoteCap)
			return;
		slot = fRemoteCount;
		fRemoteCount++;
		snprintf(fRemote[slot].address, sizeof(fRemote[slot].address),
			"%s", address);
		fRemote[slot].type = type;
	}
	const char* shown = name[0] != '\0' ? name : "(no name)";
	snprintf(fRemote[slot].line, sizeof(fRemote[slot].line),
		"%s    %s    %s    %d", shown, address, KindName(type), rssi);
}


bool
MgmtLink::Transact(uint16 opcode, uint16 index, const void* param,
	uint16 paramLen, uint8* status, void* data, uint16 dataCap, uint16* dataLen)
{
	*status = 0xff;
	*dataLen = 0;
	if (fFd < 0)
		return false;
	uint8 packet[520];
	if ((uint32)paramLen + 6 > sizeof(packet))
		return false;
	Put16(packet, opcode);
	Put16(packet + 2, index);
	Put16(packet + 4, paramLen);
	if (paramLen > 0 && param != NULL)
		memcpy(packet + 6, param, paramLen);
	ssize_t sent = send(fFd, packet, (size_t)paramLen + 6, 0);
	if (sent < 0) {
		Close();
		ExplainErrno();
		return false;
	}

	bigtime_t deadline = system_time() + 10000000;
	while (system_time() < deadline) {
		bigtime_t left = deadline - system_time();
		int waitMs = (int)(left / 1000);
		if (waitMs < 1)
			waitMs = 1;
		struct pollfd pfd;
		pfd.fd = fFd;
		pfd.events = POLLIN;
		pfd.revents = 0;
		int ready = poll(&pfd, 1, waitMs);
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			Close();
			ExplainErrno();
			return false;
		}
		if (ready == 0)
			continue;
		uint8 buf[2048];
		ssize_t got = recv(fFd, buf, sizeof(buf), 0);
		if (got < 0) {
			if (errno == EAGAIN || errno == EINTR)
				continue;
			Close();
			ExplainErrno();
			return false;
		}
		if (got < 6)
			continue;
		uint16 ev = Get16(buf);
		uint16 len = Get16(buf + 4);
		if (got < (ssize_t)(6 + len))
			continue;
		const uint8* body = buf + 6;
		if ((ev == kEvCmdComplete || ev == kEvCmdStatus) && len >= 3) {
			uint16 cmd = Get16(body);
			uint8 st = body[2];
			if (cmd != opcode)
				continue;
			if (ev == kEvCmdStatus && st == 0)
				continue;
			*status = st;
			if (ev == kEvCmdComplete && len > 3 && data != NULL && dataCap > 0) {
				uint16 copy = (uint16)(len - 3);
				if (copy > dataCap)
					copy = dataCap;
				memcpy(data, body + 3, copy);
				*dataLen = copy;
			}
			return true;
		}
		Absorb(ev, body, len);
	}
	SetDetail("The kernel did not answer the control socket.");
	return false;
}


bool
MgmtLink::NeedAdapter(uint16* index)
{
	if (!Ensure())
		return false;
	uint8 status = 0;
	uint8 data[64];
	uint16 got = 0;
	if (!Transact(kOpReadIndexList, kIndexNone, NULL, 0, &status, data,
			sizeof(data), &got) || status != 0 || got < 2) {
		SetDetail("The kernel did not list adapters.");
		return false;
	}
	int count = Get16(data);
	if (count < 1 || got < 4) {
		fCount = 0;
		SetDetail("No Bluetooth adapter.");
		return false;
	}
	fCount = count;
	fIndex = Get16(data + 2);
	*index = (uint16)fIndex;
	return true;
}


status_t
MgmtLink::SetMode(uint16 opcode, bool on)
{
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 value = on ? 1 : 0;
	uint8 status = 0;
	uint16 got = 0;
	if (!Transact(opcode, index, &value, 1, &status, NULL, 0, &got))
		return B_ERROR;
	if (status != 0) {
		const char* text = StatusText(status);
		if (text != NULL)
			SetDetail(text);
		else
			snprintf(fDetail, sizeof(fDetail),
				"The adapter refused that control (%u).", status);
		return B_ERROR;
	}
	return B_OK;
}


status_t
MgmtLink::Refresh()
{
	fCount = 0;
	fAddress[0] = '\0';
	fName[0] = '\0';
	fPowered = false;
	fDiscoverable = false;
	fPairable = false;
	if (!Ensure())
		return B_ERROR;

	uint8 status = 0;
	uint8 data[512];
	uint16 got = 0;
	if (!Transact(kOpReadVersion, kIndexNone, NULL, 0, &status, data,
			sizeof(data), &got))
		return B_ERROR;
	if (status != 0 || got < 3) {
		SetDetail("The kernel did not answer the control socket.");
		return B_ERROR;
	}
	fVersion = data[0];
	fRevision = Get16(data + 1);

	got = 0;
	if (!Transact(kOpReadIndexList, kIndexNone, NULL, 0, &status, data,
			sizeof(data), &got))
		return B_ERROR;
	if (status != 0 || got < 2) {
		SetDetail("The kernel did not list adapters.");
		return B_ERROR;
	}
	int count = Get16(data);
	if (count < 0)
		count = 0;
	if ((uint16)(2 + count * 2) > got)
		count = (got - 2) / 2;
	fCount = count;
	if (count == 0) {
		fDiscovering = false;
		fRemoteCount = 0;
		snprintf(fDetail, sizeof(fDetail),
			"Kernel control is open (mgmt %d.%d). No Bluetooth adapter.",
			fVersion, fRevision);
		return B_OK;
	}
	fIndex = Get16(data + 2);

	got = 0;
	if (!Transact(kOpReadInfo, (uint16)fIndex, NULL, 0, &status, data,
			sizeof(data), &got))
		return B_ERROR;
	if (status != 0 || got < 20) {
		SetDetail("The kernel did not describe the adapter.");
		return B_ERROR;
	}
	FormatAddress(fAddress, sizeof(fAddress), data);
	uint32 current = Get32(data + 13);
	fPowered = (current & kSettingPowered) != 0;
	fDiscoverable = (current & kSettingDiscoverable) != 0;
	fPairable = (current & kSettingBondable) != 0;
	CopyText(fName, sizeof(fName), data + 20,
		got > 20 ? (uint16)(got - 20) : 0);
	// The name field is fixed at 249 bytes and already terminated.
	fName[sizeof(fName) - 1] = '\0';
	if (!fPowered)
		fDiscovering = false;
	snprintf(fDetail, sizeof(fDetail), "hci%d  %s  %s%s%s%s",
		fIndex,
		fName[0] != '\0' ? fName : "(unnamed)",
		fAddress,
		fPowered ? "  powered" : "  off",
		fDiscoverable ? "  discoverable" : "",
		fDiscovering ? "  scanning" : "");
	return B_OK;
}


status_t
MgmtLink::SetPowered(bool on)
{
	return SetMode(kOpSetPowered, on);
}


status_t
MgmtLink::SetDiscoverable(bool on)
{
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 param[3];
	param[0] = on ? 1 : 0;
	param[1] = 0;
	param[2] = 0;
	uint8 status = 0;
	uint16 got = 0;
	if (!Transact(kOpSetDiscoverable, index, param, 3, &status, NULL, 0, &got))
		return B_ERROR;
	if (status != 0) {
		const char* text = StatusText(status);
		if (text != NULL)
			SetDetail(text);
		else
			snprintf(fDetail, sizeof(fDetail),
				"The adapter refused that control (%u).", status);
		return B_ERROR;
	}
	return B_OK;
}


status_t
MgmtLink::SetPairable(bool on)
{
	return SetMode(kOpSetBondable, on);
}


status_t
MgmtLink::SetName(const char* name)
{
	if (name == NULL || name[0] == '\0') {
		SetDetail("Use a name.");
		return B_BAD_VALUE;
	}
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 param[kNameField + kShortField];
	memset(param, 0, sizeof(param));
	size_t len = strlen(name);
	if (len > 248)
		len = 248;
	memcpy(param, name, len);
	size_t shortLen = len > 10 ? 10 : len;
	memcpy(param + kNameField, name, shortLen);
	uint8 status = 0;
	uint16 got = 0;
	if (!Transact(kOpSetLocalName, index, param, sizeof(param), &status,
			NULL, 0, &got))
		return B_ERROR;
	if (status != 0) {
		const char* text = StatusText(status);
		if (text != NULL)
			SetDetail(text);
		else
			snprintf(fDetail, sizeof(fDetail),
				"The adapter refused that control (%u).", status);
		return B_ERROR;
	}
	return B_OK;
}


status_t
MgmtLink::StartInquiry()
{
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 type = kScanBredrAndLe;
	uint8 status = 0;
	uint16 got = 0;
	if (!Transact(kOpStartDiscovery, index, &type, 1, &status, NULL, 0, &got))
		return B_ERROR;
	if (status != 0 && status != 0x0a) {
		const char* text = StatusText(status);
		if (text != NULL)
			SetDetail(text);
		else
			snprintf(fDetail, sizeof(fDetail),
				"The adapter refused that control (%u).", status);
		return B_ERROR;
	}
	fDiscovering = true;
	return B_OK;
}


status_t
MgmtLink::StopInquiry()
{
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 type = kScanBredrAndLe;
	uint8 status = 0;
	uint16 got = 0;
	if (!Transact(kOpStopDiscovery, index, &type, 1, &status, NULL, 0, &got))
		return B_ERROR;
	if (status != 0 && status != 0x0a) {
		const char* text = StatusText(status);
		if (text != NULL)
			SetDetail(text);
		else
			snprintf(fDetail, sizeof(fDetail),
				"The adapter refused that control (%u).", status);
		return B_ERROR;
	}
	fDiscovering = false;
	return B_OK;
}
