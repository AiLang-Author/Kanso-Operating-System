/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "MainWindow.h"

#include <Application.h>
#include <File.h>
#include <FindDirectory.h>
#include <Messenger.h>
#include <Path.h>

class KansoTaskApp : public BApplication {
public:
	KansoTaskApp()
		:
		BApplication("application/x-vnd.Kanso-KansoTask")
	{
	}

	void ReadyToRun() override
	{
		BRect frame(80, 60, 1140, 740);
		ThemeId theme = kThemeDark;
		bool glow = true;
		int32 intervalMs = 1000;
		bool haveFrame = false;

		BPath path;
		if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) == B_OK) {
			path.Append("KansoTask_settings");
			BFile file(path.Path(), B_READ_ONLY);
			if (file.InitCheck() == B_OK) {
				BMessage saved;
				if (saved.Unflatten(&file) == B_OK) {
					BRect r;
					if (saved.FindRect("frame", &r) == B_OK && r.Width() >= 780 && r.Height() >= 520) {
						frame = r;
						haveFrame = true;
					}
					int32 t = 0;
					if (saved.FindInt32("theme", &t) == B_OK && t >= 0 && t < kThemeCount)
						theme = static_cast<ThemeId>(t);
					bool g = true;
					if (saved.FindBool("glow", &g) == B_OK)
						glow = g;
					int32 iv = 1000;
					if (saved.FindInt32("interval_ms", &iv) == B_OK)
						intervalMs = iv;
				}
			}
		}

		auto* win = new MainWindow(frame, theme, glow, intervalMs);
		if (!haveFrame)
			win->CenterOnScreen();
		win->Show();
		fWindow = BMessenger(win);
	}

	// Opened again while it runs, from the Deskbar monitor or a menu. The
	// window can be minimized, and activating the app leaves it that way.
	void MessageReceived(BMessage* message) override
	{
		if (message->what != B_SILENT_RELAUNCH) {
			BApplication::MessageReceived(message);
			return;
		}
		BMessage restore(B_MINIMIZE);
		restore.AddBool("minimize", false);
		fWindow.SendMessage(&restore);
		BMessage front(B_SET_PROPERTY);
		front.AddSpecifier("Active");
		front.AddBool("data", true);
		fWindow.SendMessage(&front);
	}

private:
	BMessenger fWindow;
};

int main()
{
	KansoTaskApp app;
	app.Run();
	return 0;
}
