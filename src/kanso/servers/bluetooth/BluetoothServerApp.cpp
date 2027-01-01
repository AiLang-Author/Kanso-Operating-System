#include "BluetoothServerApp.h"

#include <bt_server.h>

#include <signal.h>
#include <stdio.h>
#include <string.h>


namespace {

const char*
HciName(int version)
{
	static const char* kName[] = {
		"1.0b", "1.1", "1.2", "2.0", "2.1", "3.0", "4.0", "4.1", "4.2",
		"5.0", "5.1", "5.2", "5.3", "5.4", "6.0"
	};
	if (version >= 0 && version < 15)
		return kName[version];
	return NULL;
}


const char*
MajorName(int major)
{
	switch (major) {
		case 0: return "Miscellaneous";
		case 1: return "Computer";
		case 2: return "Phone";
		case 3: return "LAN";
		case 4: return "Audio";
		case 5: return "Peripheral";
		case 6: return "Imaging";
		case 7: return "Wearable";
		case 8: return "Toy";
		case 9: return "Health";
		default: return NULL;
	}
}


const char*
MinorName(int major, int minor)
{
	if (major == 1) {
		switch (minor) {
			case 1: return "Desktop";
			case 2: return "Server";
			case 3: return "Laptop";
			case 4: return "Handheld";
			case 5: return "Palm";
			case 6: return "Wearable";
			default: return NULL;
		}
	}
	if (major == 2) {
		switch (minor) {
			case 1: return "Cellular";
			case 2: return "Cordless";
			case 3: return "Smart phone";
			case 4: return "Wired modem";
			default: return NULL;
		}
	}
	return NULL;
}


const char*
ManufacturerName(int id)
{
	switch (id) {
		case 0: return "Ericsson";
		case 2: return "Intel";
		case 10: return "CSR";
		case 13: return "Texas Instruments";
		case 15: return "Broadcom";
		case 93: return "Realtek";
		default: return NULL;
	}
}


void
FormatClass(char* out, size_t outSize, uint8 c0, uint8 c1, uint8 c2)
{
	uint32 cod = (uint32)c0 | ((uint32)c1 << 8) | ((uint32)c2 << 16);
	int major = (int)((cod >> 8) & 0x1f);
	int minor = (int)((cod >> 2) & 0x3f);
	const char* majorName = MajorName(major);
	const char* minorName = MinorName(major, minor);
	if (majorName != NULL && minorName != NULL)
		snprintf(out, outSize, "%s / %s", majorName, minorName);
	else if (majorName != NULL)
		snprintf(out, outSize, "%s / minor %d", majorName, minor);
	else
		snprintf(out, outSize, "major %d / minor %d", major, minor);
}


void
FormatService(char* out, size_t outSize, uint8 c0, uint8 c1, uint8 c2)
{
	static const char* kName[] = {
		"Limited", "Positioning", "Networking", "Rendering", "Capturing",
		"Object transfer", "Audio", "Telephony", "Information"
	};
	uint32 cod = (uint32)c0 | ((uint32)c1 << 8) | ((uint32)c2 << 16);
	uint32 bits = cod >> 13;
	char list[160];
	size_t used = 0;
	list[0] = '\0';
	for (int i = 0; i < 9; i++) {
		if ((bits & (1u << i)) == 0)
			continue;
		int wrote = snprintf(list + used, sizeof(list) - used, "%s%s",
			used == 0 ? "" : ", ", kName[i]);
		if (wrote < 0 || (size_t)wrote >= sizeof(list) - used)
			break;
		used += (size_t)wrote;
	}
	snprintf(out, outSize, "Service classes: %s",
		list[0] != '\0' ? list : "none");
}

}  // namespace


BluetoothServerApp::BluetoothServerApp()
	:
	BApplication(BTSV_SIGNATURE_TYPE),
	fStore("/var/lib/kanso-bluetooth"),
	fLink(&fStore),
	fHid(&fStore),
	fPan(&fStore),
	fAudio(&fStore)
{
}


void
BluetoothServerApp::ReadyToRun()
{
	fStore.Load();
	fHid.Start();
	fAudio.Start();
	fSdp.Start();
	SetPulseRate(1000000);
	Pulse();
}


void
BluetoothServerApp::Pulse()
{
	fLink.Tick();
	Settle();
}


void
BluetoothServerApp::Settle()
{
	std::string paired = fLink.TakePaired();
	if (!paired.empty())
		Connect(paired);
	std::string note = fHid.TakeNote();
	if (!note.empty())
		fLink.SetNote(note.c_str());
	note = fPan.TakeNote();
	if (!note.empty())
		fLink.SetNote(note.c_str());
	note = fAudio.TakeNote();
	if (!note.empty())
		fLink.SetNote(note.c_str());
}


// Starts what this kind of device is for.
void
BluetoothServerApp::Connect(const std::string& address)
{
	const uint32 kPhone = 2;
	const uint32 kSound = 4;
	uint32 major = 0;
	for (int i = 0; i < fLink.RemoteCount(); i++) {
		if (address == fLink.RemoteAddress(i))
			major = fLink.RemoteClass(i) >> 8 & 0x1f;
	}
	Bond bond;
	if (!fStore.Find(address, &bond))
		return;
	if (major == kSound || (major == 0 && bond.descriptor.empty()))
		fAudio.Connect(address);
	else if (major != kPhone)
		fHid.Connect(address);
}


// What the preflet set is what the next boot restores.
void
BluetoothServerApp::Remember(BMessage* message)
{
	AdapterDefaults d = fStore.Defaults();
	switch (message->what) {
		case BTSV_SET_POWERED:
			d.powered = message->FindBool("powered");
			break;
		case BTSV_SET_DISCOVERABLE:
			d.discoverable = message->FindBool("discoverable");
			break;
		case BTSV_SET_PAIRABLE:
			d.pairable = message->FindBool("pairable");
			break;
		case BTSV_SET_CONNECTABLE:
			d.connectable = message->FindBool("connectable");
			break;
		case BTSV_SET_SSP:
			d.ssp = message->FindBool("ssp");
			break;
		case BTSV_SET_LE:
			d.le = message->FindBool("le");
			break;
		case BTSV_SET_SECURE_CONN:
			d.secure = message->FindBool("secure");
			break;
		case BTSV_SET_CLASS:
			d.major = message->FindInt32("major");
			d.minor = message->FindInt32("minor");
			break;
		case BTSV_SET_NAME:
		{
			const char* name = NULL;
			if (message->FindString("name", &name) == B_OK && name != NULL)
				d.name = name;
			break;
		}
		default:
			return;
	}
	fStore.SetDefaults(d);
}


void
BluetoothServerApp::Fill(BMessage* reply)
{
	reply->AddInt32("version", fLink.Version());
	reply->AddInt32("revision", fLink.Revision());
	reply->AddInt32("count", fLink.AdapterCount());
	reply->AddInt32("index", fLink.Index());
	reply->AddString("address", fLink.Address());
	reply->AddString("name", fLink.Name());
	reply->AddBool("powered", fLink.Powered());
	reply->AddBool("discoverable", fLink.Discoverable());
	reply->AddBool("pairable", fLink.Pairable());
	reply->AddBool("connectable", fLink.Connectable());
	reply->AddBool("link_security", fLink.LinkSecurity());
	reply->AddBool("ssp", fLink.Ssp());
	reply->AddBool("bredr", fLink.Bredr());
	reply->AddBool("le", fLink.Le());
	reply->AddBool("advertising", fLink.Advertising());
	reply->AddBool("secure", fLink.SecureConn());
	reply->AddBool("discovering", fLink.Discovering());
	reply->AddBool("pairing", fLink.Pairing());
	reply->AddInt32("supported", (int32)fLink.Supported());
	reply->AddInt32("current", (int32)fLink.Current());
	reply->AddInt32("hci_version", fLink.HciVersion());
	reply->AddInt32("manufacturer", fLink.Manufacturer());
	reply->AddInt32("class0", fLink.ClassByte(0));
	reply->AddInt32("class1", fLink.ClassByte(1));
	reply->AddInt32("class2", fLink.ClassByte(2));
	char text[192];
	const char* hci = HciName(fLink.HciVersion());
	if (hci != NULL)
		snprintf(text, sizeof(text), "HCI ver: %s", hci);
	else
		snprintf(text, sizeof(text), "HCI ver: %d", fLink.HciVersion());
	reply->AddString("hci_text", text);
	FormatClass(text, sizeof(text), fLink.ClassByte(0), fLink.ClassByte(1),
		fLink.ClassByte(2));
	reply->AddString("class_text", text);
	FormatService(text, sizeof(text), fLink.ClassByte(0), fLink.ClassByte(1),
		fLink.ClassByte(2));
	reply->AddString("service_text", text);
	const char* maker = ManufacturerName(fLink.Manufacturer());
	if (maker != NULL) {
		snprintf(text, sizeof(text), "Manufacturer: %s (%d)", maker,
			fLink.Manufacturer());
	} else {
		snprintf(text, sizeof(text), "Manufacturer: %d",
			fLink.Manufacturer());
	}
	reply->AddString("manufacturer_text", text);
	reply->AddInt32("prompt", fLink.Prompt());
	reply->AddString("prompt_address", fLink.PromptAddress());
	reply->AddInt32("prompt_type", fLink.PromptType());
	reply->AddInt32("prompt_value", (int32)fLink.PromptValue());
	reply->AddInt32("prompt_hint", fLink.PromptHint());
	reply->AddString("detail", fLink.Detail());
	for (int i = 0; i < fLink.RemoteCount(); i++) {
		reply->AddString("device", fLink.RemoteLine(i));
		reply->AddString("device_address", fLink.RemoteAddress(i));
		reply->AddInt32("device_type", fLink.RemoteType(i));
		reply->AddBool("device_connected", fLink.RemoteConnected(i));
		reply->AddBool("device_paired", fLink.RemotePaired(i));
		reply->AddString("device_name", fLink.RemoteName(i));
		reply->AddInt32("device_class", (int32)fLink.RemoteClass(i));
		Bond bond;
		reply->AddBool("device_input",
			fStore.Find(fLink.RemoteAddress(i), &bond)
				&& !bond.descriptor.empty());
		reply->AddBool("device_network", fLink.RemoteConnected(i)
			&& fPan.IsOn(fLink.RemoteAddress(i)));
	}
}


void
BluetoothServerApp::Reply(BMessage* message, status_t status)
{
	char why[256];
	why[0] = '\0';
	if (status != B_OK)
		snprintf(why, sizeof(why), "%s", fLink.Detail());
	status_t refreshed = fLink.Refresh();
	if (why[0] != '\0')
		fLink.SetDetail(why);
	else
		status = refreshed;

	BMessage reply(status == B_OK ? 'okok' : 'fail');
	reply.AddInt32("error", status);
	Fill(&reply);
	message->SendReply(&reply);
}


void
BluetoothServerApp::MessageReceived(BMessage* message)
{
	status_t status = B_OK;
	const char* address = NULL;
	int32 type = 0;
	int32 major = 1;
	int32 minor = 1;
	const char* pin = NULL;
	switch (message->what) {
		case BTSV_GET_STATE:
			break;
		case BTSV_SET_POWERED:
			status = fLink.SetPowered(message->FindBool("powered"));
			break;
		case BTSV_SET_DISCOVERABLE:
			status = fLink.SetDiscoverable(message->FindBool("discoverable"));
			break;
		case BTSV_SET_PAIRABLE:
			status = fLink.SetPairable(message->FindBool("pairable"));
			break;
		case BTSV_SET_CONNECTABLE:
			status = fLink.SetConnectable(message->FindBool("connectable"));
			break;
		case BTSV_SET_LINK_SECURITY:
			status = fLink.SetLinkSecurity(message->FindBool("link_security"));
			break;
		case BTSV_SET_SSP:
			status = fLink.SetSsp(message->FindBool("ssp"));
			break;
		case BTSV_SET_LE:
			status = fLink.SetLe(message->FindBool("le"));
			break;
		case BTSV_SET_BREDR:
			status = fLink.SetBredr(message->FindBool("bredr"));
			break;
		case BTSV_SET_ADVERTISING:
			status = fLink.SetAdvertising(message->FindBool("advertising"));
			break;
		case BTSV_SET_SECURE_CONN:
			status = fLink.SetSecureConn(message->FindBool("secure"));
			break;
		case BTSV_SET_CLASS:
			message->FindInt32("major", &major);
			message->FindInt32("minor", &minor);
			status = fLink.SetClass((uint8)major, (uint8)(minor << 2));
			break;
		case BTSV_START_INQUIRY:
			status = fLink.StartInquiry();
			break;
		case BTSV_STOP_INQUIRY:
			status = fLink.StopInquiry();
			break;
		case BTSV_SET_NAME:
		{
			const char* name = NULL;
			if (message->FindString("name", &name) != B_OK)
				name = "";
			status = fLink.SetName(name);
			break;
		}
		case BTSV_PAIR:
		case BTSV_UNPAIR:
		case BTSV_DISCONNECT:
		case BTSV_CANCEL_PAIR:
			if (message->FindString("address", &address) != B_OK
				|| address == NULL)
				address = "";
			message->FindInt32("type", &type);
			if (message->what == BTSV_PAIR)
				status = fLink.Pair(address, (uint8)type);
			else if (message->what == BTSV_UNPAIR)
				status = fLink.Unpair(address, (uint8)type);
			else if (message->what == BTSV_DISCONNECT)
				status = fLink.Disconnect(address, (uint8)type);
			else
				status = fLink.CancelPair(address, (uint8)type);
			break;
		case BTSV_CONNECT:
			if (message->FindString("address", &address) == B_OK
				&& address != NULL) {
				Connect(address);
				fLink.SetNote("Connecting" B_UTF8_ELLIPSIS);
			}
			break;
		case BTSV_SET_NETWORK:
			if (message->FindString("address", &address) != B_OK
				|| address == NULL)
				break;
			if (message->FindBool("on")) {
				fPan.Join(address);
				fLink.SetNote("Asking the phone for its internet"
					B_UTF8_ELLIPSIS);
			} else
				fPan.Leave(address);
			break;
		case BTSV_RESET_DEFAULTS:
			fStore.SetDefaults(AdapterDefaults());
			status = fLink.ApplyDefaults();
			break;
		case BTSV_CONFIRM:
			status = fLink.Confirm(message->FindBool("accept"));
			break;
		case BTSV_PIN_REPLY:
			if (message->FindString("pin", &pin) != B_OK || pin == NULL)
				pin = "";
			status = fLink.ReplyPin(pin, message->FindBool("accept"));
			break;
		case BTSV_PASSKEY_REPLY:
			status = fLink.ReplyPasskey((uint32)message->FindInt32("passkey"),
				message->FindBool("accept"));
			break;
		default:
			fLink.SetDetail("Unknown Bluetooth request.");
			status = B_BAD_VALUE;
			break;
	}
	if (status == B_OK)
		Remember(message);
	Settle();
	Reply(message, status);
}


int
bluetooth_server_main()
{
	// SystemSettings writes a pipe. The helper can exit first, and that
	// write would end this process. Same disposition as kanso-power.
	signal(SIGPIPE, SIG_IGN);
	BluetoothServerApp app;
	app.Run();
	return 0;
}
