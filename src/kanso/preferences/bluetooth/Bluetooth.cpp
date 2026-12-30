// Bluetooth preferences. The Devices tab is all most people need: switch
// it on, pick a device, press the one button that fits. The window searches
// when it opens. The kernel's own switches are on the Advanced tab.
// bluetooth_server owns the kernel management socket. Inquiry time is a
// timer in this window. The kernel does not take a duration.
#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <CheckBox.h>
#include <FilePanel.h>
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

#include <bluetooth/FileSender.h>
#include <bt_server.h>
#include <PhoneServer.h>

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
const uint32 kMain = 'main';
const uint32 kDefaults = 'dflt';
const uint32 kStartServices = 'SrSR';
const uint32 kStopServices = 'StST';
const uint32 kShowPrompt = 'prmt';
const uint32 kPinDone = 'pinR';
const uint32 kSend = 'send';
const uint32 kNetwork = 'netw';
const uint32 kPhoneFolders = 'phfo';
const uint32 kAskPhones = 'phas';
const uint32 kSendRefs = 'srfs';
const bigtime_t kSendTextStays = 10000000;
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
		BWindow(BRect(80, 40, 640, 480), "Bluetooth", B_TITLED_WINDOW,
			B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fPulse(NULL),
		fPanel(NULL),
		fSender(NULL),
		fSendTextUntil(0),
		fDeviceCount(0),
		fInquiryDeadline(0),
		fPromptKind(BT_PROMPT_NONE),
		fPromptValue(0),
		fPromptHint(0),
		fPromptType(0),
		fDiscovering(false),
		fPairing(false),
		fSearched(false),
		fPromptVisible(false)
	{
		fPromptAddress[0] = '\0';
		fLocalLabel[0] = '\0';
		for (int i = 0; i < kDeviceCap; i++) {
			fAddress[i][0] = '\0';
			fType[i] = 0;
			fPaired[i] = false;
			fConnected[i] = false;
			fInput[i] = false;
			fNetwork[i] = false;
		}

		fDefaults = new BButton("defaults", "Defaults", new BMessage(kDefaults));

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

		fPower = MakeBox("power", "Bluetooth on", kPower);
		fDevices = new DeviceList();
		fDevices->SetInvocationMessage(new BMessage(kMain));
		fAdd = new BButton("search", "Stop searching", new BMessage(kAdd));
		fMain = new BButton("main", "Disconnect", new BMessage(kMain));
		fMain->SetEnabled(false);
		fSend = new BButton("send", "Send files" B_UTF8_ELLIPSIS,
			new BMessage(kSend));
		fSend->SetEnabled(false);
		fInternet = new BButton("internet", "Use internet",
			new BMessage(kNetwork));
		fInternet->SetEnabled(false);
		fRemove = new BButton("forget", "Forget", new BMessage(kRemove));
		fRemove->SetEnabled(false);
		fStatus = new BStringView("status", "Bluetooth server is not running.");
		fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fStatus->SetTruncation(B_TRUNCATE_END);
		BStringView* hint = new BStringView("hint",
			"To add a device, put it in pairing mode, then pick it here.");
		BView* remote = new BView("Devices", 0);
		BLayoutBuilder::Group<>(remote, B_VERTICAL, 8)
			.SetInsets(10)
			.Add(fPower)
			.AddGroup(B_HORIZONTAL, 10)
				.Add(new BScrollView("ScrollView", fDevices, 0, false, true))
				.AddGroup(B_VERTICAL)
					.Add(fMain)
					.Add(fSend)
					.Add(fInternet)
					.Add(fRemove)
					.AddGlue()
					.Add(fAdd)
				.End()
			.End()
			.Add(hint)
			.Add(fStatus)
		.End();

		fClassMenu = new BOptionPopUp("DeviceClass", "Show this PC as:",
			new BMessage(kClass));
		fClassMenu->AddOption("Desktop", 1);
		fClassMenu->AddOption("Server", 2);
		fClassMenu->AddOption("Laptop", 3);
		fClassMenu->AddOption("Handheld", 4);
		fClassMenu->AddOption("Smart phone", 5);
		fClassMenu->SetValue(1);

		fName = new BTextControl("FriendlyName", "Name of this PC:", "",
			new BMessage(kName));
		fInquiry = new BSlider("time", "Search for 15 seconds",
			new BMessage(kInquiry), 15, 61, B_HORIZONTAL);
		fInquiry->SetLimitLabels("15 secs", "61 secs");
		fInquiry->SetHashMarks(B_HASH_MARKS_BOTTOM);
		fInquiry->SetHashMarkCount(20);
		fInquiry->SetValue(15);

		fLocalMenu = new BPopUpMenu("No Bluetooth adapter.");
		fLocalMenu->AddItem(new BMenuItem("No Bluetooth adapter.", NULL));
		fLocalField = new BMenuField("devices",
			"Adapter:", fLocalMenu);

		fIdentityName = new BStringView("id-name", "");
		fIdentityName->SetFont(be_bold_font);
		fIdentityAddr = new BStringView("id-addr", "");
		fIdentityClass = new BStringView("id-class", "");
		fIdentityService = new BStringView("id-service", "");
		fIdentityHci = new BStringView("id-hci", "");
		fIdentityMfg = new BStringView("id-mfg", "");

		fDiscover = MakeBox("discover", "Let other devices find this PC", kDiscover);
		fPhoneFolders = MakeBox("folders",
			"Keep a folder for each phone on the Desktop", kPhoneFolders);
		fConnectableBox = MakeBox("connectable", "Accept connections", kConnectable);
		fPairableBox = MakeBox("pairable", "Allow pairing", kPairable);
		fSecurity = MakeBox("auth", "Authenticate", kSecurity);
		fSspBox = MakeBox("ssp", "Secure Simple Pairing", kSsp);
		fBredrBox = MakeBox("bredr", "BR/EDR", kBredr);
		fLeBox = MakeBox("le", "Low Energy", kLe);
		fAdvertisingBox = MakeBox("adv", "Advertising", kAdvertising);
		fSecureBox = MakeBox("secure", "Secure connections", kSecure);

		BView* settings = new BView("Settings", 0);
		BLayoutBuilder::Group<>(settings, B_VERTICAL, 8)
			.SetInsets(10)
			.Add(fName)
			.Add(fClassMenu)
			.Add(fInquiry)
			.Add(fDiscover)
			.Add(fPhoneFolders)
			.AddGlue()
		.End();

		BView* advanced = new BView("Advanced", 0);
		BLayoutBuilder::Group<>(advanced, B_VERTICAL, 4)
			.SetInsets(10)
			.Add(fLocalField)
			.Add(fIdentityName)
			.Add(fIdentityAddr)
			.Add(fIdentityClass)
			.Add(fIdentityService)
			.Add(fIdentityHci)
			.Add(fIdentityMfg)
			.AddGroup(B_HORIZONTAL, 12)
				.AddGroup(B_VERTICAL, 0)
					.Add(fConnectableBox)
					.Add(fPairableBox)
					.Add(fSspBox)
					.Add(fSecureBox)
				.End()
				.AddGroup(B_VERTICAL, 0)
					.Add(fSecurity)
					.Add(fBredrBox)
					.Add(fLeBox)
					.Add(fAdvertisingBox)
				.End()
				.AddGlue()
			.End()
			.AddGlue()
		.End();

		BTabView* tabs = new BTabView("tabview", B_WIDTH_FROM_LABEL);
		tabs->SetBorder(B_NO_BORDER);
		tabs->AddTab(remote);
		tabs->AddTab(settings);
		tabs->AddTab(advanced);

		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.SetInsets(0)
			.Add(fMenuBar)
			.Add(tabs)
			.Add(new BSeparatorView(B_HORIZONTAL))
			.AddGroup(B_HORIZONTAL)
				.SetInsets(10, 8, 10, 10)
				.Add(fDefaults)
				.AddGlue()
			.End()
		.End();

		BControl* controls[] = {
			fAdd, fRemove, fMain, fSend, fInternet, fDefaults, fClassMenu, fName,
			fInquiry, fPower, fDiscover, fConnectableBox, fPairableBox,
			fPhoneFolders, fSecurity, fSspBox, fBredrBox, fLeBox, fAdvertisingBox, fSecureBox
		};
		for (uint32 i = 0; i < sizeof(controls) / sizeof(controls[0]); i++)
			controls[i]->SetTarget(this);
		fDevices->SetTarget(this);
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
		PostMessage(kAskPhones);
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
				if (fDiscovering) {
					fInquiryDeadline = 0;
					Reload(BTSV_STOP_INQUIRY);
					return;
				}
				fInquiryDeadline = system_time()
					+ (bigtime_t)fInquiry->Value() * 1000000;
				Reload(BTSV_START_INQUIRY);
				return;
			case kRemove:
				SendDevice(BTSV_UNPAIR);
				return;
			case kAskPhones:
				AskPhones(PHSV_GET_SETTINGS);
				return;
			case kPhoneFolders:
				AskPhones(PHSV_SET_SETTINGS);
				return;
			case kSend:
				if (fSender != NULL)
					fSender->Cancel();
				else
					ChooseFiles();
				return;
			case kSendRefs:
			case B_SIMPLE_DATA:
				SendFiles(message);
				return;
			case B_BLUETOOTH_SEND_PROGRESS:
				SendProgress(message);
				return;
			case B_BLUETOOTH_SEND_DONE:
				SendDone(message);
				return;
			case kNetwork:
				SwitchNetwork();
				return;
			case kMain:
				MainAction();
				return;
			case kDefaults:
				Reload(BTSV_RESET_DEFAULTS);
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
		delete fPanel;
		fPanel = NULL;
		delete fSender;
		fSender = NULL;
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

	void DeviceSelected()
	{
		int32 sel = fDevices->CurrentSelection();
		bool chosen = sel >= 0 && sel < fDeviceCount;
		const char* label = "Pair";
		if (fPairing)
			label = "Cancel";
		else if (chosen && fConnected[sel])
			label = "Disconnect";
		else if (chosen && fPaired[sel])
			label = "Connect";
		if (strcmp(fMain->Label(), label) != 0)
			fMain->SetLabel(label);
		bool on = fPower->Value() == B_CONTROL_ON;
		fMain->SetEnabled(on && (chosen || fPairing));
		fRemove->SetEnabled(on && chosen && fPaired[sel]);
		label = fSender != NULL ? "Stop sending"
			: "Send files" B_UTF8_ELLIPSIS;
		if (strcmp(fSend->Label(), label) != 0)
			fSend->SetLabel(label);
		fSend->SetEnabled(fSender != NULL || CanSend(sel));
		label = chosen && fNetwork[sel] ? "Stop internet" : "Use internet";
		if (strcmp(fInternet->Label(), label) != 0)
			fInternet->SetLabel(label);
		fInternet->SetEnabled(CanSend(sel));
		label = fDiscovering ? "Stop searching" : "Search";
		if (strcmp(fAdd->Label(), label) != 0)
			fAdd->SetLabel(label);
		fAdd->SetEnabled(on);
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
		snprintf(label, sizeof(label), "Search for %ld seconds",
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

	void AskPhones(uint32 what)
	{
		BMessage request(what);
		if (what == PHSV_SET_SETTINGS) {
			request.AddBool("folders",
				fPhoneFolders->Value() == B_CONTROL_ON);
		}
		BMessage reply;
		bool answered = BMessenger(PHSV_SIGNATURE_TYPE).SendMessage(&request,
			&reply, 2000000, 2000000) == B_OK;
		SetBox(fPhoneFolders, reply.GetBool("folders", false), answered);
	}

	// A controller or a headset takes no files.
	bool CanSend(int32 index)
	{
		return index >= 0 && index < fDeviceCount && fPaired[index]
			&& !fInput[index] && fPower->Value() == B_CONTROL_ON;
	}

	void ChooseFiles()
	{
		if (!CanSend(fDevices->CurrentSelection()))
			return;
		if (fPanel == NULL) {
			BMessenger me(this);
			BMessage chosen(kSendRefs);
			fPanel = new BFilePanel(B_OPEN_PANEL, &me, NULL, B_FILE_NODE, true,
				&chosen);
			fPanel->SetButtonLabel(B_DEFAULT_BUTTON, "Send");
		}
		fPanel->Show();
	}

	void SendFiles(BMessage* message)
	{
		int32 sel = fDevices->CurrentSelection();
		if (fSender != NULL || !message->HasRef("refs"))
			return;
		if (!CanSend(sel)) {
			ShowSendText("Pick a paired phone or computer first.");
			return;
		}
		snprintf(fSendTo, sizeof(fSendTo), "%s", DeviceName(fAddress[sel]));
		FileSender* sender = new FileSender(fAddress[sel], BMessenger(this));
		entry_ref ref;
		int32 files = 0;
		for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
			if (sender->AddFile(ref) == B_OK)
				files++;
		}
		if (files == 0 || sender->Start() != B_OK) {
			delete sender;
			ShowSendText("Only files can be sent, not folders.");
			return;
		}
		fSender = sender;
		char text[320];
		snprintf(text, sizeof(text), "Connecting to %s" B_UTF8_ELLIPSIS,
			fSendTo);
		ShowSendText(text);
		DeviceSelected();
	}

	void SendProgress(BMessage* message)
	{
		int64 sent = message->GetInt64("sent", 0);
		int64 size = message->GetInt64("size", 0);
		int32 count = message->GetInt32("count", 1);
		char place[32] = "";
		if (count > 1) {
			snprintf(place, sizeof(place), " (%d of %d)",
				(int)message->GetInt32("index", 0) + 1, (int)count);
		}
		char text[600];
		if (sent == 0) {
			snprintf(text, sizeof(text), "Accept \"%s\"%s on %s.",
				message->GetString("name", ""), place, fSendTo);
		} else {
			snprintf(text, sizeof(text), "Sending \"%s\"%s: %d%%",
				message->GetString("name", ""), place,
				(int)(size > 0 ? sent * 100 / size : 100));
		}
		ShowSendText(text);
	}

	void SendDone(BMessage* message)
	{
		delete fSender;
		fSender = NULL;
		int32 sent = message->GetInt32("sent", 0);
		char text[600];
		if (message->GetInt32("error", B_ERROR) == B_OK) {
			snprintf(text, sizeof(text), "Sent %d %s to %s.", (int)sent,
				sent == 1 ? "file" : "files", fSendTo);
		} else
			snprintf(text, sizeof(text), "%s", message->GetString("text", ""));
		ShowSendText(text);
		DeviceSelected();
	}

	// The status line shows this instead of the server's text for a while.
	void ShowSendText(const char* text)
	{
		fStatus->SetText(text);
		fSendTextUntil = system_time() + kSendTextStays;
	}

	void MainAction()
	{
		if (fPairing) {
			CancelPairing();
			return;
		}
		int32 sel = fDevices->CurrentSelection();
		if (sel < 0 || sel >= fDeviceCount)
			return;
		if (fConnected[sel])
			SendDevice(BTSV_DISCONNECT);
		else if (fPaired[sel])
			SendDevice(BTSV_CONNECT);
		else {
			// Pairing is unreliable while the radio is still searching.
			if (fDiscovering) {
				fInquiryDeadline = 0;
				Reload(BTSV_STOP_INQUIRY);
			}
			snprintf(fPairAddress, sizeof(fPairAddress), "%s", fAddress[sel]);
			fPairType = fType[sel];
			SendDevice(BTSV_PAIR);
		}
	}

	void SwitchNetwork()
	{
		int32 sel = fDevices->CurrentSelection();
		if (!CanSend(sel))
			return;
		BMessage request(BTSV_SET_NETWORK);
		request.AddString("address", fAddress[sel]);
		request.AddBool("on", !fNetwork[sel]);
		Apply(&request);
	}

	void CancelPairing()
	{
		BMessage cancel(BTSV_CANCEL_PAIR);
		bool prompted = fPromptAddress[0] != '\0';
		cancel.AddString("address", prompted ? fPromptAddress : fPairAddress);
		cancel.AddInt32("type", prompted ? fPromptType : fPairType);
		Apply(&cancel);
	}

	// The name the list shows for an address, or the address itself.
	const char* DeviceName(const char* address)
	{
		for (int32 i = 0; i < fDeviceCount; i++) {
			if (strcmp(fAddress[i], address) == 0 && fNames[i][0] != '\0')
				return fNames[i];
		}
		return address;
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
		if (fSender == NULL && system_time() >= fSendTextUntil)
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
			fPaired[i] = reply.FindBool("device_paired", i);
			fConnected[i] = reply.FindBool("device_connected", i);
			fInput[i] = reply.FindBool("device_input", i);
			fNetwork[i] = reply.FindBool("device_network", i);
			const char* deviceName = "";
			reply.FindString("device_name", i, &deviceName);
			snprintf(fNames[i], sizeof(fNames[i]), "%s",
				deviceName != NULL ? deviceName : "");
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
		if (!fSearched && fPower->Value() == B_CONTROL_ON) {
			fSearched = true;
			if (!fDiscovering)
				PostMessage(kAdd);
		}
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
				snprintf(text, sizeof(text), "Pair with %s?",
					DeviceName(fPromptAddress));
			} else {
				snprintf(text, sizeof(text),
					"Is %s showing the number %06u?",
					DeviceName(fPromptAddress), fPromptValue);
			}
			BAlert* alert = new BAlert("Pair", text, "Cancel", "Pair", NULL,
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
	DeviceList*		fDevices;
	BButton*		fAdd;
	BButton*		fRemove;
	BButton*		fMain;
	BButton*		fSend;
	BButton*		fInternet;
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
	BCheckBox*		fPhoneFolders;
	BCheckBox*		fConnectableBox;
	BCheckBox*		fPairableBox;
	BCheckBox*		fSecurity;
	BCheckBox*		fSspBox;
	BCheckBox*		fBredrBox;
	BCheckBox*		fLeBox;
	BCheckBox*		fAdvertisingBox;
	BCheckBox*		fSecureBox;
	BMessageRunner*	fPulse;
	BFilePanel*		fPanel;
	FileSender*		fSender;
	bigtime_t		fSendTextUntil;
	char			fSendTo[250] = "";
	char			fAddress[kDeviceCap][18];
	int32			fType[kDeviceCap];
	bool			fPaired[kDeviceCap];
	bool			fConnected[kDeviceCap];
	bool			fInput[kDeviceCap];
	bool			fNetwork[kDeviceCap];
	char			fNames[kDeviceCap][250];
	char			fPairAddress[18] = "";
	int32			fPairType = 0;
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
	bool			fSearched;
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
