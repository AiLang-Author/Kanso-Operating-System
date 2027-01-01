// kanso-vscode-window [folder]: the program of the vscode catalog row.
//
// kanso-jaild starts it inside VS Code's jail. It becomes Chromium, showing
// the account's own VS Code server and nothing else. The jail refuses
// options from the caller, so Chromium's are fixed here.
//
// The folder is a name for the server, which is outside the jail. Nothing
// here opens it.
//
// --no-sandbox: Chromium's own sandbox needs user namespaces or a setuid
// helper, and a jail has neither (SANDBOX.md, J4). The jail is the wall
// around this browser. Never use this program for the web.

#include "jail_fence.h"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unistd.h>

namespace {

constexpr char kFolder[] = "/usr/lib/kanso/chromium";
constexpr char kChrome[] = "/usr/lib/kanso/chromium/chrome";

std::string
Escaped(const char* text)
{
	std::string out;
	for (const char* p = text; *p != '\0'; p++) {
		unsigned char c = static_cast<unsigned char>(*p);
		if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || strchr("/-_.~", c) != nullptr) {
			out += static_cast<char>(c);
			continue;
		}
		char hex[4];
		snprintf(hex, sizeof(hex), "%%%02X", c);
		out += hex;
	}
	return out;
}

}  // namespace

int
main(int argc, char** argv)
{
	// Outside its jail this would be a browser with no sandbox at all.
	const char* id = getenv("KANSO_SANDBOX_ID");
	if (id == nullptr || strcmp(id, "vscode") != 0) {
		fprintf(stderr, "kanso-vscode-window: runs only in its jail\n");
		return 1;
	}
	int port = kanso::jail::VSCodePort(getuid());
	if (port == 0) {
		fprintf(stderr, "kanso-vscode-window: no port for this account\n");
		return 1;
	}
	if (argc > 2 || (argc == 2 && argv[1][0] != '/')) {
		fprintf(stderr, "usage: kanso-vscode-window [/folder]\n");
		return 2;
	}
	std::string app = "--app=http://127.0.0.1:" + std::to_string(port) + "/";
	if (argc == 2)
		app += "?folder=" + Escaped(argv[1]);
	setenv("LD_LIBRARY_PATH", kFolder, 1);
	setenv("GOOGLE_API_KEY", "no", 1);
	execl(kChrome, kChrome, "--no-sandbox", "--in-process-gpu",
		"--disable-gpu", "--no-first-run", "--user-data-dir=/root/chromium",
		app.c_str(), static_cast<char*>(nullptr));
	perror("kanso-vscode-window: Chromium");
	return 127;
}
