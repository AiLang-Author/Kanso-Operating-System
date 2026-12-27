#include "Password.h"

#include <Button.h>
#include <LayoutBuilder.h>
#include <StringView.h>
#include <TextControl.h>

#include <pwd.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

namespace {

bool
UserOk(const char* user)
{
	if (user == nullptr || user[0] == '\0')
		return false;
	size_t n = strlen(user);
	if (n > 32)
		return false;
	for (size_t i = 0; i < n; i++) {
		char ch = user[i];
		if ((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z')
			|| (ch >= '0' && ch <= '9') || ch == '_')
			continue;
		return false;
	}
	return true;
}

bool
PassOk(const char* pass)
{
	if (pass == nullptr || pass[0] == '\0')
		return false;
	size_t n = strlen(pass);
	if (n > 128)
		return false;
	for (size_t i = 0; i < n; i++) {
		if (pass[i] == '\n' || pass[i] == '\r')
			return false;
	}
	return true;
}

}  // namespace

PasswordWindow::PasswordWindow(BWindow* parent, const char* note)
	:
	BWindow(BRect(0, 0, 380, 160), "Password", B_TITLED_WINDOW_LOOK,
		B_MODAL_APP_WINDOW_FEEL,
		B_NOT_RESIZABLE | B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
	fParent(parent),
	fUser(nullptr),
	fPass(nullptr),
	fProblem(nullptr),
	fOk(nullptr),
	fSem(-1),
	fResult(B_CANCELED)
{
	fUser = new BTextControl("user", "Name:", "", nullptr);
	fPass = new BTextControl("pass", "Password:", "", nullptr);
	fProblem = new BStringView("problem", "");
	fOk = new BButton("ok", "OK", new BMessage('pwok'));
	BButton* cancel = new BButton("cancel", "Cancel", new BMessage('pwno'));
	fOk->MakeDefault(true);

	struct passwd* pw = getpwuid(getuid());
	if (pw != nullptr && UserOk(pw->pw_name))
		fUser->SetText(pw->pw_name);

	BStringView* about = new BStringView("note", note);
	if (note[0] == '\0')
		about->Hide();
	BLayoutBuilder::Group<>(this, B_VERTICAL)
		.SetInsets(B_USE_WINDOW_INSETS)
		.Add(about)
		.Add(fUser)
		.Add(fPass)
		.Add(fProblem)
		.AddGroup(B_HORIZONTAL)
			.AddGlue()
			.Add(cancel)
			.Add(fOk)
		.End();

	if (parent != nullptr) {
		BRect frame = parent->Frame();
		MoveTo(frame.left + 80, frame.top + 80);
	}
	fSem = create_sem(0, "depot password");
}

void
PasswordWindow::Show()
{
	if (fPass->TextView() != nullptr)
		fPass->TextView()->HideTyping(true);
	fUser->MakeFocus(true);
	BWindow::Show();
}

bool
PasswordWindow::Accept()
{
	if (!UserOk(fUser->Text())) {
		fProblem->SetText(
			"Use a name of letters, digits, and underscore, up to 32.");
		return false;
	}
	if (!PassOk(fPass->Text())) {
		fProblem->SetText("Use a password of 1 to 128 characters.");
		return false;
	}
	return true;
}

void
PasswordWindow::MessageReceived(BMessage* message)
{
	if (message->what == 'pwno') {
		fResult = B_CANCELED;
		release_sem(fSem);
		return;
	}
	if (message->what == 'pwok') {
		if (!Accept())
			return;
		fResult = B_OK;
		release_sem(fSem);
		return;
	}
	BWindow::MessageReceived(message);
}

bool
PasswordWindow::QuitRequested()
{
	fResult = B_CANCELED;
	release_sem(fSem);
	return false;
}

status_t
PasswordWindow::Go(char* user, size_t user_cap, char* pass, size_t pass_cap)
{
	if (user == nullptr || pass == nullptr || user_cap < 2 || pass_cap < 2
		|| fSem < B_OK)
		return B_BAD_VALUE;
	user[0] = '\0';
	pass[0] = '\0';
	Show();
	status_t waited;
	do {
		waited = acquire_sem(fSem);
	} while (waited == B_INTERRUPTED);
	if (!Lock())
		return B_ERROR;
	status_t result = fResult;
	if (result == B_OK) {
		snprintf(user, user_cap, "%s", fUser->Text());
		snprintf(pass, pass_cap, "%s", fPass->Text());
	}
	fUser->SetText("");
	fPass->SetText("");
	Quit();
	return result;
}
