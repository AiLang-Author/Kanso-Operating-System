#include "WifiJoin.h"

#include <string.h>

#include <Alert.h>
#include <Button.h>
#include <Catalog.h>
#include <LayoutBuilder.h>
#include <OS.h>
#include <String.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "WifiJoin"


namespace {

class PasswordWindow : public BWindow {
public:
	PasswordWindow(const char* name)
		:
		BWindow(BRect(0, 0, 360, 80), B_TRANSLATE("Join network"),
			B_MODAL_WINDOW,
			B_NOT_RESIZABLE | B_CLOSE_ON_ESCAPE | B_AUTO_UPDATE_SIZE_LIMITS),
		fSemaphore(-1),
		fStatus(B_CANCELED)
	{
		fPassword = new BTextControl("password", B_TRANSLATE("Password:"),
			"", NULL);
		fPassword->TextView()->HideTyping(true);

		BString label(B_TRANSLATE("Password for \"%name%\"."));
		label.ReplaceAll("%name%", name == NULL ? "" : name);

		BButton* cancel = new BButton(B_TRANSLATE("Cancel"),
			new BMessage('cncl'));
		BButton* join = new BButton(B_TRANSLATE("Join"), new BMessage('join'));

		BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_HALF_ITEM_SPACING)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(new BStringView("prompt", label.String()))
			.Add(fPassword)
			.AddGroup(B_HORIZONTAL, B_USE_HALF_ITEM_SPACING)
				.AddGlue()
				.Add(cancel)
				.Add(join)
			.End();

		fPassword->MakeFocus(true);
		SetDefaultButton(join);
		ResizeToPreferred();
		CenterOnScreen();
	}

	status_t Go(BString& password)
	{
		fSemaphore = create_sem(0, "wifi-password");
		if (fSemaphore < B_OK) {
			if (Lock())
				Quit();
			return B_NO_MEMORY;
		}
		fStatus = B_CANCELED;
		Show();
		while (acquire_sem(fSemaphore) == B_INTERRUPTED)
			;
		if (fStatus == B_OK)
			password = fPassword->Text();
		if (Lock())
			Quit();
		return fStatus;
	}

	void MessageReceived(BMessage* message)
	{
		if (message->what == 'join' || message->what == 'cncl') {
			fStatus = message->what == 'join' ? B_OK : B_CANCELED;
			delete_sem(fSemaphore);
			fSemaphore = -1;
			return;
		}
		BWindow::MessageReceived(message);
	}

	bool QuitRequested()
	{
		if (fSemaphore >= 0) {
			fStatus = B_CANCELED;
			delete_sem(fSemaphore);
			fSemaphore = -1;
		}
		return false;
	}

private:
	BTextControl*	fPassword;
	sem_id			fSemaphore;
	status_t		fStatus;
};


void
ShowFailure(const char* name, status_t status)
{
	BString text;
	if (status == B_PERMISSION_DENIED)
		text = B_TRANSLATE("The password was not accepted.");
	else if (status == B_TIMED_OUT)
		text = B_TRANSLATE("Could not join the network.");
	else {
		text = B_TRANSLATE("Could not join wireless network:\n");
		text << strerror(status);
	}
	BAlert* alert = new BAlert(name == NULL ? "" : name, text.String(),
		B_TRANSLATE("OK"), NULL, NULL, B_WIDTH_AS_USUAL, B_STOP_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}

} // namespace


status_t
JoinWirelessFromMenu(const char* device, const char* name,
	const BNetworkAddress& address)
{
	(void)address;
	if (device == NULL || name == NULL || name[0] == '\0')
		return B_BAD_VALUE;

	BNetworkDevice wireless(device);
	wireless_network network;
	const char* password = NULL;
	BString owned;
	if (wireless.GetNetwork(name, network) == B_OK
		&& (network.flags & B_NETWORK_IS_ENCRYPTED) != 0) {
		PasswordWindow* window = new PasswordWindow(name);
		status_t asked = window->Go(owned);
		if (asked != B_OK)
			return asked;
		password = owned.String();
	}

	status_t status = wireless.JoinNetwork(name, password);
	if (status != B_OK)
		ShowFailure(name, status);
	return status;
}
