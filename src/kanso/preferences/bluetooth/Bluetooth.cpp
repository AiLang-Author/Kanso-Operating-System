// Bluetooth preferences. The window follows the Haiku preflet: Server and
// Help menus, a Remote devices tab, a Settings tab, and Defaults / Revert.
// bluetooth_server owns the kernel management socket. Inquiry time is a
// timer in this window. The kernel does not take a duration.
#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <CheckBox.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <OptionPopUp.h>
#include <OS.h>
#include <PopUpMenu.h>
#include <Roster.h>
#include <ScrollView.h>
#include <SeparatorView.h>
#include <Slider.h>
#include <StringItem.h>
#include <StringView.h>
#include <TabView.h>
#include <TextControl.h>
#include <Window.h>

#include <bt_server.h>

#include <stdio.h>
#include <string.h>


namespace {

const uint32 kRefresh = 'refr';
const uint32 kPower = 'pwr ';
const uint32 kDiscover = 'disc';
const uint32 kPairable = 'bond';
const uint32 kConnectable = 'conn';
const uint32 kSecurity = 'link';
const uint32 kSsp = 'ssp ';
const uint32 kBredr = 'bred';
const uint32 kLe = 'le  ';
const uint32 kAdvertising = 'adv ';
const uint32 kSecure = 'secu';
const uint32 kName = 'name';
const uint32 kClass = 'sDC0';
const uint32 kInquiry = 'afEa';
const uint32 kAdd = 'ddDv';
const uint32 kRemove = 'rmDv';
const uint32 kPair = 'trDv';
const uint32 kDisconnect = 'dsDv';
const uint32 kCancel = 'cnDv';
const uint32 kStartServices = 'SrSR';
const uint32 kStopServices = 'StST';
const uint32 kShowPrompt = 'prmt';
const uint32 kPinDone = 'pinR';
const int kDeviceCap = 32;


void
ClearList(BListView* list)
{
	while (list->CountItems() > 0)
		delete list->RemoveItem((int32)0);
}


class BluetoothWindow;

class DeviceList : public BListView {
public:
	DeviceList()
		:
		BListView("DeviceList", B_SINGLE_SELECTION_LIST)
	{
	}

	void SelectionChanged() override;
};


class PinWindow : public BWindow {
public:
	PinWindow(BMessenger target, bool passkey)
		:
		BWindow(BRect(220, 180, 560, 320), passkey ? "Passkey" : "PIN",
			B_TITLED_WINDOW,
			B_NOT_RESIZABLE | B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
		fTarget(target),
		fSent(false)
	{
		const char* help = passkey
			? "Type the passkey shown on the other device."
			: "Type the PIN for this device.";
		fText = new BTextControl("entry", passkey ? "Passkey:" : "PIN:",
			"", NULL);
		BButton* ok = new BButton("ok", "OK", new BMessage('pok '));
		BButton* cancel = new BButton("cancel", "Cancel", new BMessage('pcn '));
		ok->SetTarget(this);
		cancel->SetTarget(this);
		BLayoutBuilder::Group<>(this, B_VERTICAL, 8)
			.SetInsets(12)
			.Add(new BStringView("help", help))
			.Add(fText)
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(cancel)
				.Add(ok)
			.End()
		.End();
		ok->MakeDefault(true);
		fText->MakeFocus(true);
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what == 'pok ' || message->what == 'pcn ') {
			Finish(message->what == 'pok ');
			Quit();
			return;
		}
		BWindow::MessageReceived(message);
	}

	bool QuitRequested() override
	{
		Finish(false);
		return true;
	}

private:
	void Finish(bool accept)
	{
		if (fSent)
			return;
		fSent = true;
		BMessage done(kPinDone);
		done.AddBool("accept", accept);
		const char* text = fText->Text();
		done.AddString("text", text != NULL ? text : "");
		fTarget.SendMessage(&done);
	}

	BMessenger		fTarget;
	BTextControl*	fText;
	bool			fSent;
};


class BluetoothWindow : public BWindow {
public:
	BluetoothWindow()
		:
		BWindow(BRect(80, 40, 980, 700), "Bluetooth", B_TITLED_WINDOW,
			B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fPulse(NULL),
		fDeviceCount(0),
		fInquiryDeadline(0),
		fPromptKind(BT_PROMPT_NONE),
		fPromptValue(0),
		fPromptHint(0),
		fPromptType(0),
		fDiscovering(false),
		fPairing(false),
		fPromptVisible(false)
	{
		fPromptAddress[0] = '\0';
		fLocalLabel[0] = '\0';
		for (int i = 0; i < kDeviceCap; i++) {
			fAddress[i][0] = '\0';
			fType[i] = 0;
		}

		fDefaults = new BButton("defaults", "Defaults", new BMessage('dflt'));
		fDefaults->SetEnabled(false);
		fRevert = new BButton("revert", "Revert", new BMessage('rvrt'));
		fRevert->SetEnabled(false);

		fMenuBar = new BMenuBar(Bounds(), "menu_bar");
		fServerMenu = new BMenu("Server");
		fServerMenu->AddItem(new BMenuItem(
			"Start bluetooth services" B_UTF8_ELLIPSIS,
			new BMessage(kStartServices)));
		fServerMenu->AddItem(new BMenuItem(
			"Stop bluetooth services" B_UTF8_ELLIPSIS,
			new BMessage(kStopServices)));
		fServerMenu->AddSeparatorItem();
		fServerMenu->AddItem(new BMenuItem(
			"Refresh local devices" B_UTF8_ELLIPSIS,
			new BMessage(kRefresh)));
		fMenuBar->AddItem(fServerMenu);
		fHelpMenu = new BMenu("Help");
		fHelpMenu->AddItem(new BMenuItem(
			"About Bluetooth" B_UTF8_ELLIPSIS,
			new BMessage(B_ABOUT_REQUESTED)));
		fMenuBar->AddItem(fHelpMenu);

		fDevices = new DeviceList();
		fAdd = new BButton("add", "Add" B_UTF8_ELLIPSIS, new BMessage(kAdd));
		fRemove = new BButton("remove", "Remove", new BMessage(kRemove));
		fPair = new BButton("pair", "Pair" B_UTF8_ELLIPSIS, new BMessage(kPair));
		fPair->SetEnabled(false);
		fDisconnect = new BButton("disconnect", "Disconnect",
			new BMessage(kDisconnect));
		fDisconnect->SetEnabled(false);
		fCancel = new BButton("cancel", "Cancel", new BMessage(kCancel));
		fCancel->SetEnabled(false);
		BView* remote = new BView("Remote devices", 0);
		BLayoutBuilder::Group<>(remote, B_HORIZONTAL, 10)
			.SetInsets(5)
			.Add(new BScrollView("ScrollView", fDevices, 0, false, true))
			.AddGroup(B_VERTICAL)
				.SetInsets(0, 15, 0, 15)
				.Add(fAdd)
				.Add(fRemove)
				.AddGlue()
				.Add(fPair)
				.Add(fDisconnect)
				.Add(fCancel)
				.AddGlue()
			.End()
		.End();

		fClassMenu = new BOptionPopUp("DeviceClass", "Identify host as:",
			new BMessage(kClass));
		fClassMenu->AddOption("Desktop", 1);
		fClassMenu->AddOption("Server", 2);
		fClassMenu->AddOption("Laptop", 3);
		fClassMenu->AddOption("Handheld", 4);
		fClassMenu->AddOption("Smart phone", 5);
		fClassMenu->SetValue(1);

		fName = new BTextControl("FriendlyName", "Friendly name:", "",
			new BMessage(kName));
		fInquiry = new BSlider("time", "Default inquiry time: 15",
			new BMessage(kInquiry), 15, 61, B_HORIZONTAL);
		fInquiry->SetLimitLabels("15 secs", "61 secs");
		fInquiry->SetHashMarks(B_HASH_MARKS_BOTTOM);
		fInquiry->SetHashMarkCount(20);
		fInquiry->SetValue(15);

		fLocalMenu = new BPopUpMenu("No Bluetooth adapter.");
		fLocalMenu->AddItem(new BMenuItem("No Bluetooth adapter.", NULL));
		fLocalField = new BMenuField("devices",
			"Local devices found on system:", fLocalMenu);

		fIdentityName = new BStringView("id-name", "");
		fIdentityName->SetFont(be_bold_font);
		fIdentityAddr = new BStringView("id-addr", "");
		fIdentityClass = new BStringView("id-class", "");
		fIdentityService = new BStringView("id-service", "");
		fIdentityHci = new BStringView("id-hci", "");
		fIdentityMfg = new BStringView("id-mfg", "");
		fStatus = new BStringView("status", "Bluetooth server is not running.");

		fPower = MakeBox("power", "Powered", kPower);
		fDiscover = MakeBox("discover", "Discoverable", kDiscover);
		fConnectableBox = MakeBox("connectable", "Connectable", kConnectable);
		fPairableBox = MakeBox("pairable", "Pairable", kPairable);
		fSecurity = MakeBox("auth", "Authenticate", kSecurity);
		fSspBox = MakeBox("ssp", "Secure Simple Pairing", kSsp);
		fBredrBox = MakeBox("bredr", "BR/EDR", kBredr);
		fLeBox = MakeBox("le", "Low Energy", kLe);
		fAdvertisingBox = MakeBox("adv", "Advertising", kAdvertising);
		fSecureBox = MakeBox("secure", "Secure connections", kSecure);

		BView* settings = new BView("Settings", 0);
		BLayoutBuilder::Group<>(settings, B_VERTICAL, 4)
			.SetInsets(10)
			.Add(fClassMenu)
			.Add(fName)
			.Add(fInquiry)
			.Add(fLocalField)
			.Add(fIdentityName)
			.Add(fIdentityAddr)
			.Add(fIdentityClass)
			.Add(fIdentityService)
			.Add(fIdentityHci)
			.Add(fIdentityMfg)
			.Add(fStatus)
			.AddGroup(B_HORIZONTAL, 12)
				.AddGroup(B_VERTICAL, 0)
					.Add(fPower)
					.Add(fDiscover)
					.Add(fConnectableBox)
					.Add(fPairableBox)
					.Add(fSecurity)
				.End()
				.AddGroup(B_VERTICAL, 0)
					.Add(fSspBox)
					.Add(fBredrBox)
					.Add(fLeBox)
					.Add(fAdvertisingBox)
					.Add(fSecureBox)
				.End()
				.AddGlue()
			.End()
			.AddGlue()
		.End();

		BTabView* tabs = new BTabView("tabview", B_WIDTH_FROM_LABEL);
		tabs->SetBorder(B_NO_BORDER);
		tabs->AddTab(remote);
		tabs->AddTab(settings);

		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.SetInsets(0)
			.Add(fMenuBar)
			.Add(tabs)
			.Add(new BSeparatorView(B_HORIZONTAL))
			.AddGroup(B_HORIZONTAL)
				.SetInsets(10, 8, 10, 10)
				.Add(fDefaults)
				.Add(fRevert)
				.AddGlue()
			.End()
		.End();

		BControl* controls[] = {
			fAdd, fRemove, fPair, fDisconnect, fCancel, fClassMenu, fName,
			fInquiry, fPower, fDiscover, fConnectableBox, fPairableBox,
			fSecurity, fSspBox, fBredrBox, fLeBox, fAdvertisingBox, fSecureBox
		};
		for (uint32 i = 0; i < sizeof(controls) / sizeof(controls[0]); i++)
			controls[i]->SetTarget(this);
	}

	void Show() override
	{
		fServerMenu->SetTargetForItems(this);
		fHelpMenu->SetTargetForItems(this);
		BWindow::Show();
		if (fPulse == NULL) {
			BMessage tick(kRefresh);
			fPulse = new BMessageRunner(BMessenger(this), &tick, 2000000);
		}
		PostMessage(kRefresh);
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kRefresh:
				if (fInquiryDeadline != 0
					&& system_time() >= fInquiryDeadline) {
					fInquiryDeadline = 0;
					BMessage stop(BTSV_STOP_INQUIRY);
					Apply(&stop);
					return;
				}
				Reload(BTSV_GET_STATE);
				return;
			case kPower:
				SendFlag(BTSV_SET_POWERED, "powered", fPower);
				return;
			case kDiscover:
				SendFlag(BTSV_SET_DISCOVERABLE, "discoverable", fDiscover);
				return;
			case kPairable:
				SendFlag(BTSV_SET_PAIRABLE, "pairable", fPairableBox);
				return;
			case kConnectable:
				SendFlag(BTSV_SET_CONNECTABLE, "connectable", fConnectableBox);
				return;
			case kSecurity:
				SendFlag(BTSV_SET_LINK_SECURITY, "link_security", fSecurity);
				return;
			case kSsp:
				SendFlag(BTSV_SET_SSP, "ssp", fSspBox);
				return;
			case kBredr:
				SendFlag(BTSV_SET_BREDR, "bredr", fBredrBox);
				return;
			case kLe:
				SendFlag(BTSV_SET_LE, "le", fLeBox);
				return;
			case kAdvertising:
				SendFlag(BTSV_SET_ADVERTISING, "advertising", fAdvertisingBox);
				return;
			case kSecure:
				SendFlag(BTSV_SET_SECURE_CONN, "secure", fSecureBox);
				return;
			case kName:
			{
				BMessage request(BTSV_SET_NAME);
				request.AddString("name", fName->Text());
				Apply(&request);
				return;
			}
			case kClass:
				SendClass(message);
				return;
			case kInquiry:
				UpdateInquiryLabel();
				return;
			case kAdd:
				fInquiryDeadline = system_time()
					+ (bigtime_t)fInquiry->Value() * 1000000;
				Reload(BTSV_START_INQUIRY);
				return;
			case kRemove:
				SendDevice(BTSV_UNPAIR);
				return;
			case kPair:
				SendDevice(BTSV_PAIR);
				return;
			case kDisconnect:
				SendDevice(BTSV_DISCONNECT);
				return;
			case kCancel:
				CancelWork();
				return;
			case kStartServices:
				StartServices();
				return;
			case kStopServices:
				StopServices();
				return;
			case kShowPrompt:
				ShowPrompt();
				return;
			case kPinDone:
				FinishPin(message);
				return;
			case B_ABOUT_REQUESTED:
			{
				BAlert* alert = new BAlert("About Bluetooth",
					"Bluetooth controls the local adapter through "
					"bluetooth_server and the kernel management socket.",
					"OK");
				alert->Go();
				return;
			}
			default:
				break;
		}
		BWindow::MessageReceived(message);
	}

	bool QuitRequested() override
	{
		delete fPulse;
		fPulse = NULL;
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

	void DeviceSelected()
	{
		int32 sel = fDevices->CurrentSelection();
		bool chosen = sel >= 0 && sel < fDeviceCount;
		fPair->SetEnabled(chosen);
		fDisconnect->SetEnabled(chosen);
		fCancel->SetEnabled(fDiscovering || fPairing || fPromptKind != 0);
	}

private:
	static BCheckBox* MakeBox(const char* name, const char* label, uint32 what)
	{
		BCheckBox* box = new BCheckBox(name, label, new BMessage(what));
		box->SetEnabled(false);
		return box;
	}

	void UpdateInquiryLabel()
	{
		char label[64];
		snprintf(label, sizeof(label), "Default inquiry time: %ld",
			(long)fInquiry->Value());
		fInquiry->SetLabel(label);
	}

	void SendFlag(uint32 what, const char* field, BCheckBox* box)
	{
		BMessage request(what);
		request.AddBool(field, box->Value() == B_CONTROL_ON);
		Apply(&request);
	}

	void SendClass(BMessage* message)
	{
		int32 deviceClass = 0;
		if (message->FindInt32("be:value", &deviceClass) != B_OK)
			return;
		int32 major = 1;
		int32 minor = deviceClass;
		if (deviceClass == 5) {
			major = 2;
			minor = 3;
		}
		BMessage request(BTSV_SET_CLASS);
		request.AddInt32("major", major);
		request.AddInt32("minor", minor);
		Apply(&request);
	}

	bool SelectedDevice(char* address, size_t addressSize, int32* type)
	{
		int32 sel = fDevices->CurrentSelection();
		if (sel < 0 || sel >= fDeviceCount)
			return false;
		snprintf(address, addressSize, "%s", fAddress[sel]);
		*type = fType[sel];
		return true;
	}

	void SendDevice(uint32 what)
	{
		char address[18];
		int32 type = 0;
		if (!SelectedDevice(address, sizeof(address), &type))
			return;
		BMessage request(what);
		request.AddString("address", address);
		request.AddInt32("type", type);
		Apply(&request);
	}

	void CancelWork()
	{
		fInquiryDeadline = 0;
		BMessage stop(BTSV_STOP_INQUIRY);
		Apply(&stop);
		char address[18];
		int32 type = 0;
		bool have = SelectedDevice(address, sizeof(address), &type);
		if (!have && fPromptAddress[0] != '\0') {
			snprintf(address, sizeof(address), "%s", fPromptAddress);
			type = fPromptType;
			have = true;
		}
		if (!have)
			return;
		BMessage cancel(BTSV_CANCEL_PAIR);
		cancel.AddString("address", address);
		cancel.AddInt32("type", type);
		Apply(&cancel);
	}

	void StartServices()
	{
		if (be_roster->IsRunning(BTSV_SIGNATURE_TYPE)) {
			fStatus->SetText("Bluetooth services are already running.");
			return;
		}
		status_t error = be_roster->Launch(BTSV_SIGNATURE_TYPE);
		if (error == B_OK)
			fStatus->SetText("Bluetooth services started.");
		else {
			char text[128];
			snprintf(text, sizeof(text),
				"Could not start bluetooth services (%d).", (int)error);
			fStatus->SetText(text);
		}
	}

	void StopServices()
	{
		if (!be_roster->IsRunning(BTSV_SIGNATURE_TYPE)) {
			fStatus->SetText("Bluetooth services are not running.");
			return;
		}
		BMessenger(BTSV_SIGNATURE_TYPE).SendMessage(B_QUIT_REQUESTED);
		fStatus->SetText(
			"Asked the Bluetooth server to quit. The system starts it again.");
	}

	void Reload(uint32 what)
	{
		BMessage request(what);
		Apply(&request);
	}

	void SetBox(BCheckBox* box, bool on, bool enabled)
	{
		box->SetEnabled(enabled);
		box->SetValue(on && enabled ? B_CONTROL_ON : B_CONTROL_OFF);
	}

	void Apply(BMessage* request)
	{
		BMessenger server(BTSV_SIGNATURE_TYPE);
		if (!server.IsValid()) {
			fStatus->SetText("Bluetooth server is not running.");
			fIdentityName->SetText("No Bluetooth adapter.");
			fIdentityAddr->SetText("");
			fIdentityClass->SetText("");
			fIdentityService->SetText("");
			fIdentityHci->SetText("");
			fIdentityMfg->SetText("");
			ClearList(fDevices);
			fDeviceCount = 0;
			uint32 mask = 0;
			ApplyFlags(false, mask, request);
			DeviceSelected();
			return;
		}
		BMessage reply;
		if (server.SendMessage(request, &reply) != B_OK) {
			fStatus->SetText("The Bluetooth server did not answer.");
			return;
		}
		const char* detail = "";
		if (reply.FindString("detail", &detail) != B_OK || detail == NULL)
			detail = "";
		fStatus->SetText(detail);

		int32 count = reply.FindInt32("count");
		bool has = count > 0;
		const char* name = "";
		reply.FindString("name", &name);
		if (name == NULL)
			name = "";
		if (fName->TextView() == NULL || !fName->TextView()->IsFocus())
			fName->SetText(name);
		fClassMenu->SetEnabled(has);
		fName->SetEnabled(has);

		const char* address = "";
		reply.FindString("address", &address);
		if (address == NULL)
			address = "";
		int32 index = reply.FindInt32("index");
		char local[128];
		if (!has)
			snprintf(local, sizeof(local), "No Bluetooth adapter.");
		else if (count > 1) {
			snprintf(local, sizeof(local), "hci%ld  %s  (+%ld more)",
				(long)index, address, (long)(count - 1));
		} else {
			snprintf(local, sizeof(local), "hci%ld  %s", (long)index, address);
		}
		if (strcmp(fLocalLabel, local) != 0) {
			snprintf(fLocalLabel, sizeof(fLocalLabel), "%s", local);
			while (fLocalMenu->CountItems() > 0)
				delete fLocalMenu->RemoveItem((int32)0);
			BMenuItem* item = new BMenuItem(fLocalLabel, NULL);
			item->SetMarked(true);
			fLocalMenu->AddItem(item);
		}

		if (!has) {
			fIdentityName->SetText("No Bluetooth adapter.");
			fIdentityAddr->SetText("");
			fIdentityClass->SetText("");
			fIdentityService->SetText("");
			fIdentityHci->SetText("");
			fIdentityMfg->SetText("");
		} else {
			fIdentityName->SetText(name[0] != '\0' ? name : "(unnamed)");
			fIdentityAddr->SetText(address);
			CopyField(&reply, "class_text", fIdentityClass);
			CopyField(&reply, "service_text", fIdentityService);
			CopyField(&reply, "hci_text", fIdentityHci);
			CopyField(&reply, "manufacturer_text", fIdentityMfg);
			int32 c0 = reply.FindInt32("class0");
			int32 c1 = reply.FindInt32("class1");
			uint32 cod = (uint32)c0 | ((uint32)c1 << 8);
			int major = (int)((cod >> 8) & 0x1f);
			int minor = (int)((cod >> 2) & 0x3f);
			int menu = 0;
			if (major == 1 && minor >= 1 && minor <= 4)
				menu = minor;
			else if (major == 2 && minor == 3)
				menu = 5;
			if (menu != 0)
				fClassMenu->SetValue(menu);
		}

		uint32 supported = (uint32)reply.FindInt32("supported");
		SetBox(fPower, reply.FindBool("powered"),
			has && (supported & BT_SETTING_POWERED) != 0);
		SetBox(fDiscover, reply.FindBool("discoverable"),
			has && (supported & BT_SETTING_DISCOVERABLE) != 0);
		SetBox(fConnectableBox, reply.FindBool("connectable"),
			has && (supported & BT_SETTING_CONNECTABLE) != 0);
		SetBox(fPairableBox, reply.FindBool("pairable"),
			has && (supported & BT_SETTING_BONDABLE) != 0);
		SetBox(fSecurity, reply.FindBool("link_security"),
			has && (supported & BT_SETTING_LINK_SECURITY) != 0);
		SetBox(fSspBox, reply.FindBool("ssp"),
			has && (supported & BT_SETTING_SSP) != 0);
		SetBox(fBredrBox, reply.FindBool("bredr"),
			has && (supported & BT_SETTING_BREDR) != 0);
		SetBox(fLeBox, reply.FindBool("le"),
			has && (supported & BT_SETTING_LE) != 0);
		SetBox(fAdvertisingBox, reply.FindBool("advertising"),
			has && (supported & BT_SETTING_ADVERTISING) != 0);
		SetBox(fSecureBox, reply.FindBool("secure"),
			has && (supported & BT_SETTING_SECURE_CONN) != 0);

		fDiscovering = reply.FindBool("discovering");
		fPairing = reply.FindBool("pairing");
		RememberSelection();
		ClearList(fDevices);
		fDeviceCount = 0;
		const char* line = NULL;
		for (int32 i = 0; reply.FindString("device", i, &line) == B_OK
			&& i < kDeviceCap; i++) {
			fDevices->AddItem(new BStringItem(line));
			const char* deviceAddress = "";
			reply.FindString("device_address", i, &deviceAddress);
			if (deviceAddress == NULL)
				deviceAddress = "";
			snprintf(fAddress[i], sizeof(fAddress[i]), "%s", deviceAddress);
			fType[i] = reply.FindInt32("device_type", i);
			fDeviceCount++;
		}
		RestoreSelection();

		fPromptKind = reply.FindInt32("prompt");
		const char* promptAddress = "";
		reply.FindString("prompt_address", &promptAddress);
		if (promptAddress == NULL)
			promptAddress = "";
		snprintf(fPromptAddress, sizeof(fPromptAddress), "%s", promptAddress);
		fPromptType = reply.FindInt32("prompt_type");
		fPromptValue = (uint32)reply.FindInt32("prompt_value");
		fPromptHint = reply.FindInt32("prompt_hint");
		if (fPromptKind == 0)
			fPromptVisible = false;
		else if (!fPromptVisible && fPromptAddress[0] != '\0') {
			fPromptVisible = true;
			PostMessage(kShowPrompt);
		}
		DeviceSelected();
	}

	void ApplyFlags(bool has, uint32 supported, BMessage* request)
	{
		(void)request;
		(void)supported;
		(void)has;
		SetBox(fPower, false, false);
		SetBox(fDiscover, false, false);
		SetBox(fConnectableBox, false, false);
		SetBox(fPairableBox, false, false);
		SetBox(fSecurity, false, false);
		SetBox(fSspBox, false, false);
		SetBox(fBredrBox, false, false);
		SetBox(fLeBox, false, false);
		SetBox(fAdvertisingBox, false, false);
		SetBox(fSecureBox, false, false);
		fClassMenu->SetEnabled(false);
		fName->SetEnabled(false);
	}

	static void CopyField(BMessage* reply, const char* name, BStringView* view)
	{
		const char* text = "";
		reply->FindString(name, &text);
		if (text == NULL)
			text = "";
		view->SetText(text);
	}

	void RememberSelection()
	{
		fKeepAddress[0] = '\0';
		fKeepType = -1;
		int32 sel = fDevices->CurrentSelection();
		if (sel < 0 || sel >= fDeviceCount)
			return;
		snprintf(fKeepAddress, sizeof(fKeepAddress), "%s", fAddress[sel]);
		fKeepType = fType[sel];
	}

	void RestoreSelection()
	{
		if (fKeepAddress[0] == '\0')
			return;
		for (int32 i = 0; i < fDeviceCount; i++) {
			if (fType[i] == fKeepType && strcmp(fAddress[i], fKeepAddress) == 0) {
				fDevices->Select(i);
				return;
			}
		}
	}

	void ShowPrompt()
	{
		if (fPromptKind == BT_PROMPT_CONFIRM) {
			char text[256];
			if (fPromptHint != 0) {
				snprintf(text, sizeof(text), "Accept the connection from %s?",
					fPromptAddress);
			} else {
				snprintf(text, sizeof(text),
					"Confirm %s is showing passkey %06u.",
					fPromptAddress, fPromptValue);
			}
			BAlert* alert = new BAlert("Pair", text, "Reject", "Confirm", NULL,
				B_WIDTH_AS_USUAL, B_WARNING_ALERT);
			int32 which = alert->Go();
			BMessage request(BTSV_CONFIRM);
			request.AddBool("accept", which == 1);
			Apply(&request);
			return;
		}
		if (fPromptKind == BT_PROMPT_PIN || fPromptKind == BT_PROMPT_PASSKEY) {
			PinWindow* pin = new PinWindow(BMessenger(this),
				fPromptKind == BT_PROMPT_PASSKEY);
			pin->Show();
		}
	}

	void FinishPin(BMessage* message)
	{
		bool accept = message->FindBool("accept");
		const char* text = "";
		message->FindString("text", &text);
		if (text == NULL)
			text = "";
		if (fPromptKind == BT_PROMPT_PASSKEY) {
			unsigned int value = 0;
			sscanf(text, "%u", &value);
			BMessage request(BTSV_PASSKEY_REPLY);
			request.AddBool("accept", accept);
			request.AddInt32("passkey", (int32)value);
			Apply(&request);
			return;
		}
		BMessage request(BTSV_PIN_REPLY);
		request.AddBool("accept", accept);
		request.AddString("pin", text);
		Apply(&request);
	}

	BMenuBar*		fMenuBar;
	BMenu*			fServerMenu;
	BMenu*			fHelpMenu;
	BButton*		fDefaults;
	BButton*		fRevert;
	DeviceList*		fDevices;
	BButton*		fAdd;
	BButton*		fRemove;
	BButton*		fPair;
	BButton*		fDisconnect;
	BButton*		fCancel;
	BOptionPopUp*	fClassMenu;
	BTextControl*	fName;
	BSlider*		fInquiry;
	BPopUpMenu*		fLocalMenu;
	BMenuField*		fLocalField;
	BStringView*	fIdentityName;
	BStringView*	fIdentityAddr;
	BStringView*	fIdentityClass;
	BStringView*	fIdentityService;
	BStringView*	fIdentityHci;
	BStringView*	fIdentityMfg;
	BStringView*	fStatus;
	BCheckBox*		fPower;
	BCheckBox*		fDiscover;
	BCheckBox*		fConnectableBox;
	BCheckBox*		fPairableBox;
	BCheckBox*		fSecurity;
	BCheckBox*		fSspBox;
	BCheckBox*		fBredrBox;
	BCheckBox*		fLeBox;
	BCheckBox*		fAdvertisingBox;
	BCheckBox*		fSecureBox;
	BMessageRunner*	fPulse;
	char			fAddress[kDeviceCap][18];
	int32			fType[kDeviceCap];
	int32			fDeviceCount;
	char			fKeepAddress[18];
	int32			fKeepType;
	char			fLocalLabel[128];
	bigtime_t		fInquiryDeadline;
	int32			fPromptKind;
	char			fPromptAddress[18];
	uint32			fPromptValue;
	int32			fPromptHint;
	int32			fPromptType;
	bool			fDiscovering;
	bool			fPairing;
	bool			fPromptVisible;
};


void
DeviceList::SelectionChanged()
{
	BluetoothWindow* window = dynamic_cast<BluetoothWindow*>(Window());
	if (window != NULL)
		window->DeviceSelected();
}


class BluetoothApp : public BApplication {
public:
	BluetoothApp()
		:
		BApplication(BTUI_SIGNATURE_TYPE)
	{
	}

	void ReadyToRun() override
	{
		(new BluetoothWindow())->Show();
	}
};

}  // namespace


int
main()
{
	BluetoothApp app;
	app.Run();
	return 0;
}
