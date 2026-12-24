#include "AccountDialogs.h"

#include "Accounts.h"

#include <Button.h>
#include <LayoutBuilder.h>
#include <StringView.h>
#include <TextControl.h>

#include <cstring>


namespace {

static const uint32 kMsgCreate = 'ucre';
static const uint32 kMsgChange = 'ucpw';

// Names the base system or the database already uses. An account with
// one of these names would get no uid of its own.
const char* const kReserved[] = {
	"root", "daemon", "bin", "sys", "sync", "mail", "www-data", "operator",
	"nobody", "postgres", "sshd", "admin", "guest", "system", "shared",
	"display_server", "ailang_system", "registrar", nullptr
};


bool
Blank(const char* text)
{
	return text == nullptr || text[0] == '\0';
}


void
Clear(BTextControl* field)
{
	if (field != nullptr)
		field->SetText("");
}


uint32
DialogFlags()
{
	return B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS
		| B_CLOSE_ON_ESCAPE;
}

}  // namespace


const char*
AccountNameProblem(const char* name, const std::vector<std::string>& taken)
{
	if (Blank(name))
		return "Type a name for the new user.";
	size_t n = strlen(name);
	if (n > 32)
		return "That name is too long. Use 32 characters or fewer.";
	if (name[0] < 'a' || name[0] > 'z')
		return "Start the name with a lowercase letter.";
	for (size_t i = 1; i < n; i++) {
		char c = name[i];
		bool ok = (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
		if (!ok)
			return "Use only lowercase letters, digits and _ in the name.";
	}
	for (int i = 0; kReserved[i] != nullptr; i++) {
		if (strcmp(name, kReserved[i]) == 0)
			return "The system uses that name. Choose another.";
	}
	for (size_t i = 0; i < taken.size(); i++) {
		if (taken[i] == name)
			return "There is already a user with that name.";
	}
	return nullptr;
}


const char*
AccountPasswordProblem(const char* password, const char* again)
{
	if (Blank(password))
		return "Type a password.";
	if (strlen(password) > 64)
		return "That password is too long. Use 64 characters or fewer.";
	if (again == nullptr || strcmp(password, again) != 0)
		return "The two passwords are different. Type them again.";
	return nullptr;
}


void
AccountHideTyping(BTextControl* field)
{
	if (field != nullptr && field->TextView() != nullptr)
		field->TextView()->HideTyping(true);
}


// #pragma mark - NewUserWindow


NewUserWindow::NewUserWindow(BMessenger target,
	const std::vector<std::string>& taken)
	:
	BWindow(BRect(0, 0, 360, 200), "New User", B_TITLED_WINDOW_LOOK,
		B_MODAL_APP_WINDOW_FEEL, DialogFlags()),
	fTarget(target),
	fTaken(taken),
	fName(nullptr),
	fPassword(nullptr),
	fAgain(nullptr),
	fProblem(nullptr)
{
	fName = new BTextControl("name", "Name:", "", nullptr);
	fPassword = new BTextControl("password", "Password:", "", nullptr);
	fAgain = new BTextControl("again", "Password again:", "", nullptr);
	AccountHideTyping(fPassword);
	AccountHideTyping(fAgain);
	fProblem = new BStringView("problem", "");

	BButton* cancel = new BButton("cancel", "Cancel",
		new BMessage(B_QUIT_REQUESTED));
	BButton* create = new BButton("create", "Create User",
		new BMessage(kMsgCreate));

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(new BStringView("intro",
			"The new user signs in with this name and password."))
		.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
			.AddTextControl(fName, 0, 0)
			.AddTextControl(fPassword, 0, 1)
			.AddTextControl(fAgain, 0, 2)
		.End()
		.Add(new BStringView("hint",
			"Names use lowercase letters, digits and _."))
		.Add(fProblem)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(create)
		.End();

	create->MakeDefault(true);
	fName->MakeFocus(true);
	CenterOnScreen();
}


void
NewUserWindow::MessageReceived(BMessage* message)
{
	if (message->what == kMsgCreate) {
		_Create();
		return;
	}
	BWindow::MessageReceived(message);
}


void
NewUserWindow::_Create()
{
	const char* name = fName->Text();
	const char* problem = AccountNameProblem(name, fTaken);
	if (problem == nullptr)
		problem = AccountPasswordProblem(fPassword->Text(), fAgain->Text());
	if (problem != nullptr) {
		fProblem->SetText(problem);
		return;
	}

	BString who(name);
	fProblem->SetText("Creating the user…");
	UpdateIfNeeded();
	bool added = Accounts::Add(name, fPassword->Text());
	Clear(fPassword);
	Clear(fAgain);
	if (!added) {
		fProblem->SetText("The user was not created. Try again.");
		return;
	}

	BMessage done(kMsgAccountsChanged);
	BString text(who);
	text << " can sign in now.";
	done.AddString("status", text.String());
	fTarget.SendMessage(&done);
	Quit();
}


// #pragma mark - PasswordWindow


PasswordWindow::PasswordWindow(BMessenger target, const char* name, bool own)
	:
	BWindow(BRect(0, 0, 360, 200), "Change Password", B_TITLED_WINDOW_LOOK,
		B_MODAL_APP_WINDOW_FEEL, DialogFlags()),
	fTarget(target),
	fName(name != nullptr ? name : ""),
	fOwn(own),
	fCurrent(nullptr),
	fPassword(nullptr),
	fAgain(nullptr),
	fProblem(nullptr)
{
	BString intro;
	if (fOwn) {
		SetTitle("Change Your Password");
		intro << "Type your current password, then the new one twice.";
	} else {
		BString title("Change Password for ");
		title << fName;
		SetTitle(title.String());
		intro << "Type a new password for " << fName << ".";
	}

	if (fOwn)
		fCurrent = new BTextControl("current", "Current password:", "",
			nullptr);
	fPassword = new BTextControl("password", "New password:", "", nullptr);
	fAgain = new BTextControl("again", "New password again:", "", nullptr);
	AccountHideTyping(fCurrent);
	AccountHideTyping(fPassword);
	AccountHideTyping(fAgain);
	fProblem = new BStringView("problem", "");

	BButton* cancel = new BButton("cancel", "Cancel",
		new BMessage(B_QUIT_REQUESTED));
	BButton* change = new BButton("change", "Change Password",
		new BMessage(kMsgChange));

	BGridLayout* grid;
	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(new BStringView("intro", intro.String()))
		.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
			.GetLayout(&grid)
		.End()
		.Add(fProblem)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(change)
		.End();

	int32 row = 0;
	if (fCurrent != nullptr) {
		grid->AddItem(fCurrent->CreateLabelLayoutItem(), 0, row);
		grid->AddItem(fCurrent->CreateTextViewLayoutItem(), 1, row);
		row++;
	}
	grid->AddItem(fPassword->CreateLabelLayoutItem(), 0, row);
	grid->AddItem(fPassword->CreateTextViewLayoutItem(), 1, row);
	row++;
	grid->AddItem(fAgain->CreateLabelLayoutItem(), 0, row);
	grid->AddItem(fAgain->CreateTextViewLayoutItem(), 1, row);

	change->MakeDefault(true);
	if (fCurrent != nullptr)
		fCurrent->MakeFocus(true);
	else
		fPassword->MakeFocus(true);
	CenterOnScreen();
}


void
PasswordWindow::MessageReceived(BMessage* message)
{
	if (message->what == kMsgChange) {
		_Change();
		return;
	}
	BWindow::MessageReceived(message);
}


void
PasswordWindow::_Change()
{
	if (fCurrent != nullptr && Blank(fCurrent->Text())) {
		fProblem->SetText("Type your current password.");
		return;
	}
	const char* problem = AccountPasswordProblem(fPassword->Text(),
		fAgain->Text());
	if (problem != nullptr) {
		fProblem->SetText(problem);
		return;
	}

	fProblem->SetText("Changing the password…");
	UpdateIfNeeded();
	bool changed;
	if (fOwn)
		changed = Accounts::SetOwn(fCurrent->Text(), fPassword->Text());
	else
		changed = Accounts::SetLower(fName.String(), fPassword->Text());
	Clear(fCurrent);
	Clear(fPassword);
	Clear(fAgain);
	if (!changed) {
		if (fOwn) {
			fProblem->SetText("Your current password is not right. "
				"Nothing changed.");
			fCurrent->MakeFocus(true);
		} else {
			fProblem->SetText("The password did not change. Try again.");
			fPassword->MakeFocus(true);
		}
		return;
	}

	BMessage done(kMsgAccountsChanged);
	BString text;
	if (fOwn)
		text << "Your password is changed.";
	else
		text << "The password for " << fName << " is changed.";
	done.AddString("status", text.String());
	fTarget.SendMessage(&done);
	Quit();
}


// #pragma mark - ToolsPasswordWindow


namespace {

static const uint32 kMsgAllowTools = 'utal';

}  // namespace


ToolsPasswordWindow::ToolsPasswordWindow(BMessenger target, const char* name,
	bool enable)
	:
	BWindow(BRect(0, 0, 380, 160), "Command-line tools", B_TITLED_WINDOW_LOOK,
		B_MODAL_APP_WINDOW_FEEL, DialogFlags()),
	fTarget(target),
	fName(name != nullptr ? name : ""),
	fEnable(enable),
	fApplied(false),
	fPassword(nullptr),
	fProblem(nullptr)
{
	BString intro;
	if (fEnable) {
		SetTitle("Allow command-line tools");
		intro << "Type your password. Programs in the tool folders then "
			"run outside FileTree's permissions.";
	} else {
		SetTitle("Turn off command-line tools");
		intro << "Type your password. The links go away. The data stays.";
	}

	fPassword = new BTextControl("password", "Password:", "", nullptr);
	AccountHideTyping(fPassword);
	fProblem = new BStringView("problem", "");

	BButton* cancel = new BButton("cancel", "Cancel",
		new BMessage(B_QUIT_REQUESTED));
	BButton* apply = new BButton("apply", fEnable ? "Allow" : "Turn Off",
		new BMessage(kMsgAllowTools));

	BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(new BStringView("intro", intro.String()))
		.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
			.AddTextControl(fPassword, 0, 0)
		.End()
		.Add(fProblem)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(apply)
		.End();

	apply->MakeDefault(true);
	fPassword->MakeFocus(true);
	CenterOnScreen();
}


void
ToolsPasswordWindow::MessageReceived(BMessage* message)
{
	if (message->what == kMsgAllowTools) {
		_Apply();
		return;
	}
	BWindow::MessageReceived(message);
}


bool
ToolsPasswordWindow::QuitRequested()
{
	if (!fApplied) {
		BMessage cancel(kMsgToolsCancelled);
		fTarget.SendMessage(&cancel);
	}
	return true;
}


void
ToolsPasswordWindow::_Apply()
{
	if (Blank(fPassword->Text())) {
		fProblem->SetText("Type your password.");
		return;
	}
	fProblem->SetText("Checking the password…");
	UpdateIfNeeded();
	const char* mode = fEnable ? "on" : "off";
	bool changed = Accounts::SetTools(mode, fPassword->Text());
	Clear(fPassword);
	if (!changed) {
		fProblem->SetText("That password was not accepted. Nothing changed.");
		fPassword->MakeFocus(true);
		return;
	}

	BMessage done(kMsgToolsApplied);
	if (fEnable) {
		done.AddString("status",
			"Command-line tools are on. Programs in the tool folders "
			"run outside FileTree's permissions.");
	} else {
		done.AddString("status",
			"Command-line tools are off. The links are gone. "
			"The data stays in place.");
	}
	fApplied = true;
	fTarget.SendMessage(&done);
	Quit();
}
