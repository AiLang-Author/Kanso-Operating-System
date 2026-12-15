#include "PrintServerApp.h"

#include "PrintDialogs.h"

#include <Autolock.h>
#include <Locker.h>
#include <MessagePrivate.h>

#include <PrintStore.h>
#include <pr_server.h>

#include <stdio.h>
#include <string.h>


PrintServerApp::PrintServerApp()
	:
	BApplication(PSRV_SIGNATURE_TYPE),
	fStore(new PrintStore()),
	fDialogLock("print-dialog"),
	fDialog(NULL)
{
}


PrintServerApp::~PrintServerApp()
{
	delete fStore;
}


void
PrintServerApp::ReadyToRun()
{
	status_t status = fStore->EnsureDefault();
	if (status != B_OK)
		fprintf(stderr, "print_server: no default printer (%s)\n",
			strerror(status));
}


void
PrintServerApp::DialogClosed(BWindow* window)
{
	BAutolock lock(fDialogLock);
	if (fDialog == window)
		fDialog = NULL;
}


void
PrintServerApp::ReplyStatus(BMessage* message, status_t status)
{
	BMessage reply(status == B_OK ? 'okok' : 'fail');
	reply.AddInt32("error", status);
	message->SendReply(&reply);
}


void
PrintServerApp::ReplyActive(BMessage* message)
{
	char name[64];
	status_t status = fStore->ActivePrinter(name, sizeof(name));
	BMessage reply(status == B_OK ? 'okok' : 'fail');
	if (status == B_OK) {
		reply.AddString("printer_name", name);
		reply.AddInt32("color", 1);
	}
	reply.AddInt32("error", status);
	message->SendReply(&reply);
}


void
PrintServerApp::ReplyDefaults(BMessage* message)
{
	BMessage reply('okok');
	status_t status = fStore->DefaultSettings(&reply);
	if (status != B_OK) {
		reply.MakeEmpty();
		reply.what = 'fail';
	}
	reply.AddInt32("error", status);
	message->SendReply(&reply);
}


void
PrintServerApp::ShowSetup(BMessage* message, bool job)
{
	{
		BAutolock lock(fDialogLock);
		if (fDialog != NULL) {
			ReplyStatus(message, B_BUSY);
			return;
		}
	}
	BMessage seed;
	if (message->HasRect(PSRV_FIELD_PAPER_RECT))
		seed = *message;
	else
		fStore->DefaultSettings(&seed);
	SetupWindow* window = new SetupWindow(this, fStore, job, seed,
		message->ReturnAddress());
	{
		BAutolock lock(fDialogLock);
		fDialog = window;
	}
	window->Show();
	// The looper deletes this message on the way out and would answer
	// B_NO_REPLY. The window sends the real reply when the user finishes.
	BMessage::Private header(*message);
	if (header.GetMessageHeader() != NULL)
		header.GetMessageHeader()->flags |= MESSAGE_FLAG_REPLY_DONE;
}


void
PrintServerApp::AcceptOpen(uint32 what)
{
	BWindow* window = NULL;
	{
		BAutolock lock(fDialogLock);
		window = fDialog;
	}
	if (window != NULL)
		window->PostMessage(what);
}


void
PrintServerApp::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case PSRV_GET_ACTIVE_PRINTER:
			ReplyActive(message);
			return;
		case PSRV_GET_DEFAULT_SETTINGS:
			ReplyDefaults(message);
			return;
		case PSRV_SHOW_PAGE_SETUP:
			ShowSetup(message, false);
			return;
		case PSRV_SHOW_PRINT_SETUP:
			ShowSetup(message, true);
			return;
		case PSRV_ACCEPT_SETUP:
			AcceptOpen('ok  ');
			return;
		case PSRV_CANCEL_SETUP:
			AcceptOpen('can ');
			return;
		case PSRV_MAKE_PRINTER_ACTIVE:
		case PSRV_MAKE_PRINTER_ACTIVE_QUIETLY:
		{
			const char* name = NULL;
			message->FindString("printer_name", &name);
			ReplyStatus(message, fStore->SetActive(name));
			return;
		}
		case PSRV_MAKE_PRINTER:
		{
			const char* name = NULL;
			const char* transport = "file";
			const char* address = NULL;
			message->FindString("printer_name", &name);
			message->FindString("transport", &transport);
			message->FindString("transport_address", &address);
			status_t status = fStore->AddPrinter(name, transport, address);
			if (status == B_FILE_EXISTS)
				status = B_OK;
			ReplyStatus(message, status);
			return;
		}
		case PSRV_PRINT_SPOOLED_JOB:
		{
			const char* path = NULL;
			const char* job = NULL;
			message->FindString("Spool File", &path);
			message->FindString("JobName", &job);
			ReplyStatus(message, fStore->AcceptJob(path, job));
			return;
		}
		default:
			BApplication::MessageReceived(message);
			return;
	}
}


int
print_server_main()
{
	PrintServerApp app;
	app.Run();
	return 0;
}
