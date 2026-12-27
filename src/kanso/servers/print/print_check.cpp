// Proves the print server without a pointer grab.
//   print_check           print one page on the default printer, wait until done
//   print_check --setup   open the page-setup window and wait for it
//   print_check --accept  accept the open setup window
// Installed at /usr/lib/kanso/print_check so Deskbar does not menu it.
#include <Application.h>
#include <Messenger.h>
#include <OS.h>
#include <PrintJob.h>
#include <View.h>
#include <Window.h>

#include <PrintStore.h>
#include <pr_server.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>


namespace {

enum {
	kModeJob = 0,
	kModeSetup = 1,
	kModeAccept = 2
};

void
Report(const char* text)
{
	fprintf(stderr, "print_check: %s\n", text);
	fflush(stderr);
}


bool
WaitServer()
{
	for (int i = 0; i < 50; i++) {
		BMessenger server(PSRV_SIGNATURE_TYPE);
		if (server.IsValid())
			return true;
		snooze(100000);
	}
	return false;
}


class PageView : public BView {
public:
	PageView(BRect frame)
		:
		BView(frame, "page", B_FOLLOW_ALL, B_WILL_DRAW)
	{
		SetViewColor(255, 255, 255);
	}

	void Draw(BRect) override
	{
		SetHighColor(0, 0, 0);
		DrawString("Kanso print", BPoint(24, 48));
	}
};


class CheckWindow : public BWindow {
public:
	CheckWindow()
		:
		BWindow(BRect(40, 40, 360, 220), "Print check", B_TITLED_WINDOW,
			B_NOT_RESIZABLE)
	{
		AddChild(new PageView(Bounds()));
	}

	bool QuitRequested() override
	{
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}
};


class CheckApp : public BApplication {
public:
	CheckApp(int mode)
		:
		BApplication("application/x-vnd.Kanso-print_check"),
		fMode(mode),
		fResult(1)
	{
	}

	int Result() const
	{
		return fResult;
	}

	void ReadyToRun() override
	{
		if (!WaitServer()) {
			Report("print server is not running");
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		if (fMode == kModeAccept) {
			Accept();
			return;
		}
		if (fMode == kModeSetup) {
			Setup();
			return;
		}
		Job();
	}

private:
	void Fail(const char* text)
	{
		Report(text);
		fResult = 1;
		PostMessage(B_QUIT_REQUESTED);
	}

	void Accept()
	{
		BMessenger server(PSRV_SIGNATURE_TYPE);
		BMessage message(PSRV_ACCEPT_SETUP);
		status_t status = server.SendMessage(&message);
		if (status != B_OK) {
			Fail("accept was not delivered");
			return;
		}
		Report("accepted");
		fResult = 0;
		PostMessage(B_QUIT_REQUESTED);
	}

	void Setup()
	{
		BPrintJob job("PrintCheck");
		status_t status = job.ConfigPage();
		if (status != B_OK) {
			Fail("page setup was cancelled");
			return;
		}
		BRect paper = job.PaperRect();
		BRect printable = job.PrintableRect();
		fprintf(stderr,
			"print_check: paper %.0f,%.0f,%.0f,%.0f printable %.0f,%.0f,%.0f,%.0f\n",
			paper.left, paper.top, paper.right, paper.bottom,
			printable.left, printable.top, printable.right, printable.bottom);
		fflush(stderr);
		fResult = 0;
		PostMessage(B_QUIT_REQUESTED);
	}

	void Job()
	{
		PrintStore store;
		if (store.EnsureDefault() != B_OK) {
			Fail("no default printer");
			return;
		}
		BMessage settings;
		status_t filled = store.FillSettings(&settings, 612.0f, 792.0f, false,
			1, 1);
		if (filled != B_OK) {
			char active[64];
			status_t activeStatus = store.ActivePrinter(active, sizeof(active));
			BMessage listed;
			status_t listStatus = store.ListPrinters(&listed);
			char why[160];
			snprintf(why, sizeof(why),
				"settings were not filled (%d) active %d list %d",
				(int)filled, (int)activeStatus, (int)listStatus);
			Fail(why);
			return;
		}
		CheckWindow* window = new CheckWindow();
		window->Show();
		if (!window->Lock()) {
			Fail("the page window did not lock");
			return;
		}
		BView* page = window->ChildAt(0);
		window->Unlock();
		if (page == NULL) {
			Fail("the page view is missing");
			return;
		}

		BPrintJob job("PrintCheck");
		job.SetSettings(new BMessage(settings));
		job.BeginJob();
		if (!job.CanContinue()) {
			Fail("BeginJob failed");
			return;
		}
		job.DrawView(page, BRect(0, 0, 200, 80), BPoint(0, 0));
		job.SpoolPage();
		if (!job.CanContinue()) {
			Fail("the page was not spooled");
			return;
		}
		job.CommitJob();
		// The print server works on the job by itself.
		bool done = false;
		for (int i = 0; i < 100 && !done; i++) {
			done = Confirm(store);
			if (!done)
				snooze(100000);
		}
		if (!done) {
			Fail("the spool was not completed");
			return;
		}
		fResult = 0;
		window->PostMessage(B_QUIT_REQUESTED);
	}

	bool Confirm(PrintStore& store)
	{
		BMessage printers;
		if (store.ListPrinters(&printers) != B_OK)
			return false;
		const char* printer = NULL;
		const char* address = NULL;
		const char* transport = "";
		for (int32 i = 0; ; i++) {
			const char* name = NULL;
			bool active = false;
			if (printers.FindString("name", i, &name) != B_OK)
				break;
			printers.FindBool("active", i, &active);
			if (!active)
				continue;
			printer = name;
			printers.FindString("address", i, &address);
			printers.FindString("transport", i, &transport);
		}
		if (printer == NULL || address == NULL)
			return false;

		BMessage jobs;
		if (store.ListJobs(printer, &jobs) != B_OK)
			return false;
		for (int32 i = 0; ; i++) {
			const char* name = NULL;
			const char* status = NULL;
			int32 pages = 0;
			if (jobs.FindString("job", i, &name) != B_OK)
				break;
			jobs.FindString("status", i, &status);
			jobs.FindInt32("pages", i, &pages);
			if (strncmp(name, "PrintCheck@", 11) != 0)
				continue;
			if (status == NULL || strcmp(status, PSRV_JOB_STATUS_COMPLETED) != 0)
				continue;
			if (pages < 1)
				continue;
			if (strcmp(transport, "file") != 0) {
				fprintf(stderr, "print_check: completed on %s pages %d\n",
					printer, (int)pages);
				return true;
			}
			char copy[1400];
			char receipt[1400];
			snprintf(copy, sizeof(copy), "%s/%s", address, name);
			snprintf(receipt, sizeof(receipt), "%s/%s.job", address, name);
			struct stat copyStat;
			struct stat receiptStat;
			if (stat(copy, &copyStat) != 0 || copyStat.st_size <= 0)
				continue;
			if (stat(receipt, &receiptStat) != 0 || receiptStat.st_size <= 0)
				continue;
			fprintf(stderr, "print_check: completed %s pages %d\n", copy,
				(int)pages);
			fflush(stderr);
			return true;
		}
		return false;
	}

	int		fMode;
	int		fResult;
};

}  // namespace


int
main(int argc, char** argv)
{
	int mode = kModeJob;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--setup") == 0)
			mode = kModeSetup;
		else if (strcmp(argv[i], "--accept") == 0)
			mode = kModeAccept;
	}
	CheckApp app(mode);
	app.Run();
	return app.Result();
}
