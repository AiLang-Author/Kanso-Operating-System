#include "PrintDialogs.h"

#include "PrintServerApp.h"

#include <Button.h>
#include <CheckBox.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <PopUpMenu.h>
#include <RadioButton.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>

#include <PrintStore.h>
#include <PrinterState.h>
#include <pr_server.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

const uint32 kSetupOk = 'ok  ';
const uint32 kSetupCancel = 'can ';
const uint32 kPrinterChosen = 'prch';
const uint32 kPagesChanged = 'pgch';
const uint32 kPageTyped = 'pgty';
const uint32 kRefresh = 'rfsh';
const int32 kAllPages = 9999;

int32
PageNumber(const char* text, int32 fallback)
{
	if (text == NULL || text[0] == '\0')
		return fallback;
	char* end = NULL;
	long value = strtol(text, &end, 10);
	if (end == text || value < 1 || value > 9999)
		return fallback;
	return (int32)value;
}

}  // namespace


SetupWindow::SetupWindow(PrintServerApp* app, PrintStore* store, bool job,
	const BMessage& seed, const BMessenger& replyTo)
	:
	BWindow(BRect(180, 140, 560, 340), job ? "Print" : "Page setup",
		B_TITLED_WINDOW, B_NOT_RESIZABLE | B_NOT_ZOOMABLE
			| B_CLOSE_ON_ESCAPE | B_AUTO_UPDATE_SIZE_LIMITS),
	fApp(app),
	fStore(store),
	fJob(job),
	fReplied(false),
	fReplyTo(replyTo),
	fPaper(new BPopUpMenu("Paper")),
	fOrientation(new BPopUpMenu("Orientation")),
	fPrinter(NULL),
	fStatus(NULL),
	fCopies(NULL),
	fAllPages(NULL),
	fSomePages(NULL),
	fFirst(NULL),
	fLast(NULL),
	fBothSides(NULL),
	fColor(NULL),
	fRefresh(NULL)
{
	AddPaper(fPaper, "Letter", 612.0f, 792.0f);
	AddPaper(fPaper, "Legal", 612.0f, 1008.0f);
	AddPaper(fPaper, "A4", 595.0f, 842.0f);
	fOrientation->AddItem(new BMenuItem("Portrait", NULL));
	fOrientation->AddItem(new BMenuItem("Landscape", NULL));
	fOrientation->ItemAt(0)->SetMarked(true);
	BMenuField* paper = new BMenuField("paper", "Paper:", fPaper);
	BMenuField* orientation = new BMenuField("orient", "Orientation:",
		fOrientation);

	BButton* ok = new BButton("ok", job ? "Print" : "OK",
		new BMessage(kSetupOk));
	BButton* cancel = new BButton("cancel", "Cancel",
		new BMessage(kSetupCancel));

	BLayoutBuilder::Group<> window(this, B_VERTICAL, B_USE_DEFAULT_SPACING);
	window.SetInsets(B_USE_WINDOW_SPACING);
	BLayoutBuilder::Grid<> grid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING);
	int32 row = 0;
	if (job) {
		fPrinter = new BPopUpMenu("Printer");
		AddPrinters();
		fStatus = new BStringView("status", "");
		// Room for the longest text, so the window does not change size.
		fStatus->SetExplicitMinSize(BSize(fStatus->StringWidth(
			"The printer is not answering. Is it switched on? ..."),
			B_SIZE_UNSET));
		fStatus->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fCopies = new BTextControl("copies", "Copies:", "1", NULL);
		grid.AddMenuField(new BMenuField("printer", "Printer:", fPrinter), 0,
				row++)
			.Add(fStatus, 1, row++)
			.AddTextControl(fCopies, 0, row++);
	}
	grid.AddMenuField(paper, 0, row++)
		.AddMenuField(orientation, 0, row++);
	window.Add(grid);
	if (job) {
		fAllPages = new BRadioButton("all", "All pages",
			new BMessage(kPagesChanged));
		fSomePages = new BRadioButton("some", "Pages",
			new BMessage(kPagesChanged));
		fAllPages->SetValue(B_CONTROL_ON);
		fFirst = new BTextControl("first", "", "1", NULL);
		fLast = new BTextControl("last", "to", "1", NULL);
		BTextControl* numbers[] = {fCopies, fFirst, fLast};
		for (BTextControl* control : numbers) {
			BTextView* text = control->TextView();
			text->SetMaxBytes(4);
			for (uint32 c = 0; c < 256; c++) {
				if ((c < '0' || c > '9') && c != B_BACKSPACE)
					text->DisallowChar(c);
			}
		}
		float width = fCopies->StringWidth("00000000");
		fCopies->CreateTextViewLayoutItem()->SetExplicitMaxSize(
			BSize(width, B_SIZE_UNSET));
		fFirst->SetExplicitMinSize(BSize(width * 1.2f, B_SIZE_UNSET));
		fFirst->SetExplicitMaxSize(BSize(width * 1.2f, B_SIZE_UNSET));
		fLast->SetExplicitMaxSize(BSize(width * 1.5f, B_SIZE_UNSET));
		fBothSides = new BCheckBox("both", "Print on both sides", NULL);
		fColor = new BCheckBox("color", "Color", NULL);
		window.Add(fAllPages)
			.AddGroup(B_HORIZONTAL, B_USE_SMALL_SPACING)
				.Add(fSomePages)
				.Add(fFirst)
				.Add(fLast)
				.AddGlue()
			.End()
			.AddGroup(B_HORIZONTAL)
				.Add(fBothSides)
				.Add(fColor)
				.AddGlue()
			.End();
	}
	window.AddGroup(B_HORIZONTAL)
		.AddGlue()
		.Add(cancel)
		.Add(ok)
	.End();
	SetDefaultButton(ok);

	SelectSeed(seed);
	if (job) {
		// Typing a page number means "these pages". Set after the seed,
		// which fills the fields too.
		fFirst->SetModificationMessage(new BMessage(kPageTyped));
		fLast->SetModificationMessage(new BMessage(kPageTyped));
		PrinterChanged();
		// A printer switched on now shows up while the window is open.
		PrinterState::Ask("look");
		BMessage refresh(kRefresh);
		fRefresh = new BMessageRunner(BMessenger(this), &refresh, 2000000);
	}
	CenterOnScreen();
}


SetupWindow::~SetupWindow()
{
	delete fRefresh;
}


void
SetupWindow::AddPrinters()
{
	BString chosen;
	bool had = fPrinter->FindMarked() != NULL;
	if (had)
		chosen = fPrinter->FindMarked()->Label();
	BMessage list;
	if (fStore->ListPrinters(&list) != B_OK)
		return;
	const char* name = NULL;
	int32 count = 0;
	while (list.FindString("name", count, &name) == B_OK)
		count++;
	if (had && count == fPrinter->CountItems())
		return;
	fPrinter->RemoveItems(0, fPrinter->CountItems(), true);
	for (int32 i = 0; i < count; i++) {
		bool active = false;
		list.FindString("name", i, &name);
		list.FindBool("active", i, &active);
		BMenuItem* item = new BMenuItem(name, new BMessage(kPrinterChosen));
		fPrinter->AddItem(item);
		if (had ? chosen == name : active)
			item->SetMarked(true);
	}
	fPrinter->SetTargetForItems(this);
}


void
SetupWindow::PrinterChanged()
{
	BMenuItem* item = fPrinter->FindMarked();
	PrinterRecord record;
	bool both = false;
	bool color = false;
	if (item != NULL && fStore->GetPrinter(item->Label(), &record) == B_OK
		&& strcmp(record.transport, "cups") == 0) {
		PrinterState state = PrinterState::Read();
		const ReadyPrinter* printer = state.Find(record.address);
		if (printer != NULL) {
			both = printer->duplex;
			color = printer->color;
		}
	}
	// Only what this printer can do.
	fBothSides->SetEnabled(both);
	if (!both)
		fBothSides->SetValue(B_CONTROL_OFF);
	fColor->SetEnabled(color);
	fColor->SetValue(color ? B_CONTROL_ON : B_CONTROL_OFF);
	UpdateStatus();
}


void
SetupWindow::UpdateStatus()
{
	BMenuItem* item = fPrinter->FindMarked();
	PrinterRecord record;
	BString text;
	if (item != NULL && fStore->GetPrinter(item->Label(), &record) == B_OK) {
		if (strcmp(record.transport, "pdf") == 0)
			text = "Saves a PDF in your Documents folder.";
		else if (strcmp(record.transport, "cups") == 0) {
			PrinterState state = PrinterState::Read();
			const ReadyPrinter* printer = state.Find(record.address);
			if (!state.ready || printer == NULL)
				text = "The printing service is starting" B_UTF8_ELLIPSIS;
			else if (!printer->reason.empty())
				text = printer->reason.c_str();
			else if (!printer->seen)
				text = "Looking for the printer. Is it switched on?";
			else if (printer->state == "printing")
				text = "Printing something else first.";
			else {
				text = "Ready";
				if (!printer->place.empty())
					text << ", " << printer->place.c_str();
			}
		}
	}
	if (text != fStatus->Text())
		fStatus->SetText(text);
}


void
SetupWindow::AddPaper(BMenu* menu, const char* name, float width, float height)
{
	BMessage* message = new BMessage('papr');
	message->AddFloat("width", width);
	message->AddFloat("height", height);
	BMenuItem* item = new BMenuItem(name, message);
	menu->AddItem(item);
	if (menu->CountItems() == 1)
		item->SetMarked(true);
}


void
SetupWindow::SelectSeed(const BMessage& seed)
{
	BRect paper;
	if (seed.FindRect(PSRV_FIELD_PAPER_RECT, &paper) != B_OK)
		return;
	float width = paper.Width();
	float height = paper.Height();
	bool landscape = width > height;
	if (landscape) {
		float swap = width;
		width = height;
		height = swap;
	}
	for (int32 i = 0; i < fPaper->CountItems(); i++) {
		BMenuItem* item = fPaper->ItemAt(i);
		float itemW = 0;
		float itemH = 0;
		item->Message()->FindFloat("width", &itemW);
		item->Message()->FindFloat("height", &itemH);
		if (itemW > width - 2.0f && itemW < width + 2.0f
			&& itemH > height - 2.0f && itemH < height + 2.0f) {
			item->SetMarked(true);
			break;
		}
	}
	if (landscape && fOrientation->CountItems() > 1)
		fOrientation->ItemAt(1)->SetMarked(true);
	int32 first = 1;
	int32 last = kAllPages;
	if (fJob && seed.FindInt32(PSRV_FIELD_LAST_PAGE, &last) == B_OK
		&& last < 999)
		fSomePages->SetValue(B_CONTROL_ON);
	else
		return;
	if (seed.FindInt32(PSRV_FIELD_FIRST_PAGE, &first) == B_OK && fFirst != NULL) {
		char buf[16];
		snprintf(buf, sizeof(buf), "%d", (int)first);
		fFirst->SetText(buf);
	}
	if (seed.FindInt32(PSRV_FIELD_LAST_PAGE, &last) == B_OK && fLast != NULL) {
		char buf[16];
		snprintf(buf, sizeof(buf), "%d", (int)last);
		fLast->SetText(buf);
	}
}


void
SetupWindow::Finish(bool ok)
{
	if (fReplied)
		return;
	fReplied = true;

	BMessage reply;
	if (!ok) {
		reply.what = 'canc';
		fReplyTo.SendMessage(&reply);
		fApp->DialogClosed(this);
		return;
	}

	BMenuItem* paper = fPaper->FindMarked();
	BMenuItem* orient = fOrientation->FindMarked();
	float width = 612.0f;
	float height = 792.0f;
	if (paper != NULL && paper->Message() != NULL) {
		paper->Message()->FindFloat("width", &width);
		paper->Message()->FindFloat("height", &height);
	}
	bool landscape = orient != NULL && orient->Menu() != NULL
		&& fOrientation->IndexOf(orient) == 1;
	int32 first = 1;
	int32 last = kAllPages;
	if (fJob) {
		if (fSomePages->Value() == B_CONTROL_ON) {
			first = PageNumber(fFirst->Text(), 1);
			last = PageNumber(fLast->Text(), first);
		}
		// The application asks for the active printer when it prints, and
		// the next Print window should offer the same one.
		BMenuItem* printer = fPrinter->FindMarked();
		if (printer != NULL)
			fStore->SetActive(printer->Label());
	}
	if (fStore->FillSettings(&reply, width, height, landscape, first, last)
			!= B_OK) {
		reply.MakeEmpty();
		reply.what = 'canc';
	} else {
		reply.what = 'okok';
		if (fJob) {
			reply.AddInt32(PSRV_FIELD_COPIES, PageNumber(fCopies->Text(), 1));
			reply.AddBool("duplex", fBothSides->Value() == B_CONTROL_ON);
			reply.AddBool("use_color", fColor->Value() == B_CONTROL_ON);
		}
	}
	fReplyTo.SendMessage(&reply);
	fApp->DialogClosed(this);
}


void
SetupWindow::MessageReceived(BMessage* message)
{
	if (message->what == kSetupOk) {
		Finish(true);
		PostMessage(B_QUIT_REQUESTED);
		return;
	}
	if (message->what == kSetupCancel) {
		Finish(false);
		PostMessage(B_QUIT_REQUESTED);
		return;
	}
	if (message->what == kPrinterChosen) {
		PrinterChanged();
		return;
	}
	if (message->what == kPagesChanged)
		return;
	if (message->what == kPageTyped) {
		fSomePages->SetValue(B_CONTROL_ON);
		return;
	}
	if (message->what == kRefresh) {
		AddPrinters();
		UpdateStatus();
		return;
	}
	BWindow::MessageReceived(message);
}


bool
SetupWindow::QuitRequested()
{
	Finish(false);
	return true;
}
