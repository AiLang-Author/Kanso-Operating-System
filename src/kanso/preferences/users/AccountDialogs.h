/*
 * The two small windows the Users window opens: New User and Change
 * Password. Each one makes its change, tells the Users window what
 * happened with kMsgAccountsChanged, and closes. A problem is shown in
 * the dialog in plain words and the dialog stays open.
 */
#ifndef KANSO_ACCOUNT_DIALOGS_H
#define KANSO_ACCOUNT_DIALOGS_H


#include <Messenger.h>
#include <String.h>
#include <Window.h>

#include <string>
#include <vector>


class BButton;
class BStringView;
class BTextControl;

// Sent to the Users window. "status" holds the sentence to show.
static const uint32 kMsgAccountsChanged = 'uchg';

// The tools switch. Applied carries "status". Cancelled puts the
// checkbox back.
static const uint32 kMsgToolsApplied = 'utok';
static const uint32 kMsgToolsCancelled = 'utno';


// Why a new account name cannot be used, or nullptr when it can.
const char*	AccountNameProblem(const char* name,
				const std::vector<std::string>& taken);

// Why a new password cannot be used, or nullptr when it can.
const char*	AccountPasswordProblem(const char* password, const char* again);

// Turns off echo in a password field.
void		AccountHideTyping(BTextControl* field);


class NewUserWindow : public BWindow {
public:
								NewUserWindow(BMessenger target,
									const std::vector<std::string>& taken);

	virtual	void				MessageReceived(BMessage* message);

private:
			void				_Create();

			BMessenger			fTarget;
			std::vector<std::string> fTaken;
			BTextControl*		fName;
			BTextControl*		fPassword;
			BTextControl*		fAgain;
			BStringView*		fProblem;
};


class PasswordWindow : public BWindow {
public:
								PasswordWindow(BMessenger target,
									const char* name, bool own);

	virtual	void				MessageReceived(BMessage* message);

private:
			void				_Change();

			BMessenger			fTarget;
			BString				fName;
			bool				fOwn;
			BTextControl*		fCurrent;
			BTextControl*		fPassword;
			BTextControl*		fAgain;
			BStringView*		fProblem;
};


// One password, then the same account gate `kanso-tools` uses.
class ToolsPasswordWindow : public BWindow {
public:
								ToolsPasswordWindow(BMessenger target,
									const char* name, bool enable);

	virtual	void				MessageReceived(BMessage* message);
	virtual	bool				QuitRequested();

private:
			void				_Apply();

			BMessenger			fTarget;
			BString				fName;
			bool				fEnable;
			bool				fApplied;
			BTextControl*		fPassword;
			BStringView*		fProblem;
};


#endif
