#include "Users.h"

#include "Accounts.h"
#include "UsersWindow.h"

#include <Roster.h>

#include <cstdlib>
#include <cstring>
#include <unistd.h>


Users::Users()
	:
	BApplication("application/x-vnd.Kanso-Users")
{
}


Users::~Users()
{
}


void
Users::ReadyToRun()
{
	const char* automatic = getenv("KANSO_ACCOUNTS_AUTO");
	bool launched = automatic != nullptr && automatic[0] != '\0'
		&& strcmp(automatic, "0") != 0;

	AccountStatus status = Accounts::Status();
	if (launched && (!status.ok || status.setup || !status.admin)) {
		usleep(600000);
		PostMessage(B_QUIT_REQUESTED);
		return;
	}

	// Settings has the accounts. This program is only the window that replaces
	// the factory password on a new PC.
	if (!status.ok || status.setup || !status.admin) {
		const char* tab = "users";
		be_roster->Launch("application/x-vnd.Kanso-Settings", 1, &tab);
		PostMessage(B_QUIT_REQUESTED);
		return;
	}

	UsersWindow* window = new UsersWindow(kAccountSetup, status.name.c_str());
	window->Show();
}


int
main(int argc, char** argv)
{
	(void)argc;
	(void)argv;
	Users app;
	app.Run();
	return 0;
}
