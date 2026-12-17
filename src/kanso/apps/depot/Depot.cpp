#include "DepotWindow.h"

#include <Application.h>

#include <stdio.h>
#include <unistd.h>

class DepotApp : public BApplication {
public:
	DepotApp()
		:
		BApplication("application/x-vnd.Kanso-Depot")
	{
		DepotWindow* window = new DepotWindow();
		window->Show();
	}
};

int
main()
{
	// The store never installs as root and never opens Postgres.
	if (geteuid() == 0) {
		fprintf(stderr, "Depot does not run as root\n");
		return 1;
	}
	DepotApp app;
	app.Run();
	return 0;
}
