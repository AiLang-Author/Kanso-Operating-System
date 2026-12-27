// Printers preference: the printers and their jobs. Printers are found by
// the printer service (kanso-printers), so there is nothing to set up here.
// The lists read PrintStore. print_server does the work.
#include <Alert.h>
#include <Application.h>
#include <Box.h>
#include <Button.h>
#include <ControlLook.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <ListItem.h>
#include <ListView.h>
#include <MessageRunner.h>
#include <Messenger.h>
#include <ScrollView.h>
#include <String.h>
#include <Window.h>

#include <PrintStore.h>
#include <PrinterState.h>
#include <pr_server.h>

#include <stdio.h>
#include <string.h>


namespace {

const uint32 kMsgLook = 'Look';
const uint32 kMsgRemovePrinter = 'RemP';
const uint32 kMsgMakeDefaultPrinter = 'MDfP';
const uint32 kMsgPrinterSelected = 'PSel';
const uint32 kMsgCancelJob = 'CncJ';
const uint32 kMsgRestartJob = 'RstJ';
const uint32 kMsgJobSelected = 'JSel';
const uint32 kMsgPrintTestPage = 'PtPg';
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


status_t
AskServer(uint32 what, const char* printer, const char* job)
{
	BMessage message(what);
	message.AddString("printer_name", printer);
	if (job != NULL)
		message.AddString("job", job);
	BMessage reply;
	status_t status = BMessenger(PSRV_SIGNATURE_TYPE).SendMessage(&message,
		&reply, 5000000, 5000000);
	int32 error = B_ERROR;
	if (status == B_OK)
		reply.FindInt32("error", &error);
	return status != B_OK ? status : error;
}


bool
JobActive(const char* status)
{
	return status != NULL && (strcmp(status, PSRV_JOB_STATUS_WAITING) == 0
		|| strcmp(status, PSRV_JOB_STATUS_PROCESSING) == 0);
}


class PrinterItem : public BListItem {
public:
	PrinterItem(const char* name, const char* status, const char* detail,
		bool removable, bool active, int32 jobs, bool usable = true)
		:
		fName(name),
		fStatus(status),
		fDetail(detail),
		fRemovable(removable),
		fActive(active),
		fJobs(jobs),
		fUsable(usable)
	{
		if (!usable)
			fPending.SetTo("");
		else if (jobs <= 0)
			fPending.SetTo("Nothing to print");
		else if (jobs == 1)
			fPending.SetTo("1 job");
		else {
			char buf[32];
			snprintf(buf, sizeof(buf), "%d jobs", (int)jobs);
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

	bool Removable() const
	{
		return fRemovable;
	}

	// False for a printer that Kanso found but has no driver for.
	bool Usable() const
	{
		return fUsable;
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
		BPoint secondPt(bounds.left + 8.0, bounds.top + line * 2.0 + 2.0);
		BPoint thirdPt(bounds.left + 8.0, bounds.top + line * 3.0 + 2.0);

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
		float thirdRoom = bounds.right - 8.0 - thirdPt.x;
		if (fActive)
			thirdRoom -= markWidth + 12.0;
		if (thirdRoom < 8.0)
			thirdRoom = 8.0;
		BString status = fStatus;
		owner->TruncateString(&status, B_TRUNCATE_END,
			bounds.right - 8.0 - secondPt.x);
		owner->DrawString(status.String(), secondPt);
		BString detail = fDetail;
		owner->TruncateString(&detail, B_TRUNCATE_END, thirdRoom);
		owner->DrawString(detail.String(), thirdPt);
		if (fActive) {
			owner->DrawString("Default",
				BPoint(bounds.right - 8.0 - markWidth, thirdPt.y));
		}
	}

private:
	BString		fName;
	BString		fStatus;
	BString		fDetail;
	BString		fPending;
	bool		fRemovable;
	bool		fActive;
	int32		fJobs;
	bool		fUsable;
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


class PrintersWindow : public BWindow {
public:
	PrintersWindow()
		:
		BWindow(BRect(640, 36, 1240, 720), "Printers", B_TITLED_WINDOW,
			B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fStore(new PrintStore())
	{
		fKeepJob[0] = '\0';
		Build();
		fStore->EnsureDefault();
		Reload(NULL);
		PrinterState::Ask("look");
		BMessage refresh(kMsgRefresh);
		fRefresh = new BMessageRunner(BMessenger(this), &refresh, 2000000);
	}

	~PrintersWindow()
	{
		delete fRefresh;
		ClearList(fPrinters);
		ClearList(fJobs);
		delete fStore;
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kMsgLook:
				if (!PrinterState::Ask("look"))
					ShowError("The printing service is not running.");
				return;
			case kMsgRefresh:
			{
				// Only when something changed: a new list loses the place
				// the user scrolled to.
				BString now = Summary();
				if (now != fSummary)
					Reload(NULL);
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

		BButton* lookButton = new BButton("look", "Look for printers",
			new BMessage(kMsgLook));
		lookButton->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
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
			fPrinters, B_WILL_DRAW | B_FRAME_EVENTS,
			false, true, B_FANCY_BORDER);
		printerScroll->SetExplicitMinSize(
			BSize(fontSize * 32, fontSize * 10));

		BLayoutBuilder::Group<>(printersBox, B_HORIZONTAL, padding)
			.SetInsets(padding, padding * 2, padding, padding)
			.Add(printerScroll)
			.AddGroup(B_VERTICAL, padding / 2, 0.0f)
				.SetInsets(0)
				.Add(lookButton)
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
			fJobs, B_WILL_DRAW | B_FRAME_EVENTS,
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

	// Everything the lists show, to notice changes.
	BString Summary()
	{
		BMessage printers;
		fStore->ListPrinters(&printers);
		PrinterState state = PrinterState::Read();
		BString all;
		all << (int32)state.ready;
		for (const std::string& unusable : state.noDriver)
			all << "\n" << unusable.c_str();
		const char* name = NULL;
		for (int32 i = 0; printers.FindString("name", i, &name) == B_OK; i++) {
			bool active = false;
			const char* address = "";
			printers.FindBool("active", i, &active);
			printers.FindString("address", i, &address);
			all << "\n" << name << (int32)active;
			const ReadyPrinter* ready = state.Find(address);
			if (ready != NULL)
				all << StatusText(state, ready);
			BMessage jobs;
			fStore->ListJobs(name, &jobs);
			const char* job = NULL;
			for (int32 j = 0; jobs.FindString("job", j, &job) == B_OK; j++) {
				const char* status = "";
				jobs.FindString("status", j, &status);
				all << "\t" << job << status;
			}
		}
		return all;
	}

	static BString StatusText(const PrinterState& state,
		const ReadyPrinter* printer)
	{
		if (!state.ready)
			return "The printing service is starting" B_UTF8_ELLIPSIS;
		if (printer == NULL)
			return "Switched off or not connected";
		if (!printer->reason.empty())
			return printer->reason.c_str();
		if (printer->state == "printing")
			return "Printing" B_UTF8_ELLIPSIS;
		return printer->seen ? "Ready" : "Switched off or not connected";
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
		fRemove->SetEnabled(selected && printer->Removable()
			&& !printer->Active() && printer->Jobs() == 0);
		fMakeDefault->SetEnabled(selected && printer->Usable()
			&& !printer->Active());
		fPrintTestPage->SetEnabled(selected && printer->Usable());

		JobItem* job = SelectedJob();
		if (job != NULL) {
			fCancel->SetEnabled(true);
			fCancel->SetLabel(JobActive(job->Status())
				? "Cancel job" : "Remove job");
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
		const char* status = NULL;
		for (int32 i = 0; jobs.FindString("status", i, &status) == B_OK; i++) {
			if (JobActive(status))
				count++;
		}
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

		fSummary = Summary();
		PrinterState state = PrinterState::Read();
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
			const char* transport = "";
			const char* address = "";
			bool active = false;
			if (printers.FindString("name", i, &name) != B_OK)
				break;
			printers.FindString("transport", i, &transport);
			printers.FindString("address", i, &address);
			printers.FindBool("active", i, &active);
			BString status = "Ready";
			BString detail;
			if (strcmp(transport, "cups") == 0) {
				const ReadyPrinter* ready = state.Find(address);
				status = StatusText(state, ready);
				if (ready != NULL) {
					detail = ready->model.c_str();
					// CUPS adds this to every printer without a driver.
					detail.RemoveLast(" - IPP Everywhere");
					// Drivers name themselves after the model.
					int32 driver = detail.FindFirst(", using ");
					if (driver > 0)
						detail.Truncate(driver);
					if (!ready->place.empty())
						detail << ", " << ready->place.c_str();
				}
			} else if (strcmp(transport, "pdf") == 0)
				detail = "Saves in your Documents folder";
			else
				detail << "Keeps the pages in " << address;
			fPrinters->AddItem(new PrinterItem(name, status, detail,
				strcmp(transport, "file") == 0, active, JobCount(name)));
			if (savedPrinter[0] != '\0' && strcmp(savedPrinter, name) == 0)
				select = i;
		}
		for (const std::string& unusable : state.noDriver) {
			fPrinters->AddItem(new PrinterItem(unusable.c_str(),
				"Kanso has no driver for this printer yet",
				"It was found, but cannot print", false, false,
				0, false));
			if (strcmp(savedPrinter, unusable.c_str()) == 0)
				select = fPrinters->CountItems() - 1;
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
		status_t status = AskServer(PSRV_PRINT_TEST_PAGE,
			item->Name(), NULL);
		if (status != B_OK)
			ShowError("The test page could not be printed.");
		Reload(item->Name());
	}

	void CancelSelected()
	{
		PrinterItem* printer = SelectedPrinter();
		JobItem* job = SelectedJob();
		if (printer == NULL || job == NULL)
			return;
		status_t status = AskServer(PSRV_CANCEL_JOB,
			printer->Name(), job->File());
		if (status == B_BUSY)
			ShowError("The pages are still being prepared. Try again in a moment.");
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
		status_t status = AskServer(PSRV_RESTART_JOB,
			printer->Name(), job->File());
		if (status == B_BAD_VALUE)
			ShowError("Only a failed job can be restarted.");
		else if (status != B_OK)
			ShowError("That job could not be restarted.");
		Reload(printer->Name());
	}

	PrintStore*			fStore;
	BMessageRunner*		fRefresh;
	BString				fSummary;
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
			fWindow->PostMessage(kMsgLook);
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
