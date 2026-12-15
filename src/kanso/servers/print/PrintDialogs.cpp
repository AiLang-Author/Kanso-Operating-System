#include "PrintDialogs.h"

#include "PrintServerApp.h"

#include <Button.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <PopUpMenu.h>
#include <TextControl.h>

#include <PrintStore.h>
#include <pr_server.h>

#include <stdio.h>
#include <stdlib.h>

namespace {

const uint32 kSetupOk = 'ok  ';
const uint32 kSetupCancel = 'can ';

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
	BWindow(BRect(180, 140, 560, job ? 420 : 340),
		job ? "Print" : "Page setup", B_TITLED_WINDOW,
		B_NOT_RESIZABLE | B_CLOSE_ON_ESCAPE),
	fApp(app),
	fStore(store),
	fJob(job),
	fReplied(false),
	fReplyTo(replyTo),
	fPaper(new BPopUpMenu("Paper")),
	fOrientation(new BPopUpMenu("Orientation")),
	fFirst(NULL),
	fLast(NULL)
{
	AddPaper(fPaper, "Letter", 612.0f, 792.0f);
	AddPaper(fPaper, "Legal", 612.0f, 1008.0f);
	AddPaper(fPaper, "A4", 595.0f, 842.0f);
	fOrientation->AddItem(new BMenuItem("Portrait", NULL));
	fOrientation->AddItem(new BMenuItem("Landscape", NULL));
	fOrientation->ItemAt(0)->SetMarked(true);

	AddChild(new BMenuField(BRect(12, 16, 360, 40), "paper", "Paper:",
		fPaper));
	AddChild(new BMenuField(BRect(12, 52, 360, 76), "orient", "Orientation:",
		fOrientation));
	if (job) {
		fFirst = new BTextControl(BRect(12, 96, 360, 120), "first",
			"First page:", "1", NULL);
		fLast = new BTextControl(BRect(12, 132, 360, 156), "last",
			"Last page:", "999", NULL);
		AddChild(fFirst);
		AddChild(fLast);
	}
	float buttons = job ? 188 : 112;
	AddChild(new BButton(BRect(12, buttons, 120, buttons + 28), "ok",
		job ? "Print" : "OK", new BMessage(kSetupOk)));
	AddChild(new BButton(BRect(132, buttons, 250, buttons + 28), "cancel",
		"Cancel", new BMessage(kSetupCancel)));
	SelectSeed(seed);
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
	int32 last = 999;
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
	int32 last = 999;
	if (fJob) {
		first = PageNumber(fFirst->Text(), 1);
		last = PageNumber(fLast->Text(), 999);
	}
	if (fStore->FillSettings(&reply, width, height, landscape, first, last)
			!= B_OK) {
		reply.MakeEmpty();
		reply.what = 'canc';
	} else {
		reply.what = 'okok';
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
	BWindow::MessageReceived(message);
}


bool
SetupWindow::QuitRequested()
{
	Finish(false);
	return true;
}
