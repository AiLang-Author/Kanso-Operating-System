#ifndef KANSO_PRINT_SERVER_APP_H
#define KANSO_PRINT_SERVER_APP_H

#include <Application.h>
#include <Locker.h>
#include <Window.h>

class PrintStore;

class PrintServerApp : public BApplication {
public:
								PrintServerApp();
	virtual						~PrintServerApp();

	virtual	void				ReadyToRun();
	virtual	void				MessageReceived(BMessage* message);
			void				DialogClosed(BWindow* window);

private:
			void				ReplyActive(BMessage* message);
			void				ReplyDefaults(BMessage* message);
			void				ShowSetup(BMessage* message, bool job);
			void				AcceptOpen(uint32 what);
			void				ReplyStatus(BMessage* message, status_t status);

			PrintStore*			fStore;
			BLocker				fDialogLock;
			BWindow*			fDialog;
};

int print_server_main();

#endif
