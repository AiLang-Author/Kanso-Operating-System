#include "DepotWindow.h"

#include <Application.h>
#include <Entry.h>
#include <Messenger.h>
#include <Path.h>

#include <stdio.h>
#include <unistd.h>

class DepotApp : public BApplication {
public:
	DepotApp()
		:
		BApplication("application/x-vnd.Kanso-Depot"),
		fWindow(new DepotWindow())
	{
		fWindow->Show();
	}

	virtual void ArgvReceived(int32 argc, char** argv)
	{
		for (int32 i = 1; i < argc; i++) {
			if (argv[i] != nullptr && argv[i][0] != '\0')
				PostOpen(argv[i]);
		}
	}

	virtual void RefsReceived(BMessage* message)
	{
		entry_ref ref;
		for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++) {
			BEntry entry(&ref, true);
			BPath path;
			if (entry.GetPath(&path) == B_OK && path.Path() != nullptr)
				PostOpen(path.Path());
		}
	}

private:
	void PostOpen(const char* path)
	{
		BMessage open(kMsgOpen);
		open.AddString("path", path);
		BMessenger(fWindow).SendMessage(&open);
	}

	DepotWindow* fWindow;
};

int
main()
{
	// The store never installs as root and never opens Postgres.
	if (geteuid() == 0) {
		fprintf(stderr, "Depot does not run as root\n");
		return 1;
	}
	DepotApp app;
	app.Run();
	return 0;
}
