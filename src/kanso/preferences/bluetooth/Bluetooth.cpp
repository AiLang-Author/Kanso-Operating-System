// Bluetooth preferences. The server owns the kernel management socket.
// These controls ask it to power the adapter, show it, and list what it hears.
#include <Application.h>
#include <Button.h>
#include <CheckBox.h>
#include <ListView.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include <bt_server.h>

#include <stdio.h>


namespace {

const uint32 kRefresh = 'refr';
const uint32 kPower = 'pwr ';
const uint32 kDiscover = 'disc';
const uint32 kPair = 'pair';
const uint32 kScan = 'scan';
const uint32 kStop = 'stop';
const uint32 kName = 'name';


void
ClearList(BListView* list)
{
	while (list->CountItems() > 0)
		delete list->RemoveItem((int32)0);
}


class BluetoothWindow : public BWindow {
public:
	BluetoothWindow()
		:
		BWindow(BRect(80, 60, 760, 560), "Bluetooth", B_TITLED_WINDOW,
			B_QUIT_ON_WINDOW_CLOSE | B_NOT_RESIZABLE),
		fPulse(NULL)
	{
		fStatus = new BStringView(BRect(12, 8, 660, 28), "status",
			"Bluetooth server is not running.");
		fName = new BTextControl(BRect(12, 36, 480, 60), "name",
			"Local name:", "", NULL);
		AddChild(fStatus);
		AddChild(fName);
		AddChild(new BButton(BRect(500, 36, 640, 64), "set-name", "Set name",
			new BMessage(kName)));
		fPower = new BCheckBox(BRect(12, 80, 280, 104), "power", "Powered",
			new BMessage(kPower));
		fDiscover = new BCheckBox(BRect(12, 108, 280, 132), "discover",
			"Discoverable", new BMessage(kDiscover));
		fPair = new BCheckBox(BRect(12, 136, 280, 160), "pair", "Pairable",
			new BMessage(kPair));
		AddChild(fPower);
		AddChild(fDiscover);
		AddChild(fPair);
		AddChild(new BButton(BRect(12, 176, 140, 204), "refresh", "Refresh",
			new BMessage(kRefresh)));
		AddChild(new BButton(BRect(152, 176, 280, 204), "scan", "Scan",
			new BMessage(kScan)));
		AddChild(new BButton(BRect(292, 176, 420, 204), "stop", "Stop",
			new BMessage(kStop)));
		AddChild(new BStringView(BRect(12, 216, 400, 236), "remote-label",
			"Remote devices"));
		fDevices = new BListView(BRect(12, 240, 660, 470), "devices");
		AddChild(fDevices);
	}

	void Show() override
	{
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
				Reload(BTSV_GET_STATE, NULL);
				return;
			case kPower:
				SendBool(BTSV_SET_POWERED, "powered",
					fPower->Value() == B_CONTROL_ON);
				return;
			case kDiscover:
				SendBool(BTSV_SET_DISCOVERABLE, "discoverable",
					fDiscover->Value() == B_CONTROL_ON);
				return;
			case kPair:
				SendBool(BTSV_SET_PAIRABLE, "pairable",
					fPair->Value() == B_CONTROL_ON);
				return;
			case kScan:
				Reload(BTSV_START_INQUIRY, NULL);
				return;
			case kStop:
				Reload(BTSV_STOP_INQUIRY, NULL);
				return;
			case kName:
			{
				BMessage request(BTSV_SET_NAME);
				request.AddString("name", fName->Text());
				Apply(&request);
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

private:
	void SendBool(uint32 what, const char* field, bool value)
	{
		BMessage request(what);
		request.AddBool(field, value);
		Apply(&request);
	}

	void Reload(uint32 what, BMessage* request)
	{
		BMessage owned(what);
		Apply(request != NULL ? request : &owned);
	}

	void Apply(BMessage* request)
	{
		BMessenger server(BTSV_SIGNATURE_TYPE);
		if (!server.IsValid()) {
			fStatus->SetText("Bluetooth server is not running.");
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
		const char* name = "";
		if (reply.FindString("name", &name) == B_OK && name != NULL
			&& name[0] != '\0')
			fName->SetText(name);
		bool powered = false;
		bool discoverable = false;
		bool pairable = false;
		reply.FindBool("powered", &powered);
		reply.FindBool("discoverable", &discoverable);
		reply.FindBool("pairable", &pairable);
		fPower->SetValue(powered ? B_CONTROL_ON : B_CONTROL_OFF);
		fDiscover->SetValue(discoverable ? B_CONTROL_ON : B_CONTROL_OFF);
		fPair->SetValue(pairable ? B_CONTROL_ON : B_CONTROL_OFF);
		ClearList(fDevices);
		const char* line = NULL;
		for (int32 i = 0; reply.FindString("device", i, &line) == B_OK; i++)
			fDevices->AddItem(new BStringItem(line));
		if (fDevices->CountItems() == 0)
			fDevices->AddItem(new BStringItem("(none)"));
	}

	BStringView*	fStatus;
	BTextControl*	fName;
	BCheckBox*		fPower;
	BCheckBox*		fDiscover;
	BCheckBox*		fPair;
	BListView*		fDevices;
	BMessageRunner*	fPulse;
};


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
