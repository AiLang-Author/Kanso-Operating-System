#ifndef DEPOT_PASSWORD_H
#define DEPOT_PASSWORD_H

#include <Window.h>

class BButton;
class BStringView;
class BTextControl;
class BWindow;

// Asks for the administrator name and password. The password is copied
// into the caller buffers and cleared from the fields before Go returns.
class PasswordWindow : public BWindow {
public:
								// note is one line above the fields, or empty.
								PasswordWindow(BWindow* parent,
									const char* note);
			status_t			Go(char* user, size_t user_cap,
									char* pass, size_t pass_cap);

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();
	virtual	void				Show();

private:
			bool				Accept();

			BWindow*			fParent;
			BTextControl*		fUser;
			BTextControl*		fPass;
			BStringView*		fProblem;
			BButton*			fOk;
			sem_id				fSem;
			status_t			fResult;
};

#endif
