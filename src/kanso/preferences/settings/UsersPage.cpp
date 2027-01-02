/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <sys/stat.h>

#include <Alert.h>
#include <Button.h>
#include <Catalog.h>

#include "AccountDialogs.h"
#include "Accounts.h"
#include "ListPane.h"
#include "Setting.h"
#include "SettingsWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "UsersPage"


static const uint32 kMsgNew = 'uNew';
static const uint32 kMsgPassword = 'uPas';
static const uint32 kMsgDelete = 'uDel';
static const uint32 kMsgDeleteAnswer = 'uDan';

// guest is switched off when setup finishes. It stays out of the list.
static const char* const kHiddenAccount = "guest";


struct UsersState {
	std::vector<AccountRow>	rows;
	bool					read = false;
};


typedef std::shared_ptr<UsersState> UsersRef;


/*!	Root's marker from `kanso-tools on`. A missing file is off. */
static bool
tools_allowed(const char* name)
{
	BString path("/data/kanso/tools/");
	path << name;
	struct stat info;
	return lstat(path.String(), &info) == 0 && S_ISREG(info.st_mode)
		&& info.st_uid == 0;
}


class UsersPane : public ListPane {
public:
	UsersPane(SettingsWindow* window, const UsersRef& state,
			const BString& self)
		:
		ListPane(window),
		fState(state),
		fSelf(self)
	{
		fNew = AddButton(B_TRANSLATE("New user" B_UTF8_ELLIPSIS), kMsgNew);
		fPassword = AddButton(B_TRANSLATE("Change password"
			B_UTF8_ELLIPSIS), kMsgPassword);
		fDelete = AddButton(B_TRANSLATE("Delete user" B_UTF8_ELLIPSIS),
			kMsgDelete);
	}

	virtual void Refresh()
	{
		std::vector<Entry> entries;
		for (const AccountRow& row : fState->rows) {
			if (row.name == kHiddenAccount)
				continue;
			Entry entry;
			entry.key = row.name.c_str();
			entry.title = row.name.c_str();
			entry.detail = row.admin ? B_TRANSLATE("Administrator")
				: B_TRANSLATE("Standard account");
			if (entry.key == fSelf)
				entry.detail << ", " << B_TRANSLATE("signed in now");
			entries.push_back(entry);
		}
		SetEntries(entries, !fState->read
			? B_TRANSLATE("Reading the accounts" B_UTF8_ELLIPSIS)
			: B_TRANSLATE("Only the administrator sees the accounts."));
	}

	virtual void MessageReceived(BMessage* message)
	{
		const Entry* selected = Selected();
		switch (message->what) {
			case kMsgNew:
			{
				std::vector<std::string> taken;
				for (const AccountRow& row : fState->rows)
					taken.push_back(row.name);
				(new NewUserWindow(BMessenger(this), taken))->Show();
				break;
			}
			case kMsgPassword:
				if (selected != NULL) {
					(new PasswordWindow(BMessenger(this), selected->key,
						selected->key == fSelf))->Show();
				}
				break;
			case kMsgDelete:
				if (selected != NULL)
					_AskDelete(selected->key);
				break;
			case kMsgAccountsChanged:
				fWindow->Reload();
				break;
			case kMsgDeleteAnswer:
			{
				int32 which;
				BString name;
				if (message->FindInt32("which", &which) == B_OK && which == 1
					&& message->FindString("name", &name) == B_OK) {
					_Delete(name);
				}
				break;
			}
			default:
				ListPane::MessageReceived(message);
		}
	}

protected:
	virtual void SelectionChanged()
	{
		const Entry* selected = Selected();
		bool admin = fWindow->IsAdmin();
		bool removable = false;
		for (const AccountRow& row : fState->rows) {
			if (selected != NULL && selected->key == row.name.c_str())
				removable = !row.admin && selected->key != fSelf;
		}
		fNew->SetEnabled(admin && fState->read);
		fPassword->SetEnabled(admin && selected != NULL);
		fDelete->SetEnabled(admin && removable);
	}

private:
	void _AskDelete(const BString& name)
	{
		BString text(B_TRANSLATE("Delete %name%?\n\nThe files of %name% are "
			"deleted too. This cannot be undone."));
		text.ReplaceAll("%name%", name);
		BAlert* alert = new BAlert("delete", text, B_TRANSLATE("Cancel"),
			B_TRANSLATE("Delete user"), NULL, B_WIDTH_AS_USUAL,
			B_WARNING_ALERT);
		alert->SetShortcut(0, B_ESCAPE);
		BMessage* answer = new BMessage(kMsgDeleteAnswer);
		answer->AddString("name", name);
		alert->Go(new BInvoker(answer, this));
	}

	void _Delete(const BString& name)
	{
		SettingsWindow* window = fWindow;
		window->RunAside([=]() -> Worker::Done {
			bool done = Accounts::Remove(name);
			return [=]() {
				BString text(done ? B_TRANSLATE("%name% is deleted.")
					: B_TRANSLATE("%name% was not deleted. Try again."));
				text.ReplaceFirst("%name%", name);
				window->SetStatus(text);
			};
		});
	}

	UsersRef	fState;
	BString		fSelf;
	BButton*	fNew;
	BButton*	fPassword;
	BButton*	fDelete;
};


Page
make_users_page(const Person& person)
{
	Page page;
	page.id = "users";
	page.name = B_TRANSLATE("Users & Security");
	BString self(person.name);

	{
		Tab& tab = page.Add("me", B_TRANSLATE("My account"));
		BString who(B_TRANSLATE("Signed in as %name%."));
		who.ReplaceFirst("%name%", self);
		tab.Note(who);
		Setting& password = tab.Add(kButton, B_TRANSLATE("Password"));
		password.action = B_TRANSLATE("Change password" B_UTF8_ELLIPSIS);
		password.press = [self](SettingsWindow* window) -> status_t {
			(new PasswordWindow(BMessenger(window), self, true))->Show();
			return B_OK;
		};
		// The gate wants the password again, so it is a window, not a switch.
		for (bool enable : {true, false}) {
			Setting& tools = tab.Add(kButton,
				B_TRANSLATE("Command-line tools"), kAdvanced | kAdmin);
			tools.action = enable ? B_TRANSLATE("Allow" B_UTF8_ELLIPSIS)
				: B_TRANSLATE("Turn off" B_UTF8_ELLIPSIS);
			tools.visible = [self, enable]() {
				return tools_allowed(self) != enable;
			};
			tools.press = [self, enable](SettingsWindow* window) -> status_t {
				(new ToolsPasswordWindow(BMessenger(window), self,
					enable))->Show();
				return B_OK;
			};
		}
	}

	{
		Tab& tab = page.Add("accounts", B_TRANSLATE("Accounts"));
		UsersRef state = std::make_shared<UsersState>();
		bool admin = person.admin;
		tab.load = [state, admin]() -> std::function<void()> {
			UsersState now;
			if (admin)
				Accounts::List(&now.rows);
			now.read = true;
			return [state, now]() { *state = now; };
		};
		tab.Add(kView, B_TRANSLATE("Accounts of this PC")).make
			= [state, self](SettingsWindow* window) -> BView* {
				return new UsersPane(window, state, self);
			};
	}
	return page;
}
