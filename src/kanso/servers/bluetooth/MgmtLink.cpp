#include "MgmtLink.h"

#include <bt_server.h>

#include "DeviceNames.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <sys/socket.h>
#include <sys/wait.h>

#include <OS.h>

#include <fstream>
#include <vector>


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
const uint16 kOpSetConnectable = 0x0007;
const uint16 kOpSetBondable = 0x0009;
const uint16 kOpSetLinkSecurity = 0x000A;
const uint16 kOpSetSsp = 0x000B;
const uint16 kOpSetLe = 0x000D;
const uint16 kOpSetDevClass = 0x000E;
const uint16 kOpSetLocalName = 0x000f;
const uint16 kOpLoadLinkKeys = 0x0012;
const uint16 kOpDisconnect = 0x0014;
const uint16 kOpGetConnections = 0x0015;
const uint16 kOpPinReply = 0x0016;
const uint16 kOpPinNeg = 0x0017;
const uint16 kOpSetIoCap = 0x0018;
const uint16 kOpPair = 0x0019;
const uint16 kOpCancelPair = 0x001A;
const uint16 kOpUnpair = 0x001B;
const uint16 kOpConfirm = 0x001C;
const uint16 kOpConfirmNeg = 0x001D;
const uint16 kOpPasskey = 0x001E;
const uint16 kOpPasskeyNeg = 0x001F;
const uint16 kOpStartDiscovery = 0x0023;
const uint16 kOpStopDiscovery = 0x0024;
const uint16 kOpConfirmName = 0x0025;
const uint16 kOpSetAdvertising = 0x0029;
const uint16 kOpSetBredr = 0x002A;
const uint16 kOpSetSecureConn = 0x002D;

const uint16 kEvCmdComplete = 0x0001;
const uint16 kEvCmdStatus = 0x0002;
const uint16 kEvIndexRemoved = 0x0005;
const uint16 kEvNewLinkKey = 0x0009;
const uint16 kEvConnected = 0x000B;
const uint16 kEvDisconnected = 0x000C;
const uint16 kEvPin = 0x000E;
const uint16 kEvConfirm = 0x000F;
const uint16 kEvPasskeyReq = 0x0010;
const uint16 kEvAuthFailed = 0x0011;
const uint16 kEvDeviceFound = 0x0012;
const uint16 kEvDiscovering = 0x0013;
const uint16 kEvPasskeyNotify = 0x0017;

// DisplayYesNo. The preflet can accept or reject the passkey.
const uint8 kIoDisplayYesNo = 0x01;

const uint8 kNameComplete = 0x09;
const uint8 kNameShort = 0x08;
const uint8 kScanBredrAndLe = 0x07;

const int kRemoteCap = 32;
const int kLinkKeyInfo = 25;
const int kLoadKeysCap = 32;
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


// The class of device, or 0 when the device did not send it.
uint32
ClassFromEir(const uint8* eir, uint16 len)
{
	const uint8 kClassOfDevice = 0x0d;
	for (uint16 i = 0; i + 1 < len; i = (uint16)(i + 1 + eir[i])) {
		if (eir[i] == 0 || (uint16)(i + 1 + eir[i]) > len)
			break;
		if (eir[i + 1] == kClassOfDevice && eir[i] == 4) {
			return (uint32)eir[i + 2] | ((uint32)eir[i + 3] << 8)
				| ((uint32)eir[i + 4] << 16);
		}
	}
	return 0;
}


const char*
StatusText(uint8 status)
{
	switch (status) {
		case 0x02:
			return "That device is not connected.";
		case 0x05:
			return "Pairing was rejected.";
		case 0x08:
			return "The adapter timed out.";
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


bool
ParseAddress(const char* text, uint8 raw[6])
{
	if (text == NULL)
		return false;
	unsigned int byte[6];
	if (sscanf(text, "%02x:%02x:%02x:%02x:%02x:%02x",
			&byte[0], &byte[1], &byte[2], &byte[3], &byte[4], &byte[5]) != 6)
		return false;
	for (int i = 0; i < 6; i++)
		raw[5 - i] = (uint8)byte[i];
	return true;
}


void
PackAddr(uint8* out, const uint8 raw[6], uint8 type)
{
	memcpy(out, raw, 6);
	out[6] = type;
}

}  // namespace


MgmtLink::MgmtLink(BondStore* store)
	:
	fStore(store),
	fPrepared(-1),
	fFd(-1),
	fVersion(0),
	fRevision(0),
	fCount(0),
	fIndex(0),
	fPowered(false),
	fDiscoverable(false),
	fPairable(false),
	fConnectable(false),
	fLinkSecurity(false),
	fSsp(false),
	fBredr(false),
	fLe(false),
	fAdvertising(false),
	fSecureConn(false),
	fDiscovering(false),
	fPairing(false),
	fSupported(0),
	fCurrent(0),
	fHciVersion(0),
	fManufacturer(0),
	fPrompt(BT_PROMPT_NONE),
	fPromptType(0),
	fPromptHint(0),
	fPromptValue(0),
	fRemoteCount(0)
{
	fPairTarget[0] = '\0';
	fDetail[0] = '\0';
	fPairNote[0] = '\0';
	fAddress[0] = '\0';
	fName[0] = '\0';
	fPromptAddress[0] = '\0';
	memset(fClass, 0, sizeof(fClass));
	memset(fPromptRaw, 0, sizeof(fPromptRaw));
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


const char*
MgmtLink::RemoteAddress(int index) const
{
	if (index < 0 || index >= fRemoteCount)
		return "";
	return fRemote[index].address;
}


int
MgmtLink::RemoteType(int index) const
{
	if (index < 0 || index >= fRemoteCount)
		return 0;
	return fRemote[index].type;
}


bool
MgmtLink::RemoteConnected(int index) const
{
	if (index < 0 || index >= fRemoteCount)
		return false;
	return fRemote[index].connected;
}


bool
MgmtLink::RemotePaired(int index) const
{
	return index >= 0 && index < fRemoteCount && fRemote[index].paired;
}


uint32
MgmtLink::RemoteClass(int index) const
{
	return index >= 0 && index < fRemoteCount ? fRemote[index].deviceClass : 0;
}


const char*
MgmtLink::RemoteName(int index) const
{
	if (index < 0 || index >= fRemoteCount)
		return "";
	return fRemote[index].name;
}


uint8
MgmtLink::ClassByte(int index) const
{
	if (index < 0 || index > 2)
		return 0;
	return fClass[index];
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


void
MgmtLink::Put32(uint8* out, uint32 value)
{
	out[0] = (uint8)(value & 0xff);
	out[1] = (uint8)((value >> 8) & 0xff);
	out[2] = (uint8)((value >> 16) & 0xff);
	out[3] = (uint8)((value >> 24) & 0xff);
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
	fPrepared = -1;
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
MgmtLink::LoadModule(const char* name)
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
		execl(path, "modprobe", name, (char*)NULL);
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
	if ((saved == EAFNOSUPPORT || saved == EPROTONOSUPPORT) && LoadModule("bluetooth")) {
		if (OpenSocket())
			return true;
		saved = errno;
	}
	errno = saved;
	ExplainErrno();
	return false;
}


void
MgmtLink::ClearPrompt()
{
	fPrompt = BT_PROMPT_NONE;
	fPromptType = 0;
	fPromptHint = 0;
	fPromptValue = 0;
	fPromptAddress[0] = '\0';
	memset(fPromptRaw, 0, sizeof(fPromptRaw));
}


void
MgmtLink::ComposeDetail()
{
	char base[192];
	if (fCount <= 0) {
		snprintf(base, sizeof(base), "No Bluetooth adapter found.");
	} else if (!fPowered)
		snprintf(base, sizeof(base), "Bluetooth is off.");
	else if (fDiscovering) {
		snprintf(base, sizeof(base),
			"Searching. Put the device in pairing mode.");
	} else
		snprintf(base, sizeof(base), "Bluetooth is on.");
	snprintf(fDetail, sizeof(fDetail), "%s",
		fPairNote[0] != '\0' && fCount > 0 && fPowered ? fPairNote : base);
}


// The name the device gave, or the best that is known without it.
std::string
MgmtLink::Label(const Remote* remote) const
{
	if (remote->name[0] != '\0')
		return remote->name;
	std::string text = DescribeDevice(remote->maker, remote->deviceClass);
	return text.empty() ? remote->address : text;
}


void
MgmtLink::KeepName(const Remote* remote)
{
	Bond bond;
	if (remote->type == 0 && remote->name[0] != '\0'
		&& fStore->Find(remote->address, &bond) && bond.name != remote->name) {
		bond.name = remote->name;
		fStore->Put(bond);
	}
}


void
MgmtLink::RewriteLine(Remote* remote)
{
	const char* state = remote->connected ? "Connected"
		: remote->paired ? "Paired, not connected" : "Not paired";
	snprintf(remote->line, sizeof(remote->line), "%s  \xe2\x80\x94  %s",
		Label(remote).c_str(), state);
}


MgmtLink::Remote*
MgmtLink::FindRemote(const char* address, uint8 type)
{
	if (address == NULL)
		return NULL;
	for (int i = 0; i < fRemoteCount; i++) {
		if (fRemote[i].type == type
			&& strcmp(fRemote[i].address, address) == 0)
			return &fRemote[i];
	}
	return NULL;
}


MgmtLink::Remote*
MgmtLink::EnsureRemote(const uint8* raw, uint8 type)
{
	char address[18];
	FormatAddress(address, sizeof(address), raw);
	Remote* remote = FindRemote(address, type);
	if (remote != NULL)
		return remote;
	// Classic Bluetooth stands for both radios of a device.
	if (type == 0)
		DropRemote(address, 1);
	if (fRemoteCount >= kRemoteCap)
		return NULL;
	remote = &fRemote[fRemoteCount];
	fRemoteCount++;
	memset(remote, 0, sizeof(*remote));
	memcpy(remote->raw, raw, 6);
	snprintf(remote->address, sizeof(remote->address), "%s", address);
	remote->type = type;
	// A random address belongs to nobody.
	if (type != 2) {
		snprintf(remote->maker, sizeof(remote->maker), "%s",
			MakerOf(address).c_str());
	}
	return remote;
}


void
MgmtLink::DropRemote(const char* address, uint8 type)
{
	for (int i = 0; i < fRemoteCount; i++) {
		if (fRemote[i].type == type
			&& strcmp(fRemote[i].address, address) == 0) {
			for (int j = i; j + 1 < fRemoteCount; j++)
				fRemote[j] = fRemote[j + 1];
			fRemoteCount--;
			return;
		}
	}
}


void
MgmtLink::NotePairDone(uint8 status)
{
	fPairing = false;
	ClearPrompt();
	if (status == 0 || status == 0x13) {
		snprintf(fPairNote, sizeof(fPairNote), "Paired.");
		fPaired = fPairTarget;
	}
	else {
		const char* text = StatusText(status);
		if (text != NULL)
			snprintf(fPairNote, sizeof(fPairNote), "%s", text);
		else
			snprintf(fPairNote, sizeof(fPairNote),
				"Pairing failed (%u).", status);
	}
}


void
MgmtLink::Absorb(uint16 opcode, const uint8* body, uint16 len)
{
	if (opcode == kEvDeviceFound) {
		NoteDevice(body, len);
		return;
	}
	if (opcode == kEvNewLinkKey) {
		NoteKey(body, len);
		return;
	}
	if (opcode == kEvIndexRemoved) {
		fPrepared = -1;
		return;
	}
	if (opcode == kEvDiscovering && len >= 2) {
		fDiscovering = body[1] != 0;
		return;
	}
	if (opcode == kEvConnected) {
		NoteLink(body, len, true);
		return;
	}
	if (opcode == kEvDisconnected) {
		NoteLink(body, len, false);
		return;
	}
	if ((opcode == kEvConfirm || opcode == kEvPin || opcode == kEvPasskeyReq)
		&& len >= 7) {
		FormatAddress(fPromptAddress, sizeof(fPromptAddress), body);
		memcpy(fPromptRaw, body, 6);
		fPromptType = body[6];
		fPromptHint = 0;
		fPromptValue = 0;
		fPairing = true;
		if (opcode == kEvConfirm && len >= 12) {
			fPrompt = BT_PROMPT_CONFIRM;
			fPromptHint = body[7];
			fPromptValue = Get32(body + 8);
		} else if (opcode == kEvPin) {
			fPrompt = BT_PROMPT_PIN;
		} else if (opcode == kEvPasskeyReq) {
			fPrompt = BT_PROMPT_PASSKEY;
		}
		return;
	}
	if (opcode == kEvPasskeyNotify && len >= 12) {
		uint32 key = Get32(body + 7);
		snprintf(fPairNote, sizeof(fPairNote),
			"Passkey %06u, %u digits entered.", key, body[11]);
		return;
	}
	if (opcode == kEvAuthFailed && len >= 8) {
		fPairing = false;
		ClearPrompt();
		snprintf(fPairNote, sizeof(fPairNote),
			"Authentication failed (%u).", body[7]);
	}
}


void
MgmtLink::NoteLink(const uint8* body, uint16 len, bool up)
{
	if (len < 7)
		return;
	Remote* remote = EnsureRemote(body, body[6]);
	if (remote == NULL)
		return;
	remote->connected = up;
	// addr(6) type(1) flags(4) eir_len(2) eir. The kernel asks a device for
	// its name when it connects.
	if (up && len >= 13) {
		uint16 eirLen = Get16(body + 11);
		if (13 + eirLen > len)
			eirLen = (uint16)(len - 13);
		char name[128];
		NameFromEir(body + 13, eirLen, name, sizeof(name));
		if (name[0] != '\0')
			snprintf(remote->name, sizeof(remote->name), "%s", name);
		uint32 deviceClass = ClassFromEir(body + 13, eirLen);
		if (deviceClass != 0)
			remote->deviceClass = deviceClass;
		KeepName(remote);
	}
	RewriteLine(remote);
}


void
MgmtLink::NoteDevice(const uint8* body, uint16 len)
{
	// addr(6) type(1) rssi(1) flags(4) eir_len(2) eir
	if (len < 14)
		return;
	uint8 type = body[6];
	static const uint8 kNoAddress[6] = { 0 };
	if (memcmp(body, kNoAddress, 6) == 0)
		return;
	int rssi = (int)(int8)body[7];
	uint16 eirLen = Get16(body + 12);
	if ((uint16)(14 + eirLen) > len)
		eirLen = (uint16)(len - 14);
	char name[128];
	NameFromEir(body + 14, eirLen, name, sizeof(name));

	// A phone or a headset answers on both radios with one address, and may
	// only be heard on low energy. Type 0 is classic Bluetooth, the one Kanso
	// pairs with, and it stands for both.
	if (type == 1 && !LowEnergyOnly(body + 14, eirLen))
		type = 0;

	Remote* remote = EnsureRemote(body, type);
	if (remote == NULL)
		return;
	if (name[0] != '\0')
		snprintf(remote->name, sizeof(remote->name), "%s", name);
	remote->rssi = rssi;
	uint32 deviceClass = ClassFromEir(body + 14, eirLen);
	if (deviceClass != 0)
		remote->deviceClass = deviceClass;
	RewriteLine(remote);
	KeepName(remote);

	// The kernel holds this device until it hears whether the name is known.
	if ((body[8] & 0x01) != 0) {
		uint8 param[8];
		memcpy(param, body, 7);
		param[7] = remote->name[0] != '\0' ? 1 : 0;
		SendCommand(kOpConfirmName, (uint16)fIndex, param, sizeof(param));
	}
}


bool
MgmtLink::Transact(uint16 opcode, uint16 index, const void* param,
	uint16 paramLen, uint8* status, void* data, uint16 dataCap, uint16* dataLen,
	bool statusIsEnough, bool* complete)
{
	*status = 0xff;
	*dataLen = 0;
	if (complete != NULL)
		*complete = false;
	if (!SendCommand(opcode, index, param, paramLen))
		return false;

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
			if (cmd != opcode) {
				Answered(cmd, st);
				continue;
			}
			if (ev == kEvCmdStatus && st == 0 && !statusIsEnough)
				continue;
			*status = st;
			if (complete != NULL)
				*complete = ev == kEvCmdComplete;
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
MgmtLink::SendCommand(uint16 opcode, uint16 index, const void* param,
	uint16 paramLen)
{
	if (fFd < 0)
		return false;
	uint8 packet[1024];
	if ((uint32)paramLen + 6 > sizeof(packet))
		return false;
	Put16(packet, opcode);
	Put16(packet + 2, index);
	Put16(packet + 4, paramLen);
	if (paramLen > 0 && param != NULL)
		memcpy(packet + 6, param, paramLen);
	if (send(fFd, packet, (size_t)paramLen + 6, 0) < 0) {
		int saved = errno;
		Close();
		errno = saved;
		ExplainErrno();
		return false;
	}
	return true;
}


// The answer to a command nobody is waiting for. Pairing takes as long as
// the person does, so its answer always arrives here.
void
MgmtLink::Answered(uint16 opcode, uint8 status)
{
	if (opcode == kOpPair && fPairing)
		NotePairDone(status);
}


void
MgmtLink::Pump()
{
	uint8 buf[2048];
	while (fFd >= 0) {
		ssize_t got = recv(fFd, buf, sizeof(buf), MSG_DONTWAIT);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			if (errno != EAGAIN)
				Close();
			return;
		}
		if (got < 6)
			return;
		uint16 ev = Get16(buf);
		uint16 len = Get16(buf + 4);
		if (got < (ssize_t)(6 + len))
			continue;
		if (ev == kEvCmdComplete || ev == kEvCmdStatus) {
			if (len >= 3)
				Answered(Get16(buf + 6), buf[8]);
		} else
			Absorb(ev, buf + 6, len);
	}
}


void
MgmtLink::NoteKey(const uint8* body, uint16 len)
{
	// store_hint(1) addr(6) addr_type(1) key_type(1) key(16) pin_len(1)
	if (len < 1 + kLinkKeyInfo || body[0] == 0 || body[7] != 0)
		return;
	char address[18];
	FormatAddress(address, sizeof(address), body + 1);
	Bond bond;
	fStore->Find(address, &bond);
	bond.address = address;
	Remote* remote = EnsureRemote(body + 1, 0);
	if (remote != NULL && remote->name[0] != '\0')
		bond.name = remote->name;
	bond.keyType = body[8];
	memcpy(bond.key, body + 9, sizeof(bond.key));
	bond.pinLength = body[25];
	if (fStore->Put(bond) != B_OK)
		fprintf(stderr, "bluetooth_server: could not save the pairing\n");
	MarkBonds();
}


bool
MgmtLink::LoadKeys(uint16 index)
{
	// debug_keys(1) count(2) then one kLinkKeyInfo entry per device
	std::vector<Bond> bonds = fStore->All();
	uint8 param[3 + kLoadKeysCap * kLinkKeyInfo];
	memset(param, 0, sizeof(param));
	uint16 count = 0;
	for (const Bond& bond : bonds) {
		uint8 raw[6];
		if (count >= kLoadKeysCap || !ParseAddress(bond.address.c_str(), raw))
			continue;
		uint8* entry = param + 3 + count * kLinkKeyInfo;
		PackAddr(entry, raw, 0);
		entry[7] = bond.keyType;
		memcpy(entry + 8, bond.key, sizeof(bond.key));
		entry[24] = bond.pinLength;
		count++;
	}
	Put16(param + 1, count);
	uint8 status = 0;
	uint16 got = 0;
	return Transact(kOpLoadLinkKeys, index, param,
		(uint16)(3 + count * kLinkKeyInfo), &status, NULL, 0, &got)
		&& status == 0;
}


void
MgmtLink::MarkBonds()
{
	for (int i = 0; i < fRemoteCount; i++)
		fRemote[i].paired = false;
	for (const Bond& bond : fStore->All()) {
		uint8 raw[6];
		if (!ParseAddress(bond.address.c_str(), raw))
			continue;
		Remote* remote = EnsureRemote(raw, 0);
		if (remote == NULL)
			continue;
		remote->paired = true;
		if (remote->name[0] == '\0')
			snprintf(remote->name, sizeof(remote->name), "%s",
				bond.name.c_str());
	}
	for (int i = 0; i < fRemoteCount; i++)
		RewriteLine(&fRemote[i]);
}


// Boot loads drivers once. An adapter that turns up later has none.
void
MgmtLink::Tick()
{
	// kanso-coldplug --watch loads the driver. Without it there is nothing to talk to yet.
	if (access("/sys/class/bluetooth", F_OK) != 0 || !Ensure())
		return;
	Pump();
	if (fPrepared >= 0)
		return;
	if (Refresh() != B_OK || fCount == 0)
		return;
	int index = fIndex;
	if (!LoadKeys((uint16)index))
		fprintf(stderr, "bluetooth_server: could not load the pairings\n");
	if (ApplyDefaults() != B_OK)
		fprintf(stderr, "bluetooth_server: %s\n", fDetail);
	fPrepared = index;
}


status_t
MgmtLink::ApplyDefaults()
{
	status_t status = Refresh();
	if (status != B_OK || fCount == 0)
		return status;
	AdapterDefaults want = fStore->Defaults();
	bool canSsp = (fSupported & BT_SETTING_SSP) != 0;
	bool canSecure = (fSupported & BT_SETTING_SECURE_CONN) != 0;
	bool canLe = (fSupported & BT_SETTING_LE) != 0;

	status_t first = B_OK;
	auto keep = [&first](status_t result) {
		if (first == B_OK)
			first = result;
	};

	// Some adapters answer "busy" to these while the radio is on.
	bool ssp = canSsp && fSsp != want.ssp;
	bool secure = canSecure && fSecureConn != (want.secure && want.ssp);
	bool le = canLe && fLe != want.le;
	if (fPowered && (ssp || secure || le || !want.powered)) {
		keep(SetPowered(false));
		fPowered = false;
	}
	if (ssp)
		keep(SetMode(kOpSetSsp, want.ssp));
	if (secure)
		keep(SetMode(kOpSetSecureConn, want.secure && want.ssp));
	if (le)
		keep(SetMode(kOpSetLe, want.le));
	if (fPairable != want.pairable)
		keep(SetPairable(want.pairable));
	if (fConnectable != want.connectable)
		keep(SetConnectable(want.connectable));

	std::string name = want.name;
	if (name.empty()) {
		char host[65] = "";
		gethostname(host, sizeof(host) - 1);
		name = host[0] != '\0' ? host : "Kanso";
	}
	if (name != fName)
		keep(SetName(name.c_str()));
	keep(SetClass((uint8)want.major, (uint8)(want.minor << 2)));
	if (want.powered && !fPowered)
		keep(SetPowered(true));
	if (want.powered && fDiscoverable != want.discoverable)
		keep(SetDiscoverable(want.discoverable));
	return first;
}


std::string
MgmtLink::TakePaired()
{
	std::string address;
	address.swap(fPaired);
	return address;
}


void
MgmtLink::SetNote(const char* text)
{
	snprintf(fPairNote, sizeof(fPairNote), "%s", text);
	ComposeDetail();
}


status_t
MgmtLink::SetWhileOff(uint16 opcode, bool on)
{
	bool wasOn = Refresh() == B_OK && fPowered;
	if (wasOn)
		SetPowered(false);
	status_t status = SetMode(opcode, on);
	char why[256];
	snprintf(why, sizeof(why), "%s", fDetail);
	if (wasOn)
		SetPowered(true);
	if (status != B_OK)
		SetDetail(why);
	return status;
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
	return Fail(status);
}


status_t
MgmtLink::Fail(uint8 status)
{
	if (status == 0)
		return B_OK;
	const char* text = StatusText(status);
	if (text != NULL)
		SetDetail(text);
	else
		snprintf(fDetail, sizeof(fDetail),
			"The adapter refused that control (%u).", status);
	return B_ERROR;
}


bool
MgmtLink::EnsureRadio(uint16 index, bool connectable)
{
	(void)index;
	if (!fPowered) {
		if (SetPowered(true) != B_OK)
			return false;
		fPowered = true;
	}
	if (connectable && (fSupported & BT_SETTING_CONNECTABLE) != 0
		&& !fConnectable) {
		if (SetConnectable(true) != B_OK)
			return false;
		fConnectable = true;
	}
	return true;
}


void
MgmtLink::ApplyConnections(const uint8* data, uint16 len)
{
	for (int i = 0; i < fRemoteCount; i++)
		fRemote[i].connected = false;
	if (data == NULL || len < 2)
		return;
	int count = Get16(data);
	for (int i = 0; i < count; i++) {
		if ((uint16)(2 + (i + 1) * 7) > len)
			break;
		const uint8* entry = data + 2 + i * 7;
		Remote* remote = EnsureRemote(entry, entry[6]);
		if (remote != NULL)
			remote->connected = true;
	}
	for (int i = 0; i < fRemoteCount; i++)
		RewriteLine(&fRemote[i]);
}


status_t
MgmtLink::CommandAddress(uint16 opcode, const char* address, uint8 type,
	const uint8* extra, uint16 extraLen, bool statusIsEnough)
{
	uint8 raw[6];
	if (!ParseAddress(address, raw)) {
		SetDetail("That is not a device address.");
		return B_BAD_VALUE;
	}
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 param[24];
	if ((uint16)(7 + extraLen) > sizeof(param))
		return B_ERROR;
	PackAddr(param, raw, type);
	if (extraLen > 0 && extra != NULL)
		memcpy(param + 7, extra, extraLen);
	uint8 status = 0;
	uint16 got = 0;
	bool complete = false;
	if (!Transact(opcode, index, param, (uint16)(7 + extraLen), &status,
			NULL, 0, &got, statusIsEnough, &complete))
		return B_ERROR;
	return Fail(status);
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
	fConnectable = false;
	fLinkSecurity = false;
	fSsp = false;
	fBredr = false;
	fLe = false;
	fAdvertising = false;
	fSecureConn = false;
	fSupported = 0;
	fCurrent = 0;
	fHciVersion = 0;
	fManufacturer = 0;
	memset(fClass, 0, sizeof(fClass));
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
		fPairing = false;
		fRemoteCount = 0;
		ClearPrompt();
		ComposeDetail();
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
	fHciVersion = data[6];
	fManufacturer = Get16(data + 7);
	fSupported = Get32(data + 9);
	fCurrent = Get32(data + 13);
	fClass[0] = data[17];
	fClass[1] = data[18];
	fClass[2] = data[19];
	fPowered = (fCurrent & BT_SETTING_POWERED) != 0;
	fConnectable = (fCurrent & BT_SETTING_CONNECTABLE) != 0;
	fDiscoverable = (fCurrent & BT_SETTING_DISCOVERABLE) != 0;
	fPairable = (fCurrent & BT_SETTING_BONDABLE) != 0;
	fLinkSecurity = (fCurrent & BT_SETTING_LINK_SECURITY) != 0;
	fSsp = (fCurrent & BT_SETTING_SSP) != 0;
	fBredr = (fCurrent & BT_SETTING_BREDR) != 0;
	fLe = (fCurrent & BT_SETTING_LE) != 0;
	fAdvertising = (fCurrent & BT_SETTING_ADVERTISING) != 0;
	fSecureConn = (fCurrent & BT_SETTING_SECURE_CONN) != 0;
	uint16 nameLen = 0;
	if (got > 20)
		nameLen = (uint16)(got - 20);
	if (nameLen > 248)
		nameLen = 248;
	CopyText(fName, sizeof(fName), data + 20, nameLen);
	if (!fPowered)
		fDiscovering = false;
	if (fPowered) {
		got = 0;
		if (Transact(kOpGetConnections, (uint16)fIndex, NULL, 0, &status,
				data, sizeof(data), &got) && status == 0)
			ApplyConnections(data, got);
	} else {
		for (int i = 0; i < fRemoteCount; i++) {
			fRemote[i].connected = false;
			RewriteLine(&fRemote[i]);
		}
	}
	MarkBonds();
	ComposeDetail();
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
	return Fail(status);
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
	return Fail(status);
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
	if (!EnsureRadio(index, false))
		return B_ERROR;
	if (!Transact(kOpStartDiscovery, index, &type, 1, &status, NULL, 0, &got))
		return B_ERROR;
	if (status != 0 && status != 0x0a)
		return Fail(status);
	fDiscovering = true;
	fPairNote[0] = '\0';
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
	if (status != 0 && status != 0x0a)
		return Fail(status);
	fDiscovering = false;
	return B_OK;
}


status_t
MgmtLink::SetConnectable(bool on)
{
	return SetMode(kOpSetConnectable, on);
}


status_t
MgmtLink::SetLinkSecurity(bool on)
{
	return SetMode(kOpSetLinkSecurity, on);
}


status_t
MgmtLink::SetSsp(bool on)
{
	return SetWhileOff(kOpSetSsp, on);
}


status_t
MgmtLink::SetLe(bool on)
{
	return SetMode(kOpSetLe, on);
}


status_t
MgmtLink::SetBredr(bool on)
{
	return SetMode(kOpSetBredr, on);
}


status_t
MgmtLink::SetAdvertising(bool on)
{
	return SetMode(kOpSetAdvertising, on);
}


status_t
MgmtLink::SetSecureConn(bool on)
{
	return SetWhileOff(kOpSetSecureConn, on);
}


status_t
MgmtLink::SetClass(uint8 major, uint8 minor)
{
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 param[2];
	param[0] = major;
	param[1] = minor;
	uint8 status = 0;
	uint16 got = 0;
	if (!Transact(kOpSetDevClass, index, param, 2, &status, NULL, 0, &got))
		return B_ERROR;
	return Fail(status);
}


status_t
MgmtLink::Pair(const char* address, uint8 type)
{
	uint8 raw[6];
	if (!ParseAddress(address, raw)) {
		SetDetail("That is not a device address.");
		return B_BAD_VALUE;
	}
	// Nothing here speaks to these, and their keys are not kept.
	if (type != 0) {
		SetNote("This device only has Bluetooth Low Energy. Kanso cannot use "
			"those yet.");
		return B_NOT_SUPPORTED;
	}
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	if (!EnsureRadio(index, true))
		return B_ERROR;
	uint8 cap = kIoDisplayYesNo;
	uint8 status = 0;
	uint16 got = 0;
	Transact(kOpSetIoCap, index, &cap, 1, &status, NULL, 0, &got);
	if (fDiscovering) {
		char saved[256];
		snprintf(saved, sizeof(saved), "%s", fDetail);
		StopInquiry();
		SetDetail(saved);
	}
	Remote* remote = FindRemote(address, type);
	snprintf(fPairTarget, sizeof(fPairTarget), "%s", address);
	snprintf(fPairNote, sizeof(fPairNote), "Pairing with %s.",
		remote != NULL ? Label(remote).c_str() : address);
	fPairing = true;
	uint8 param[8];
	PackAddr(param, raw, type);
	param[7] = kIoDisplayYesNo;
	if (!SendCommand(kOpPair, index, param, sizeof(param))) {
		fPairing = false;
		return B_ERROR;
	}
	return B_OK;
}


status_t
MgmtLink::Unpair(const char* address, uint8 type)
{
	// Forget it here first: it must not get back in if the adapter refuses.
	fStore->Remove(address);
	uint8 disconnect = 1;
	CommandAddress(kOpUnpair, address, type, &disconnect, 1, false);
	// It stays in the list under its name, ready to be paired again.
	Remote* remote = FindRemote(address, type);
	if (remote != NULL)
		remote->connected = false;
	MarkBonds();
	fPairNote[0] = '\0';
	return B_OK;
}


status_t
MgmtLink::Disconnect(const char* address, uint8 type)
{
	status_t status = CommandAddress(kOpDisconnect, address, type, NULL, 0,
		false);
	if (status == B_OK) {
		Remote* remote = FindRemote(address, type);
		if (remote != NULL) {
			remote->connected = false;
			RewriteLine(remote);
		}
	}
	return status;
}


status_t
MgmtLink::CancelPair(const char* address, uint8 type)
{
	status_t status = CommandAddress(kOpCancelPair, address, type, NULL, 0,
		false);
	if (status == B_OK) {
		fPairing = false;
		ClearPrompt();
		snprintf(fPairNote, sizeof(fPairNote), "Pairing cancelled.");
	}
	return status;
}


status_t
MgmtLink::Confirm(bool accept)
{
	if (fPrompt != BT_PROMPT_CONFIRM) {
		SetDetail("No pairing request is waiting.");
		return B_OK;
	}
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 param[7];
	PackAddr(param, fPromptRaw, (uint8)fPromptType);
	uint16 opcode = accept ? kOpConfirm : kOpConfirmNeg;
	uint8 status = 0;
	uint16 got = 0;
	if (!Transact(opcode, index, param, 7, &status, NULL, 0, &got))
		return B_ERROR;
	ClearPrompt();
	if (accept)
		snprintf(fPairNote, sizeof(fPairNote), "Confirmation sent.");
	else {
		fPairing = false;
		snprintf(fPairNote, sizeof(fPairNote), "Pairing rejected.");
	}
	return Fail(status);
}


status_t
MgmtLink::ReplyPin(const char* pin, bool accept)
{
	if (fPrompt != BT_PROMPT_PIN) {
		SetDetail("No pairing request is waiting.");
		return B_OK;
	}
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 status = 0;
	uint16 got = 0;
	if (!accept) {
		uint8 param[7];
		PackAddr(param, fPromptRaw, (uint8)fPromptType);
		if (!Transact(kOpPinNeg, index, param, 7, &status, NULL, 0, &got))
			return B_ERROR;
		ClearPrompt();
		fPairing = false;
		snprintf(fPairNote, sizeof(fPairNote), "PIN rejected.");
		return Fail(status);
	}
	if (pin == NULL || pin[0] == '\0') {
		SetDetail("Use a PIN.");
		return B_BAD_VALUE;
	}
	size_t length = strlen(pin);
	if (length > 16) {
		SetDetail("A PIN is at most 16 characters.");
		return B_BAD_VALUE;
	}
	uint8 param[24];
	memset(param, 0, sizeof(param));
	PackAddr(param, fPromptRaw, (uint8)fPromptType);
	param[7] = (uint8)length;
	memcpy(param + 8, pin, length);
	if (!Transact(kOpPinReply, index, param, sizeof(param), &status, NULL, 0,
			&got))
		return B_ERROR;
	ClearPrompt();
	snprintf(fPairNote, sizeof(fPairNote), "PIN sent.");
	return Fail(status);
}


status_t
MgmtLink::ReplyPasskey(uint32 passkey, bool accept)
{
	if (fPrompt != BT_PROMPT_PASSKEY) {
		SetDetail("No pairing request is waiting.");
		return B_OK;
	}
	uint16 index = 0;
	if (!NeedAdapter(&index))
		return fFd < 0 ? B_ERROR : B_NAME_NOT_FOUND;
	uint8 status = 0;
	uint16 got = 0;
	if (!accept) {
		uint8 param[7];
		PackAddr(param, fPromptRaw, (uint8)fPromptType);
		if (!Transact(kOpPasskeyNeg, index, param, 7, &status, NULL, 0, &got))
			return B_ERROR;
		ClearPrompt();
		fPairing = false;
		snprintf(fPairNote, sizeof(fPairNote), "Passkey rejected.");
		return Fail(status);
	}
	uint8 param[11];
	PackAddr(param, fPromptRaw, (uint8)fPromptType);
	Put32(param + 7, passkey);
	if (!Transact(kOpPasskey, index, param, sizeof(param), &status, NULL, 0,
			&got))
		return B_ERROR;
	ClearPrompt();
	snprintf(fPairNote, sizeof(fPairNote), "Passkey sent.");
	return Fail(status);
}
