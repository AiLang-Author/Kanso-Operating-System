#ifndef KANSO_PRINT_DIALOGS_H
#define KANSO_PRINT_DIALOGS_H

#include <Messenger.h>
#include <Rect.h>
#include <Window.h>

class BButton;
class BCheckBox;
class BMenu;
class BMessageRunner;
class BRadioButton;
class BStringView;
class BTextControl;
class PrintServerApp;
class PrintStore;

// Page setup and the print dialog. The window replies to the client
// messenger and then closes. The print server keeps running.
class SetupWindow : public BWindow {
public:
								SetupWindow(PrintServerApp* app,
									PrintStore* store, bool job,
									const BMessage& seed,
									const BMessenger& replyTo);
	virtual						~SetupWindow();
	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			void				Finish(bool ok);
			void				AddPaper(BMenu* menu, const char* name,
									float width, float height);
			void				AddPrinters();
			void				SelectSeed(const BMessage& seed);
			void				PrinterChanged();
			void				UpdateStatus();

			PrintServerApp*		fApp;
			PrintStore*			fStore;
			bool				fJob;
			bool				fReplied;
			BMessenger			fReplyTo;
			BMenu*				fPaper;
			BMenu*				fOrientation;

			// The rest is only in the Print window.
			BMenu*				fPrinter;
			BStringView*		fStatus;
			BTextControl*		fCopies;
			BRadioButton*		fAllPages;
			BRadioButton*		fSomePages;
			BTextControl*		fFirst;
			BTextControl*		fLast;
			BCheckBox*			fBothSides;
			BCheckBox*			fColor;
			BMessageRunner*		fRefresh;
};

#endif
