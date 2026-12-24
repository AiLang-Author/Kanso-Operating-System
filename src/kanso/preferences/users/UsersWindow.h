/*
 * The Users window. On first boot it asks one thing: a new password for
 * the admin account. After that it lists the users, with New User,
 * Change Password and Delete User beside the list. Someone who is not
 * the administrator sees only their own account and Change Password.
 */
#ifndef KANSO_USERS_WINDOW_H
#define KANSO_USERS_WINDOW_H


#include <String.h>
#include <Window.h>

#include <string>
#include <vector>


class AccountItem;
class BButton;
class BCheckBox;
class BListView;
class BStringView;
class BTextControl;

enum account_mode {
	kAccountSetup,
	kAccountAdmin,
	kAccountSelf,
	kAccountOffline
};

static const uint32 kMsgNewUser = 'unew';
static const uint32 kMsgPassword = 'upwd';
static const uint32 kMsgDelete = 'udel';
static const uint32 kMsgSelect = 'usel';
static const uint32 kMsgSetFactory = 'ufac';
static const uint32 kMsgTools = 'utls';


class UsersWindow : public BWindow {
public:
								UsersWindow(account_mode mode,
									const char* session,
									const char* status = nullptr);
	virtual						~UsersWindow();

	virtual	bool				QuitRequested();
	virtual	void				MessageReceived(BMessage* message);

private:
			void				_BuildWelcome();
			void				_BuildList();
			void				_BuildOffline();
			bool				_Reload();
			void				_SelectName(const char* name);
			void				_SyncButtons();
			void				_Say(const char* text);
			AccountItem*		_Selected();
			bool				_IsSelf(AccountItem* item) const;
			void				_OnNewUser();
			void				_OnPassword();
			void				_OnDelete();
			void				_OnSetFactory();
			void				_OnTools();
			void				_OnToolsApplied(BMessage* message);
			void				_OnToolsCancelled();

			account_mode		fMode;
			BString				fSession;
			bool				fHandingOff;
			bool				fToolsQuiet;
			std::vector<std::string> fAllNames;
			BListView*			fList;
			BButton*			fNewUser;
			BButton*			fPassword;
			BButton*			fDelete;
			BCheckBox*			fTools;
			BTextControl*		fFactoryPass;
			BTextControl*		fFactoryAgain;
			BStringView*		fStatus;
};


#endif
