// Printers. Lists the session printers and their spool jobs, and adds a
// file-transport printer. The print server is a separate process.
#include <Application.h>
#include <Button.h>
#include <ListView.h>
#include <Messenger.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include <PrintStore.h>
#include <pr_server.h>

#include <stdio.h>
#include <string.h>


namespace {

const uint32 kAdd = 'add ';
const uint32 kRemove = 'rem ';
const uint32 kMakeActive = 'act ';
const uint32 kRefresh = 'refr';
const uint32 kSelect = 'sel ';
const uint32 kAddOk = 'adok';
const uint32 kAddClosed = 'adcl';

void
ClearList(BListView* list)
{
	while (list->CountItems() > 0)
		delete list->RemoveItem((int32)0);
}


class PrintersWindow;

class AddPrinterWindow : public BWindow {
public:
	AddPrinterWindow(BWindow* parent, PrintStore* store)
		:
		BWindow(BRect(200, 160, 640, 330), "Add printer", B_TITLED_WINDOW,
			B_NOT_RESIZABLE | B_CLOSE_ON_ESCAPE),
		fParent(parent),
		fStore(store)
	{
		fName = new BTextControl(BRect(12, 16, 420, 40), "name", "Name:",
			"", NULL);
		char address[1024];
		address[0] = '\0';
		fStore->DefaultAddress(address, sizeof(address));
		fAddress = new BTextControl(BRect(12, 52, 420, 76), "address",
			"Folder:", address, NULL);
		AddChild(fName);
		AddChild(fAddress);
		AddChild(new BButton(BRect(12, 100, 140, 128), "add", "Add",
			new BMessage(kAddOk)));
		fName->MakeFocus(true);
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what != kAddOk) {
			BWindow::MessageReceived(message);
			return;
		}
		status_t status = fStore->AddPrinter(fName->Text(), "file",
			fAddress->Text());
		BMessage refresh(kRefresh);
		if (status != B_OK && status != B_FILE_EXISTS)
			refresh.AddInt32("error", status);
		fParent->PostMessage(&refresh);
		PostMessage(B_QUIT_REQUESTED);
	}

	bool QuitRequested() override
	{
		fParent->PostMessage(kAddClosed);
		return true;
	}

private:
	BWindow*		fParent;
	PrintStore*		fStore;
	BTextControl*	fName;
	BTextControl*	fAddress;
};


class PrintersWindow : public BWindow {
public:
	PrintersWindow()
		:
		BWindow(BRect(80, 60, 760, 520), "Printers", B_TITLED_WINDOW,
			B_QUIT_ON_WINDOW_CLOSE | B_NOT_RESIZABLE),
		fStore(new PrintStore()),
		fAdd(NULL)
	{
		fStatus = new BStringView(BRect(12, 8, 660, 28), "status", "");
		AddChild(fStatus);
		AddChild(new BStringView(BRect(12, 36, 320, 54), "plabel",
			"Printers"));
		AddChild(new BStringView(BRect(340, 36, 660, 54), "jlabel", "Jobs"));
		fPrinters = new BListView(BRect(12, 58, 320, 360), "printers");
		fPrinters->SetSelectionMessage(new BMessage(kSelect));
		AddChild(fPrinters);
		fJobs = new BListView(BRect(340, 58, 660, 360), "jobs");
		AddChild(fJobs);
		AddChild(new BButton(BRect(12, 376, 110, 404), "add", "Add",
			new BMessage(kAdd)));
		AddChild(new BButton(BRect(120, 376, 230, 404), "remove", "Remove",
			new BMessage(kRemove)));
		AddChild(new BButton(BRect(240, 376, 370, 404), "active",
			"Make active", new BMessage(kMakeActive)));
		AddChild(new BButton(BRect(380, 376, 490, 404), "refresh", "Refresh",
			new BMessage(kRefresh)));
		fStore->EnsureDefault();
		Reload(B_OK);
	}

	~PrintersWindow()
	{
		delete fStore;
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kAdd:
				OpenAdd();
				return;
			case kAddClosed:
				fAdd = NULL;
				return;
			case kRemove:
				RemoveSelected();
				return;
			case kMakeActive:
				ActivateSelected();
				return;
			case kSelect:
				ReloadJobs();
				return;
			case kRefresh:
			{
				int32 error = B_OK;
				message->FindInt32("error", &error);
				Reload(error);
				return;
			}
			default:
				BWindow::MessageReceived(message);
				return;
		}
	}

	bool QuitRequested() override
	{
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

private:
	const char* SelectedPrinter()
	{
		int32 index = fPrinters->CurrentSelection();
		if (index < 0)
			return NULL;
		BStringItem* item = (BStringItem*)fPrinters->ItemAt(index);
		if (item == NULL)
			return NULL;
		return item->Text();
	}

	void OpenAdd()
	{
		if (fAdd != NULL) {
			fAdd->Activate();
			return;
		}
		fAdd = new AddPrinterWindow(this, fStore);
		fAdd->Show();
	}

	void RemoveSelected()
	{
		const char* name = SelectedPrinter();
		if (name == NULL) {
			fStatus->SetText("Select a printer.");
			return;
		}
		char active[64];
		if (fStore->ActivePrinter(active, sizeof(active)) == B_OK
			&& strcmp(active, name) == 0) {
			fStatus->SetText("The active printer stays.");
			return;
		}
		status_t status = fStore->RemovePrinter(name);
		Reload(status);
	}

	void ActivateSelected()
	{
		const char* name = SelectedPrinter();
		if (name == NULL) {
			fStatus->SetText("Select a printer.");
			return;
		}
		Reload(fStore->SetActive(name));
	}

	void ReloadJobs()
	{
		ClearList(fJobs);
		const char* name = SelectedPrinter();
		if (name == NULL)
			return;
		BMessage jobs;
		if (fStore->ListJobs(name, &jobs) != B_OK)
			return;
		for (int32 i = 0; ; i++) {
			const char* job = NULL;
			const char* status = NULL;
			int32 pages = -1;
			if (jobs.FindString("job", i, &job) != B_OK)
				break;
			jobs.FindString("status", i, &status);
			jobs.FindInt32("pages", i, &pages);
			char label[180];
			snprintf(label, sizeof(label), "%s  %s  %d", job,
				status != NULL ? status : "", (int)pages);
			fJobs->AddItem(new BStringItem(label));
		}
	}

	void Reload(status_t error)
	{
		char selected[64];
		selected[0] = '\0';
		const char* current = SelectedPrinter();
		if (current != NULL)
			snprintf(selected, sizeof(selected), "%s", current);
		ClearList(fPrinters);
		BMessage printers;
		fStore->ListPrinters(&printers);
		int32 select = -1;
		char activeName[64];
		activeName[0] = '\0';
		for (int32 i = 0; ; i++) {
			const char* name = NULL;
			bool active = false;
			if (printers.FindString("name", i, &name) != B_OK)
				break;
			printers.FindBool("active", i, &active);
			fPrinters->AddItem(new BStringItem(name));
			if (active)
				snprintf(activeName, sizeof(activeName), "%s", name);
			if (selected[0] != '\0' && strcmp(selected, name) == 0)
				select = i;
			else if (select < 0 && active)
				select = i;
		}
		if (select >= 0)
			fPrinters->Select(select);

		BMessenger server(PSRV_SIGNATURE_TYPE);
		const char* serverText = server.IsValid()
			? "Print server is running."
			: "Print server is not running.";
		char line[160];
		if (error == B_OK) {
			snprintf(line, sizeof(line), "%s Active: %s", serverText,
				activeName[0] != '\0' ? activeName : "none");
		} else if (error == B_NOT_ALLOWED) {
			snprintf(line, sizeof(line), "The active printer stays.");
		} else if (error == B_BUSY) {
			snprintf(line, sizeof(line), "That printer still has jobs.");
		} else if (error == B_BAD_VALUE) {
			snprintf(line, sizeof(line),
				"Use a plain name and a folder path.");
		} else {
			snprintf(line, sizeof(line), "%s (%d)", serverText, (int)error);
		}
		fStatus->SetText(line);
		ReloadJobs();
	}

	PrintStore*		fStore;
	BWindow*		fAdd;
	BStringView*	fStatus;
	BListView*		fPrinters;
	BListView*		fJobs;
};


class PrintersApp : public BApplication {
public:
	PrintersApp()
		:
		BApplication("application/x-vnd.Be-PRNT"),
		fWindow(NULL)
	{
	}

	void ReadyToRun() override
	{
		fWindow = new PrintersWindow();
		fWindow->Show();
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what == PRINTERS_ADD_PRINTER && fWindow != NULL) {
			fWindow->PostMessage(kAdd);
			return;
		}
		BApplication::MessageReceived(message);
	}

private:
	PrintersWindow*	fWindow;
};

}  // namespace


int
main()
{
	PrintersApp app;
	app.Run();
	return 0;
}
