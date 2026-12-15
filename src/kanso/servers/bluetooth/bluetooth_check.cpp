// Proves the Bluetooth server without a pointer grab.
// Installed at /usr/lib/kanso/bluetooth_check so Deskbar does not menu it.
#include <Application.h>
#include <Messenger.h>
#include <OS.h>

#include <bt_server.h>

#include <stdio.h>
#include <string.h>


namespace {

void
Report(const char* text)
{
	fprintf(stderr, "bluetooth_check: %s\n", text);
	fflush(stderr);
}


bool
WaitServer()
{
	for (int i = 0; i < 50; i++) {
		BMessenger server(BTSV_SIGNATURE_TYPE);
		if (server.IsValid())
			return true;
		snooze(100000);
	}
	return false;
}


class CheckApp : public BApplication {
public:
	CheckApp()
		:
		BApplication("application/x-vnd.Kanso-bluetooth_check"),
		fResult(1)
	{
	}

	void ReadyToRun() override
	{
		if (!WaitServer()) {
			Report("bluetooth server is not running");
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		BMessenger server(BTSV_SIGNATURE_TYPE);
		BMessage ask(BTSV_GET_STATE);
		BMessage reply;
		if (server.SendMessage(&ask, &reply) != B_OK) {
			Report("no reply");
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		const char* detail = "";
		reply.FindString("detail", &detail);
		int32 version = reply.FindInt32("version");
		int32 revision = reply.FindInt32("revision");
		int32 count = reply.FindInt32("count");
		fprintf(stderr,
			"bluetooth_check: mgmt version %d revision %d adapters %d\n",
			version, revision, count);
		fprintf(stderr, "bluetooth_check: %s\n", detail);
		fflush(stderr);
		if (reply.what != 'okok') {
			fResult = 1;
			PostMessage(B_QUIT_REQUESTED);
			return;
		}
		if (count == 0) {
			BMessage power(BTSV_SET_POWERED);
			power.AddBool("powered", true);
			BMessage powerReply;
			if (server.SendMessage(&power, &powerReply) != B_OK) {
				Report("power request was not delivered");
				PostMessage(B_QUIT_REQUESTED);
				return;
			}
			const char* powerDetail = "";
			powerReply.FindString("detail", &powerDetail);
			fprintf(stderr, "bluetooth_check: power %s\n", powerDetail);
			fflush(stderr);
			if (powerReply.what == 'okok'
				|| strstr(powerDetail, "No Bluetooth adapter") == NULL) {
				Report("power control did not report the missing adapter");
				PostMessage(B_QUIT_REQUESTED);
				return;
			}
		} else {
			const char* address = "";
			const char* name = "";
			reply.FindString("address", &address);
			reply.FindString("name", &name);
			fprintf(stderr, "bluetooth_check: hci%d %s %s\n",
				reply.FindInt32("index"), name, address);
			fflush(stderr);
		}
		fResult = 0;
		PostMessage(B_QUIT_REQUESTED);
	}

	int Result() const
	{
		return fResult;
	}

private:
	int fResult;
};

}  // namespace


int
main()
{
	CheckApp app;
	app.Run();
	return app.Result();
}
