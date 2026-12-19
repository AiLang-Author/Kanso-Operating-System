// Printers preference. The window matches the Haiku preflet: a printers
// box, a jobs box, and the add dialog. The lists talk to PrintStore.
// The transport that works is "file".
#include <Alert.h>
#include <Application.h>
#include <Box.h>
#include <Button.h>
#include <ControlLook.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <ListItem.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <String.h>
#include <TextControl.h>
#include <Window.h>

#include <PrintStore.h>
#include <pr_server.h>

#include <stdio.h>
#include <string.h>


namespace {

const uint32 kMsgAddPrinter = 'AddP';
const uint32 kMsgAddPrinterClosed = 'APCl';
const uint32 kMsgRemovePrinter = 'RemP';
const uint32 kMsgMakeDefaultPrinter = 'MDfP';
const uint32 kMsgPrinterSelected = 'PSel';
const uint32 kMsgCancelJob = 'CncJ';
const uint32 kMsgRestartJob = 'RstJ';
const uint32 kMsgJobSelected = 'JSel';
const uint32 kMsgPrintTestPage = 'PtPg';
const uint32 kNameChanged = 'NmCh';
const uint32 kMsgRefresh = 'Rfrs';


void
ClearList(BListView* list)
{
	while (list->CountItems() > 0)
		delete list->RemoveItem((int32)0);
}


void
ShowError(const char* text)
{
	BAlert* alert = new BAlert("Printers", text, "OK", NULL, NULL,
		B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	alert->Go();
}


bool
PrinterNameOk(const char* name)
{
	if (name == NULL || name[0] == '\0' || name[0] == '.')
		return false;
	size_t length = strlen(name);
	if (length > 48)
		return false;
	for (size_t i = 0; i < length; i++) {
		unsigned char c = (unsigned char)name[i];
		bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
		bool digit = c >= '0' && c <= '9';
		if (letter || digit || c == ' ' || c == '_' || c == '-' || c == '.')
			continue;
		return false;
	}
	return true;
}


class PrinterItem : public BListItem {
public:
	PrinterItem(const char* name, const char* driver, const char* transport,
		const char* address, bool active, int32 jobs)
		:
		fName(name),
		fActive(active),
		fJobs(jobs)
	{
		fDriver.SetTo("Driver: ");
		fDriver.Append(driver != NULL ? driver : "");
		fTransport.SetTo("Transport: ");
		fTransport.Append(transport != NULL ? transport : "");
		if (address != NULL && address[0] != '\0') {
			fTransport.Append(" ");
			fTransport.Append(address);
		}
		if (jobs <= 0)
			fPending.SetTo("No pending jobs");
		else if (jobs == 1)
			fPending.SetTo("1 pending job");
		else {
			char buf[32];
			snprintf(buf, sizeof(buf), "%d pending jobs", (int)jobs);
			fPending.SetTo(buf);
		}
	}

	const char* Name() const
	{
		return fName.String();
	}

	bool Active() const
	{
		return fActive;
	}

	int32 Jobs() const
	{
		return fJobs;
	}

	void Update(BView* owner, const BFont* font) override
	{
		BListItem::Update(owner, font);
		font_height height;
		font->GetHeight(&height);
		SetHeight((height.ascent + height.descent + height.leading) * 3.0
			+ 8.0);
	}

	void DrawItem(BView* owner, BRect, bool) override
	{
		BListView* list = dynamic_cast<BListView*>(owner);
		if (list == NULL)
			return;
		int32 index = list->IndexOf(this);
		if (index < 0)
			return;

		BFont font;
		owner->GetFont(&font);
		font_height height;
		font.GetHeight(&height);
		float line = height.ascent + height.descent + height.leading;
		BRect bounds = list->ItemFrame(index);

		rgb_color color = owner->ViewColor();
		if (IsSelected())
			color = ui_color(B_LIST_SELECTED_BACKGROUND_COLOR);
		rgb_color oldLow = owner->LowColor();
		rgb_color oldHigh = owner->HighColor();
		owner->SetLowColor(color);
		owner->SetHighColor(color);
		owner->FillRect(bounds);
		owner->SetLowColor(oldLow);
		owner->SetHighColor(oldHigh);

		BPoint namePt(bounds.left + 8.0, bounds.top + line + 2.0);
		BPoint driverPt(bounds.left + 8.0, bounds.top + line * 2.0 + 2.0);
		BPoint transportPt(bounds.left + 8.0, bounds.top + line * 3.0 + 2.0);

		float pendingWidth = owner->StringWidth(fPending.String());
		float nameRoom = bounds.right - 8.0 - pendingWidth - 12.0 - namePt.x;
		if (nameRoom < 8.0)
			nameRoom = 8.0;
		BString name = fName;
		owner->SetFont(be_bold_font);
		owner->TruncateString(&name, B_TRUNCATE_MIDDLE, nameRoom);
		owner->DrawString(name.String(), namePt);
		owner->SetFont(&font);
		owner->DrawString(fPending.String(),
			BPoint(bounds.right - 8.0 - pendingWidth, namePt.y));

		float markWidth = fActive ? owner->StringWidth("Default") : 0.0;
		float transportRoom = bounds.right - 8.0 - transportPt.x;
		if (fActive)
			transportRoom -= markWidth + 12.0;
		if (transportRoom < 8.0)
			transportRoom = 8.0;
		BString driver = fDriver;
		owner->TruncateString(&driver, B_TRUNCATE_END,
			bounds.right - 8.0 - driverPt.x);
		owner->DrawString(driver.String(), driverPt);
		BString transport = fTransport;
		owner->TruncateString(&transport, B_TRUNCATE_BEGINNING, transportRoom);
		owner->DrawString(transport.String(), transportPt);
		if (fActive) {
			owner->DrawString("Default",
				BPoint(bounds.right - 8.0 - markWidth, transportPt.y));
		}
	}

private:
	BString		fName;
	BString		fDriver;
	BString		fTransport;
	BString		fPending;
	bool		fActive;
	int32		fJobs;
};


class JobItem : public BListItem {
public:
	JobItem(const char* file, const char* description, const char* status,
		int32 pages, int64 size)
		:
		fFile(file),
		fStatus(status != NULL ? status : "")
	{
		if (description != NULL && description[0] != '\0')
			fTitle = description;
		else
			fTitle = fFile;
		if (pages < 0)
			fPages = "??? pages";
		else if (pages == 1)
			fPages = "1 page";
		else {
			char buf[32];
			snprintf(buf, sizeof(buf), "%d pages", (int)pages);
			fPages = buf;
		}
		if (size >= 0) {
			char buf[32];
			snprintf(buf, sizeof(buf), "%.2f KB", (double)size / 1024.0);
			fSize = buf;
		}
	}

	const char* File() const
	{
		return fFile.String();
	}

	const char* Status() const
	{
		return fStatus.String();
	}

	void Update(BView* owner, const BFont* font) override
	{
		BListItem::Update(owner, font);
		font_height height;
		font->GetHeight(&height);
		SetHeight((height.ascent + height.descent + height.leading) * 2.0
			+ 8.0);
	}

	void DrawItem(BView* owner, BRect, bool) override
	{
		BListView* list = dynamic_cast<BListView*>(owner);
		if (list == NULL)
			return;
		int32 index = list->IndexOf(this);
		if (index < 0)
			return;

		BFont font;
		owner->GetFont(&font);
		font_height height;
		font.GetHeight(&height);
		float line = height.ascent + height.descent + height.leading;
		BRect bounds = list->ItemFrame(index);

		rgb_color color = owner->ViewColor();
		if (IsSelected())
			color = ui_color(B_LIST_SELECTED_BACKGROUND_COLOR);
		rgb_color oldLow = owner->LowColor();
		rgb_color oldHigh = owner->HighColor();
		owner->SetLowColor(color);
		owner->SetHighColor(color);
		owner->FillRect(bounds);
		owner->SetLowColor(oldLow);
		owner->SetHighColor(oldHigh);

		BPoint namePt(bounds.left + 8.0, bounds.top + line + 2.0);
		BPoint statusPt(bounds.left + 8.0, bounds.top + line * 2.0 + 2.0);
		float pageWidth = owner->StringWidth(fPages.String());
		float sizeWidth = owner->StringWidth(fSize.String());
		float rightWidth = pageWidth > sizeWidth ? pageWidth : sizeWidth;
		float room = bounds.right - 8.0 - rightWidth - 16.0 - namePt.x;
		if (room < 8.0)
			room = 8.0;
		BString title = fTitle;
		BString status = fStatus;
		owner->TruncateString(&title, B_TRUNCATE_MIDDLE, room);
		owner->TruncateString(&status, B_TRUNCATE_MIDDLE, room);
		owner->DrawString(title.String(), namePt);
		owner->DrawString(status.String(), statusPt);
		owner->DrawString(fPages.String(),
			BPoint(bounds.right - 8.0 - pageWidth, namePt.y));
		owner->DrawString(fSize.String(),
			BPoint(bounds.right - 8.0 - sizeWidth, statusPt.y));
	}

private:
	BString		fFile;
	BString		fTitle;
	BString		fStatus;
	BString		fPages;
	BString		fSize;
};


class PrintersWindow;


class AddPrinterWindow : public BWindow {
public:
	AddPrinterWindow(BWindow* parent, PrintStore* store, const char* address)
		:
		BWindow(BRect(78, 71, 520, 340), "Add printer",
			B_TITLED_WINDOW_LOOK, B_MODAL_APP_WINDOW_FEEL,
			B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
		fParent(parent),
		fStore(store)
	{
		fName = new BTextControl("printer_name", "Printer name:", "", NULL);
		fName->SetFont(be_bold_font);
		fName->SetAlignment(B_ALIGN_RIGHT, B_ALIGN_LEFT);
		fName->SetModificationMessage(new BMessage(kNameChanged));

		BPopUpMenu* typeMenu = new BPopUpMenu("<pick one>");
		BMenuItem* preview = new BMenuItem("Preview", NULL);
		preview->SetMarked(true);
		typeMenu->AddItem(preview);
		BMenuField* typeField = new BMenuField("drivers_list",
			"Printer type:", typeMenu);
		typeField->SetAlignment(B_ALIGN_RIGHT);

		BPopUpMenu* transportMenu = new BPopUpMenu("<pick one>");
		BMenuItem* fileItem = new BMenuItem("file", NULL);
		fileItem->SetMarked(true);
		transportMenu->AddItem(fileItem);
		BMenuField* transportField = new BMenuField("transports_list",
			"Connected to:", transportMenu);
		transportField->SetAlignment(B_ALIGN_RIGHT);

		fAddress = new BTextControl("address", "Folder:",
			address != NULL ? address : "", NULL);
		fAddress->SetAlignment(B_ALIGN_RIGHT, B_ALIGN_LEFT);
		fAddress->SetModificationMessage(new BMessage(kNameChanged));

		fOk = new BButton(NULL, "Add", new BMessage((uint32)B_OK));
		BButton* cancel = new BButton(NULL, "Cancel", new BMessage(B_CANCEL));

		BLayoutBuilder::Grid<>(this, B_USE_ITEM_SPACING, B_USE_ITEM_SPACING)
			.Add(fName->CreateLabelLayoutItem(), 0, 0)
			.Add(fName->CreateTextViewLayoutItem(), 1, 0)
			.Add(typeField->CreateLabelLayoutItem(), 0, 1)
			.Add(typeField->CreateMenuBarLayoutItem(), 1, 1)
			.Add(transportField->CreateLabelLayoutItem(), 0, 2)
			.Add(transportField->CreateMenuBarLayoutItem(), 1, 2)
			.Add(fAddress->CreateLabelLayoutItem(), 0, 3)
			.Add(fAddress->CreateTextViewLayoutItem(), 1, 3)
			.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING, 0, 4, 2)
				.AddGlue()
				.Add(cancel)
				.Add(fOk)
			.End()
			.SetInsets(B_USE_WINDOW_SPACING, B_USE_WINDOW_SPACING,
				B_USE_WINDOW_SPACING, B_USE_WINDOW_SPACING);

		AddShortcut('W', B_COMMAND_KEY, new BMessage(B_QUIT_REQUESTED));
		SetDefaultButton(fOk);
		fOk->MakeDefault(true);
		fName->MakeFocus(true);
		UpdateAdd();
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case B_OK:
				Add();
				return;
			case B_CANCEL:
				PostMessage(B_QUIT_REQUESTED);
				return;
			case kNameChanged:
				UpdateAdd();
				return;
			default:
				BWindow::MessageReceived(message);
				return;
		}
	}

	bool QuitRequested() override
	{
		fParent->PostMessage(kMsgAddPrinterClosed);
		return true;
	}

private:
	void UpdateAdd()
	{
		const char* address = fAddress->Text();
		bool addressOk = address != NULL && address[0] == '/'
			&& strlen(address) < 1000;
		fOk->SetEnabled(PrinterNameOk(fName->Text()) && addressOk);
	}

	void Add()
	{
		status_t status = fStore->AddPrinter(fName->Text(), "file",
			fAddress->Text());
		if (status == B_FILE_EXISTS) {
			ShowError("A printer with that name already exists.");
			return;
		}
		if (status == B_BAD_VALUE) {
			ShowError("Use a plain name and a folder that starts with /.");
			return;
		}
		if (status != B_OK) {
			ShowError("The printer could not be added.");
			return;
		}
		BMessage refresh(kMsgRefresh);
		refresh.AddString("printer", fName->Text());
		fParent->PostMessage(&refresh);
		PostMessage(B_QUIT_REQUESTED);
	}

	BWindow*		fParent;
	PrintStore*		fStore;
	BTextControl*	fName;
	BTextControl*	fAddress;
	BButton*		fOk;
};


class PrintersWindow : public BWindow {
public:
	PrintersWindow()
		:
		BWindow(BRect(640, 36, 1240, 720), "Printers", B_TITLED_WINDOW,
			B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fStore(new PrintStore()),
		fAdd(NULL)
	{
		fKeepJob[0] = '\0';
		Build();
		fStore->EnsureDefault();
		Reload(NULL);
	}

	~PrintersWindow()
	{
		ClearList(fPrinters);
		ClearList(fJobs);
		delete fStore;
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kMsgAddPrinter:
				OpenAdd();
				return;
			case kMsgAddPrinterClosed:
				fAdd = NULL;
				return;
			case kMsgRefresh:
			{
				const char* printer = NULL;
				message->FindString("printer", &printer);
				Reload(printer);
				return;
			}
			case kMsgRemovePrinter:
				RemoveSelected();
				return;
			case kMsgMakeDefaultPrinter:
				ActivateSelected();
				return;
			case kMsgPrintTestPage:
				PrintSelectedTestPage();
				return;
			case kMsgCancelJob:
				CancelSelected();
				return;
			case kMsgRestartJob:
				RestartSelected();
				return;
			case kMsgPrinterSelected:
				OnPrinterSelected();
				return;
			case kMsgJobSelected:
				UpdateButtons();
				return;
			default:
				BWindow::MessageReceived(message);
				return;
		}
	}

	bool QuitRequested() override
	{
		if (fAdd != NULL)
			fAdd->PostMessage(B_QUIT_REQUESTED);
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

private:
	void Build()
	{
		float padding = be_control_look->DefaultItemSpacing();
		float fontSize = be_plain_font->Size();

		BBox* printersBox = new BBox("printersBox");
		printersBox->SetFont(be_bold_font);
		printersBox->SetLabel("Printers");

		BButton* addButton = new BButton("add", "Add" B_UTF8_ELLIPSIS,
			new BMessage(kMsgAddPrinter));
		addButton->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fRemove = new BButton("remove", "Remove",
			new BMessage(kMsgRemovePrinter));
		fRemove->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fMakeDefault = new BButton("default", "Make default",
			new BMessage(kMsgMakeDefaultPrinter));
		fMakeDefault->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fPrintTestPage = new BButton("print_test_page", "Print test page",
			new BMessage(kMsgPrintTestPage));
		fPrintTestPage->SetExplicitMaxSize(
			BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fRemove->SetEnabled(false);
		fMakeDefault->SetEnabled(false);
		fPrintTestPage->SetEnabled(false);

		fPrinters = new BListView("printers", B_SINGLE_SELECTION_LIST,
			B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE
				| B_FULL_UPDATE_ON_RESIZE);
		fPrinters->SetSelectionMessage(new BMessage(kMsgPrinterSelected));
		fPrinters->SetInvocationMessage(new BMessage(kMsgMakeDefaultPrinter));
		fPrinters->SetTarget(this);
		BScrollView* printerScroll = new BScrollView("printer_scroller",
			fPrinters, B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS,
			false, true, B_FANCY_BORDER);
		printerScroll->SetExplicitMinSize(
			BSize(fontSize * 32, fontSize * 10));

		BLayoutBuilder::Group<>(printersBox, B_HORIZONTAL, padding)
			.SetInsets(padding, padding * 2, padding, padding)
			.Add(printerScroll)
			.AddGroup(B_VERTICAL, padding / 2, 0.0f)
				.SetInsets(0)
				.Add(addButton)
				.Add(fRemove)
				.Add(fMakeDefault)
				.Add(fPrintTestPage)
				.AddGlue();

		fJobsBox = new BBox("jobsBox");
		fJobsBox->SetFont(be_bold_font);
		fJobsBox->SetLabel("Print jobs: No printer selected");

		fCancel = new BButton("cancel", "Cancel job",
			new BMessage(kMsgCancelJob));
		fCancel->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fRestart = new BButton("restart", "Restart job",
			new BMessage(kMsgRestartJob));
		fRestart->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fCancel->SetEnabled(false);
		fRestart->SetEnabled(false);

		fJobs = new BListView("jobs_list", B_SINGLE_SELECTION_LIST,
			B_WILL_DRAW | B_FRAME_EVENTS | B_NAVIGABLE
				| B_FULL_UPDATE_ON_RESIZE);
		fJobs->SetSelectionMessage(new BMessage(kMsgJobSelected));
		fJobs->SetTarget(this);
		BScrollView* jobScroll = new BScrollView("jobs_scroller",
			fJobs, B_FOLLOW_ALL, B_WILL_DRAW | B_FRAME_EVENTS,
			false, true, B_FANCY_BORDER);
		jobScroll->SetExplicitMinSize(BSize(fontSize * 32, fontSize * 8));

		BLayoutBuilder::Group<>(fJobsBox, B_HORIZONTAL, padding)
			.SetInsets(padding, padding * 2, padding, padding)
			.Add(jobScroll)
			.AddGroup(B_VERTICAL, padding / 2, 0.0f)
				.SetInsets(0)
				.Add(fCancel)
				.Add(fRestart)
				.AddGlue();

		BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
			.SetInsets(B_USE_WINDOW_SPACING)
			.Add(printersBox)
			.AddStrut(B_USE_DEFAULT_SPACING)
			.Add(fJobsBox);

		Layout(true);
		if (fPrintTestPage->Bounds().Width() > fRestart->Bounds().Width()) {
			fRestart->SetExplicitMinSize(BSize(
				fPrintTestPage->Bounds().Width(), B_SIZE_UNSET));
		} else {
			fPrintTestPage->SetExplicitMinSize(BSize(
				fRestart->Bounds().Width(), B_SIZE_UNSET));
		}
	}

	PrinterItem* SelectedPrinter() const
	{
		return dynamic_cast<PrinterItem*>(
			fPrinters->ItemAt(fPrinters->CurrentSelection()));
	}

	JobItem* SelectedJob() const
	{
		return dynamic_cast<JobItem*>(
			fJobs->ItemAt(fJobs->CurrentSelection()));
	}

	void OpenAdd()
	{
		if (fAdd != NULL) {
			fAdd->Activate();
			return;
		}
		char address[1024];
		address[0] = '\0';
		fStore->DefaultAddress(address, sizeof(address));
		fAdd = new AddPrinterWindow(this, fStore, address);
		fAdd->Show();
	}

	void OnPrinterSelected()
	{
		PrinterItem* item = SelectedPrinter();
		if (item != NULL) {
			char label[96];
			snprintf(label, sizeof(label), "Print jobs for %s", item->Name());
			fJobsBox->SetLabel(label);
		} else {
			fJobsBox->SetLabel("Print jobs: No printer selected");
		}
		FillJobs();
		UpdateButtons();
	}

	void FillJobs()
	{
		char saved[256];
		saved[0] = '\0';
		if (fKeepJob[0] != '\0')
			snprintf(saved, sizeof(saved), "%s", fKeepJob);
		fKeepJob[0] = '\0';

		ClearList(fJobs);
		PrinterItem* printer = SelectedPrinter();
		if (printer == NULL)
			return;
		BMessage jobs;
		if (fStore->ListJobs(printer->Name(), &jobs) != B_OK)
			return;
		int32 select = -1;
		for (int32 i = 0; ; i++) {
			const char* file = NULL;
			const char* status = NULL;
			const char* description = NULL;
			int32 pages = -1;
			int64 size = -1;
			if (jobs.FindString("job", i, &file) != B_OK)
				break;
			jobs.FindString("status", i, &status);
			jobs.FindString("description", i, &description);
			jobs.FindInt32("pages", i, &pages);
			jobs.FindInt64("size", i, &size);
			fJobs->AddItem(new JobItem(file, description, status, pages,
				size));
			if (saved[0] != '\0' && strcmp(saved, file) == 0)
				select = i;
		}
		if (select >= 0)
			fJobs->Select(select);
	}

	void UpdateButtons()
	{
		PrinterItem* printer = SelectedPrinter();
		bool selected = printer != NULL;
		fRemove->SetEnabled(selected && !printer->Active()
			&& printer->Jobs() == 0);
		fMakeDefault->SetEnabled(selected && !printer->Active());
		fPrintTestPage->SetEnabled(selected);

		JobItem* job = SelectedJob();
		if (job != NULL) {
			fCancel->SetEnabled(
				strcmp(job->Status(), PSRV_JOB_STATUS_PROCESSING) != 0);
			fRestart->SetEnabled(
				strcmp(job->Status(), PSRV_JOB_STATUS_FAILED) == 0);
		} else {
			fCancel->SetEnabled(false);
			fRestart->SetEnabled(false);
		}
	}

	int32 JobCount(const char* name)
	{
		BMessage jobs;
		if (fStore->ListJobs(name, &jobs) != B_OK)
			return 0;
		int32 count = 0;
		const char* file = NULL;
		while (jobs.FindString("job", count, &file) == B_OK)
			count++;
		return count;
	}

	void Reload(const char* prefer)
	{
		char savedPrinter[64];
		savedPrinter[0] = '\0';
		fKeepJob[0] = '\0';
		PrinterItem* current = SelectedPrinter();
		JobItem* currentJob = SelectedJob();
		if (prefer != NULL && prefer[0] != '\0')
			snprintf(savedPrinter, sizeof(savedPrinter), "%s", prefer);
		else if (current != NULL)
			snprintf(savedPrinter, sizeof(savedPrinter), "%s", current->Name());
		if (currentJob != NULL) {
			snprintf(fKeepJob, sizeof(fKeepJob), "%s", currentJob->File());
		}

		ClearList(fPrinters);
		BMessage printers;
		if (fStore->ListPrinters(&printers) != B_OK) {
			fKeepJob[0] = '\0';
			fJobsBox->SetLabel("Print jobs: No printer selected");
			ClearList(fJobs);
			UpdateButtons();
			return;
		}
		int32 select = -1;
		for (int32 i = 0; ; i++) {
			const char* name = NULL;
			const char* driver = NULL;
			const char* transport = NULL;
			const char* address = NULL;
			bool active = false;
			if (printers.FindString("name", i, &name) != B_OK)
				break;
			printers.FindString("driver", i, &driver);
			printers.FindString("transport", i, &transport);
			printers.FindString("address", i, &address);
			printers.FindBool("active", i, &active);
			fPrinters->AddItem(new PrinterItem(name, driver, transport,
				address, active, JobCount(name)));
			if (savedPrinter[0] != '\0' && strcmp(savedPrinter, name) == 0)
				select = i;
		}
		if (select >= 0)
			fPrinters->Select(select);
		else {
			fKeepJob[0] = '\0';
			fJobsBox->SetLabel("Print jobs: No printer selected");
			ClearList(fJobs);
			UpdateButtons();
		}
	}

	void RemoveSelected()
	{
		PrinterItem* item = SelectedPrinter();
		if (item == NULL)
			return;
		if (item->Active()) {
			ShowError("The active printer stays.");
			return;
		}
		if (item->Jobs() != 0) {
			ShowError("That printer still has jobs.");
			return;
		}
		status_t status = fStore->RemovePrinter(item->Name());
		if (status == B_NOT_ALLOWED)
			ShowError("The active printer stays.");
		else if (status == B_BUSY)
			ShowError("That printer still has jobs.");
		else if (status != B_OK)
			ShowError("That printer could not be removed.");
		Reload(NULL);
	}

	void ActivateSelected()
	{
		PrinterItem* item = SelectedPrinter();
		if (item == NULL || item->Active())
			return;
		status_t status = fStore->SetActive(item->Name());
		if (status != B_OK)
			ShowError("That printer could not be made the default.");
		Reload(item->Name());
	}

	void PrintSelectedTestPage()
	{
		PrinterItem* item = SelectedPrinter();
		if (item == NULL)
			return;
		status_t status = fStore->PrintTestPage(item->Name());
		if (status != B_OK)
			ShowError("The test page could not be spooled.");
		Reload(item->Name());
	}

	void CancelSelected()
	{
		PrinterItem* printer = SelectedPrinter();
		JobItem* job = SelectedJob();
		if (printer == NULL || job == NULL)
			return;
		status_t status = fStore->CancelJob(printer->Name(), job->File());
		if (status == B_BUSY)
			ShowError("That job is still processing.");
		else if (status != B_OK)
			ShowError("That job could not be canceled.");
		Reload(printer->Name());
	}

	void RestartSelected()
	{
		PrinterItem* printer = SelectedPrinter();
		JobItem* job = SelectedJob();
		if (printer == NULL || job == NULL)
			return;
		status_t status = fStore->RestartJob(printer->Name(), job->File());
		if (status == B_BAD_VALUE)
			ShowError("Only a failed job can be restarted.");
		else if (status != B_OK)
			ShowError("That job could not be restarted.");
		Reload(printer->Name());
	}

	PrintStore*			fStore;
	BWindow*			fAdd;
	BBox*				fJobsBox;
	BListView*			fPrinters;
	BListView*			fJobs;
	BButton*			fRemove;
	BButton*			fMakeDefault;
	BButton*			fPrintTestPage;
	BButton*			fCancel;
	BButton*			fRestart;
	char				fKeepJob[256];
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
			fWindow->PostMessage(kMsgAddPrinter);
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
