// A no-net app. jaild (or kanso-nonet-check --launch) installs the seccomp
// filter and fexecve's this program. It opens a window, reads the file
// named on the command line, and connect()s to 1.1.1.1:443.
//
//   kanso-nonet-probe <file>
//
// Exit 0 when the window was accepted, the read returned bytes, and the
// connect failed. Stays out of /usr/bin.

#include <Application.h>
#include <File.h>
#include <OS.h>
#include <Rect.h>
#include <Window.h>

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

namespace {

bool
ConnectFails()
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		printf("connect 1.1.1.1:443 fail\n");
		return errno == EAFNOSUPPORT;
	}
	struct sockaddr_in in;
	memset(&in, 0, sizeof(in));
	in.sin_family = AF_INET;
	in.sin_port = htons(443);
	if (inet_pton(AF_INET, "1.1.1.1", &in.sin_addr) != 1) {
		close(fd);
		printf("connect 1.1.1.1:443 fail\n");
		return false;
	}
	int rc = connect(fd, reinterpret_cast<struct sockaddr*>(&in), sizeof(in));
	close(fd);
	printf("connect 1.1.1.1:443 %s\n", rc == 0 ? "ok" : "fail");
	return rc != 0;
}

class ProbeApp : public BApplication {
public:
	explicit ProbeApp(const char* path)
		:
		BApplication("application/x-vnd.Kanso-NoNetProbe"),
		fPath(path),
		fOk(false)
	{
	}

	void ReadyToRun() override
	{
		BWindow* window = new BWindow(BRect(120, 120, 420, 220), "No net",
			B_TITLED_WINDOW, B_QUIT_ON_WINDOW_CLOSE);
		window->Show();
		// No app_server link leaves the looper unstarted. Sync waits for
		// a running looper, so it runs only after Show started one.
		bool windowOk = window->Thread() >= B_OK;
		if (windowOk)
			window->Sync();
		printf("window %s\n", windowOk ? "ok" : "fail");

		BFile file(fPath, B_READ_ONLY);
		char buf[64];
		ssize_t n = -1;
		if (file.InitCheck() == B_OK)
			n = file.Read(buf, sizeof(buf));
		bool readOk = n > 0;
		printf("users %s %s\n", fPath, readOk ? "ok" : "fail");

		bool connectFailed = ConnectFails();
		fOk = windowOk && readOk && connectFailed;
		PostMessage(B_QUIT_REQUESTED);
	}

	bool QuitRequested() override
	{
		return true;
	}

	bool Ok() const
	{
		return fOk;
	}

private:
	const char* fPath;
	bool fOk;
};

}  // namespace

int
main(int argc, char** argv)
{
	if (argc != 2) {
		fprintf(stderr, "kanso-nonet-probe: usage: kanso-nonet-probe <file>\n");
		return 2;
	}
	alarm(8);
	ProbeApp* app = new ProbeApp(argv[1]);
	app->Run();
	bool ok = app->Ok();
	delete app;
	return ok ? 0 : 1;
}
