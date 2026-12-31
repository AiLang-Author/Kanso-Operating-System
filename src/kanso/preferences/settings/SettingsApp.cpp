/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <string.h>

#include <Application.h>
#include <Catalog.h>

#include "SettingsWindow.h"


// Every setting of the system in one window. Another program opens a tab
// with an argument ("Settings devices/all") or a kMsgOpenTab message.
class SettingsApp : public BApplication {
public:
	SettingsApp()
		:
		BApplication("application/x-vnd.Kanso-Settings"),
		fWindow(new SettingsWindow())
	{
	}

	virtual void ReadyToRun()
	{
		fWindow->Show();
	}

	virtual void ArgvReceived(int32 count, char** arguments)
	{
		if (count < 2 || arguments[1][0] == '-')
			return;
		BMessage open(kMsgOpenTab);
		open.AddString("tab", arguments[1]);
		_Forward(&open);
	}

	virtual void MessageReceived(BMessage* message)
	{
		switch (message->what) {
			case kMsgOpenTab:
			case B_SILENT_RELAUNCH:
				_Forward(message);
				break;
			default:
				BApplication::MessageReceived(message);
		}
	}

private:
	void _Forward(BMessage* message)
	{
		if (message->what == kMsgOpenTab)
			fWindow->PostMessage(message);
		if (fWindow->Lock()) {
			if (!fWindow->IsHidden()) {
				fWindow->Minimize(false);
				fWindow->Activate();
			}
			fWindow->Unlock();
		}
	}

	SettingsWindow*	fWindow;
};


int
main()
{
	SettingsApp app;
	app.Run();
	return 0;
}
