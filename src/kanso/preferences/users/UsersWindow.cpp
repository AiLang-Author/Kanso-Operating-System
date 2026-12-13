#include "UsersWindow.h"

#include "AccountDialogs.h"
#include "Accounts.h"

#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextControl.h>

#include <cstring>


class AccountItem : public BStringItem {
public:
								AccountItem(const char* name, bool admin);
			const char*			AccountName() const;
			bool				IsAdmin() const;

private:
			BString				fName;
			bool				fAdmin;
};


AccountItem::AccountItem(const char* name, bool admin)
	:
	BStringItem(""),
	fName(name != nullptr ? name : ""),
	fAdmin(admin)
{
	BString label(fName);
	if (fAdmin)
		label << "  —  Administrator";
	SetText(label.String());
}


const char*
AccountItem::AccountName() const
{
	return fName.String();
}


bool
AccountItem::IsAdmin() const
{
	return fAdmin;
}


namespace {

// guest is switched off when setup finishes. It stays out of the list.
const char kHiddenAccount[] = "guest";

}  // namespace


UsersWindow::UsersWindow(account_mode mode, const char* session,
	const char* status)
	:
	BWindow(BRect(80, 60, 520, 400), "Users", B_TITLED_WINDOW,
		B_AUTO_UPDATE_SIZE_LIMITS | B_NOT_ZOOMABLE),
	fMode(mode),
	fSession(session != nullptr ? session : ""),
	fHandingOff(false),
	fList(nullptr),
	fNewUser(nullptr),
	fPassword(nullptr),
	fDelete(nullptr),
	fFactoryPass(nullptr),
	fFactoryAgain(nullptr),
	fStatus(nullptr)
{
	fStatus = new BStringView("status", "");

	if (mode == kAccountSetup)
		_BuildWelcome();
	else if (mode == kAccountAdmin || mode == kAccountSelf)
		_BuildList();
	else
		_BuildOffline();

	if (fList != nullptr) {
		fList->SetTarget(this);
		fList->SetSelectionMessage(new BMessage(kMsgSelect));
		fList->SetInvocationMessage(new BMessage(kMsgPassword));
		_Reload();
		_SelectName(fSession.String());
	}
	if (status != nullptr)
		_Say(status);
	ResizeToPreferred();
	CenterOnScreen();
}


UsersWindow::~UsersWindow()
{
}


bool
UsersWindow::QuitRequested()
{
	if (!fHandingOff)
		be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}


void
UsersWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgNewUser:
			_OnNewUser();
			break;
		case kMsgPassword:
			_OnPassword();
			break;
		case kMsgDelete:
			_OnDelete();
			break;
		case kMsgSetFactory:
			_OnSetFactory();
			break;
		case kMsgSelect:
			_SyncButtons();
			break;
		case kMsgAccountsChanged:
		{
			BString keep;
			AccountItem* item = _Selected();
			if (item != nullptr)
				keep = item->AccountName();
			_Reload();
			_SelectName(keep.String());
			_Say(message->GetString("status", ""));
			break;
		}
		default:
			BWindow::MessageReceived(message);
			break;
	}
}


void
UsersWindow::_BuildWelcome()
{
	SetTitle("Welcome to Kanso");

	fFactoryPass = new BTextControl("new", "New password:", "", nullptr);
	fFactoryAgain = new BTextControl("again", "New password again:", "",
		nullptr);
	AccountHideTyping(fFactoryPass);
	AccountHideTyping(fFactoryAgain);

	BButton* set = new BButton("set", "Set Password",
		new BMessage(kMsgSetFactory));

	BString who("The ");
	who << fSession << " account still has the factory password.";

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(new BStringView("line1", who.String()))
		.Add(new BStringView("line2",
			"Choose a new one to finish setting up this computer."))
		.AddStrut(B_USE_SMALL_SPACING)
		.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
			.AddTextControl(fFactoryPass, 0, 0)
			.AddTextControl(fFactoryAgain, 0, 1)
		.End()
		.Add(fStatus)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(set)
		.End();

	set->MakeDefault(true);
	fFactoryPass->MakeFocus(true);
}


void
UsersWindow::_BuildList()
{
	bool admin = fMode == kAccountAdmin;

	fList = new BListView("users", B_SINGLE_SELECTION_LIST);
	fList->SetExplicitMinSize(BSize(260, 160));
	BScrollView* scroll = new BScrollView("users-scroll", fList, 0, false,
		true);

	fPassword = new BButton("password", "Change Password…",
		new BMessage(kMsgPassword));
	if (admin) {
		fNewUser = new BButton("new", "New User…", new BMessage(kMsgNewUser));
		fDelete = new BButton("delete", "Delete User…",
			new BMessage(kMsgDelete));
	}

	BString who("Signed in as ");
	who << fSession;
	if (admin)
		who << ", the administrator.";
	else
		who << ".";

	BGroupLayout* buttons;
	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(new BStringView("who", who.String()))
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(scroll)
			.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING)
				.GetLayout(&buttons)
				.AddGlue()
			.End()
		.End()
		.Add(fStatus);

	int32 at = 0;
	if (fNewUser != nullptr)
		buttons->AddView(at++, fNewUser);
	buttons->AddView(at++, fPassword);
	if (fDelete != nullptr)
		buttons->AddView(at++, fDelete);
}


void
UsersWindow::_BuildOffline()
{
	fStatus->SetText("The account service is not answering. "
		"Try again in a moment.");
	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(fStatus);
}


bool
UsersWindow::_Reload()
{
	if (fList == nullptr)
		return false;
	fList->DeselectAll();
	for (int32 i = fList->CountItems() - 1; i >= 0; i--)
		delete fList->RemoveItem(i);
	fAllNames.clear();

	if (fMode != kAccountAdmin) {
		// Only the administrator may list everyone.
		fList->AddItem(new AccountItem(fSession.String(), false));
		_SyncButtons();
		return true;
	}

	std::vector<AccountRow> rows;
	if (!Accounts::List(&rows)) {
		_Say("The account service is not answering. Try again in a moment.");
		_SyncButtons();
		return false;
	}
	for (size_t i = 0; i < rows.size(); i++) {
		fAllNames.push_back(rows[i].name);
		if (rows[i].name == kHiddenAccount)
			continue;
		fList->AddItem(new AccountItem(rows[i].name.c_str(), rows[i].admin));
	}
	_SyncButtons();
	return true;
}


void
UsersWindow::_SelectName(const char* name)
{
	if (fList == nullptr || name == nullptr)
		return;
	for (int32 i = 0; i < fList->CountItems(); i++) {
		AccountItem* item = static_cast<AccountItem*>(fList->ItemAt(i));
		if (strcmp(item->AccountName(), name) == 0) {
			fList->Select(i);
			fList->ScrollToSelection();
			break;
		}
	}
	_SyncButtons();
}


bool
UsersWindow::_IsSelf(AccountItem* item) const
{
	return item != nullptr && fSession == item->AccountName();
}


void
UsersWindow::_SyncButtons()
{
	AccountItem* item = _Selected();
	if (fPassword != nullptr)
		fPassword->SetEnabled(item != nullptr);
	if (fDelete != nullptr) {
		bool removable = item != nullptr && !item->IsAdmin() && !_IsSelf(item);
		fDelete->SetEnabled(removable);
	}
}


void
UsersWindow::_Say(const char* text)
{
	if (fStatus != nullptr)
		fStatus->SetText(text != nullptr ? text : "");
}


AccountItem*
UsersWindow::_Selected()
{
	if (fList == nullptr)
		return nullptr;
	int32 index = fList->CurrentSelection();
	if (index < 0)
		return nullptr;
	return static_cast<AccountItem*>(fList->ItemAt(index));
}


void
UsersWindow::_OnNewUser()
{
	if (fMode != kAccountAdmin)
		return;
	_Say("");
	NewUserWindow* window = new NewUserWindow(BMessenger(this), fAllNames);
	window->Show();
}


void
UsersWindow::_OnPassword()
{
	AccountItem* item = _Selected();
	if (item == nullptr)
		return;
	_Say("");
	bool own = _IsSelf(item);
	if (!own && fMode != kAccountAdmin)
		return;
	PasswordWindow* window = new PasswordWindow(BMessenger(this),
		item->AccountName(), own);
	window->Show();
}


void
UsersWindow::_OnDelete()
{
	AccountItem* item = _Selected();
	if (item == nullptr || item->IsAdmin() || _IsSelf(item))
		return;
	BString name(item->AccountName());
	BString text("Delete ");
	text << name << "?\n\n" << name
		<< "'s files are deleted too. This cannot be undone.";
	BAlert* alert = new BAlert("delete", text.String(), "Cancel",
		"Delete User", nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	alert->SetShortcut(0, B_ESCAPE);
	if (alert->Go() != 1)
		return;
	if (!Accounts::Remove(name.String())) {
		_Say("The user was not deleted. Try again.");
		return;
	}
	_Reload();
	BString done(name);
	done << " is deleted.";
	_Say(done.String());
}


void
UsersWindow::_OnSetFactory()
{
	const char* problem = AccountPasswordProblem(fFactoryPass->Text(),
		fFactoryAgain->Text());
	if (problem != nullptr) {
		_Say(problem);
		return;
	}
	_Say("Setting the password…");
	UpdateIfNeeded();
	bool finished = Accounts::Finish(fSession.String(), fFactoryPass->Text());
	fFactoryPass->SetText("");
	fFactoryAgain->SetText("");
	if (!finished) {
		_Say("The password did not change. Try again.");
		fFactoryPass->MakeFocus(true);
		return;
	}

	BString status("Setup is finished. ");
	status << fSession << " now signs in with the new password.";
	UsersWindow* next = new UsersWindow(kAccountAdmin, fSession.String(),
		status.String());
	next->Show();
	fHandingOff = true;
	Quit();
}
