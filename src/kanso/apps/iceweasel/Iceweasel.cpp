/*
 * Deskbar launcher. This process is a Kanso application so Tracker and
 * BRoster can hand it URLs and refs. The engine is the Linux Iceweasel
 * binary. A second launch of that binary does not remote (the GTK remote
 * client is not built), so a URL for an engine that is already running is
 * delivered as B_ARGV_RECEIVED to application/x-vnd.iceweasel. The widget
 * turns that into a remote command line. -new-tab is the command.
 */

#include <app/Application.h>
#include <interface/Alert.h>
#include <app/Messenger.h>
#include <app/Roster.h>
#include <image.h>
#include <OS.h>
#include <storage/Entry.h>
#include <storage/Node.h>
#include <storage/Path.h>
#include <support/String.h>
#include <support/StringList.h>
#include <fs_attr.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <unistd.h>
#include <vector>

static const char* const kSignature = "application/x-vnd.Kanso-Iceweasel";
static const char* const kEngineSignature = "application/x-vnd.iceweasel";
static const char* const kEngine = "/usr/lib/iceweasel/iceweasel";

class Launcher : public BApplication {
public:
	Launcher()
		: BApplication(kSignature),
		  fReady(false)
	{
	}

	void ArgvReceived(int32 argc, char** argv) override
	{
		TakeArgv(argc, argv);
		if (fReady)
			OpenCollected();
	}

	void RefsReceived(BMessage* message) override
	{
		entry_ref ref;
		for (int32 i = 0; message->FindRef("refs", i, &ref) == B_OK; i++)
			AddRef(ref);
		BString url;
		for (int32 i = 0; message->FindString("url", i, &url) == B_OK; i++)
			AddUrl(url.String());
		if (fReady)
			OpenCollected();
	}

	void ReadyToRun() override
	{
		fReady = true;
		OpenCollected();
		Quit();
	}

private:
	void AddUrl(const char* url)
	{
		if (url != NULL && url[0] != '\0')
			fUrls.Add(BString(url));
	}

	void AddPass(const char* arg)
	{
		if (arg != NULL && arg[0] != '\0')
			fPass.Add(BString(arg));
	}

	void TakeArgv(int32 argc, char** argv)
	{
		for (int32 i = 1; i < argc; i++) {
			const char* arg = argv[i];
			if (arg == NULL || arg[0] == '\0')
				continue;
			// B_ARGV_RECEIVED "be:url" <url>, and the same pair on the
			// command line. open(1) does not insert the token: BUrl hands
			// the roster the URL alone.
			if (strcmp(arg, "be:url") == 0 && i + 1 < argc) {
				AddUrl(argv[++i]);
				continue;
			}
			if (strcmp(arg, "-new-tab") == 0 && i + 1 < argc) {
				AddUrl(argv[++i]);
				continue;
			}
			BEntry entry(arg, true);
			if (entry.Exists()) {
				entry_ref ref;
				if (entry.GetRef(&ref) == B_OK)
					AddRef(ref);
				continue;
			}
			if (arg[0] != '-' && strchr(arg, ':') != NULL) {
				AddUrl(arg);
				continue;
			}
			AddPass(arg);
		}
	}

	void AddRef(const entry_ref& ref)
	{
		BNode node(&ref);
		if (node.InitCheck() == B_OK) {
			char url[2048];
			ssize_t n = node.ReadAttr("META:url", B_STRING_TYPE, 0, url,
				sizeof(url) - 1);
			if (n > 0) {
				url[n] = '\0';
				AddUrl(url);
				return;
			}
		}
		BPath path(&ref);
		if (path.InitCheck() != B_OK)
			return;
		BString file("file://");
		file += path.Path();
		AddUrl(file.String());
	}

	bool EngineRunning() const
	{
		return be_roster->IsRunning(kEngineSignature);
	}

	bool SendArgv(const std::vector<const char*>& argv) const
	{
		BMessenger messenger(kEngineSignature);
		if (!messenger.IsValid())
			return false;
		BMessage message(B_ARGV_RECEIVED);
		message.AddInt32("argc", (int32)argv.size());
		for (const char* arg : argv)
			message.AddString("argv", arg);
		char cwd[B_PATH_NAME_LENGTH];
		if (getcwd(cwd, sizeof(cwd)) != NULL)
			message.AddString("cwd", cwd);
		return messenger.SendMessage(&message) == B_OK;
	}

	void SendTabs() const
	{
		// The engine ignores its first B_ARGV_RECEIVED, because a
		// roster launch repeats the process arguments. A load_image
		// start has no first message, so a one-argument primer takes
		// that skip. An engine that already consumed it ignores the
		// primer (argc is 1) and opens the tab from the next message.
		SendArgv({"iceweasel"});
		for (int32 i = 0; i < fUrls.CountStrings(); i++) {
			BString url = fUrls.StringAt(i);
			fprintf(stderr, "Iceweasel: -new-tab %s\n", url.String());
			SendArgv({"iceweasel", "-new-tab", url.String()});
		}
	}

	// The launcher has no window of its own. Without this alert a click on
	// Iceweasel does nothing that the person can see.
	void ShowMissingEngine()
	{
		char text[256];
		snprintf(text, sizeof(text),
			"Iceweasel cannot start: the browser engine %s is not installed.\n\n"
			"Install Iceweasel from App Store.", kEngine);
		BAlert* alert = new BAlert("Iceweasel", text, "OK", NULL, NULL,
			B_WIDTH_AS_USUAL, B_STOP_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go();
	}

	void StartEngine()
	{
		if (!BEntry(kEngine).Exists()) {
			fprintf(stderr, "Iceweasel: %s is not installed\n", kEngine);
			ShowMissingEngine();
			return;
		}
		// The engine runs jailed (JAIL-001): kanso-jaild takes arguments as
		// data only, so each URL is one positional argument and options
		// are not passed. StringAt() returns a temporary: copy every URL
		// before taking pointers, and do not grow the copies afterwards.
		for (int32 i = 0; i < fPass.CountStrings(); i++) {
			fprintf(stderr, "Iceweasel: option %s not passed to the jail\n",
				fPass.StringAt(i).String());
		}
		std::vector<BString> urls;
		urls.reserve(fUrls.CountStrings());
		for (int32 i = 0; i < fUrls.CountStrings(); i++)
			urls.push_back(fUrls.StringAt(i));

		std::vector<const char*> args;
		args.push_back(kEngine);
		for (const BString& url : urls) {
			args.push_back(url.String());
			fprintf(stderr, "Iceweasel: start %s\n", url.String());
		}
		args.push_back(NULL);
		thread_id thread = load_image((int32)args.size() - 1, args.data(),
			const_cast<const char**>(environ));
		if (thread >= B_OK)
			resume_thread(thread);
		else {
			fprintf(stderr, "Iceweasel: could not start %s (error %d)\n",
				kEngine, static_cast<int>(thread));
		}
	}

	void OpenCollected()
	{
		if (fUrls.CountStrings() == 0 && fPass.CountStrings() == 0) {
			if (EngineRunning()) {
				BMessenger messenger(kEngineSignature);
				if (messenger.IsValid())
					messenger.SendMessage(B_SILENT_RELAUNCH);
				return;
			}
			StartEngine();
			return;
		}
		if (fPass.CountStrings() == 0 && EngineRunning()) {
			SendTabs();
			return;
		}
		StartEngine();
	}

	bool fReady;
	BStringList fUrls;
	BStringList fPass;
};

int main()
{
	Launcher app;
	app.Run();
	return 0;
}
