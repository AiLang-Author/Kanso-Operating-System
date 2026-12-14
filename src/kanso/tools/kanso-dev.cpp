// kanso-dev on|off|status (guest: /usr/bin/kanso-dev)
//
// DEV MODE without kanso.dev on the kernel command line. While it is on,
// kanso-home-setup links the account's agent state (.claude, .grok,
// .local/bin, ...) from /users/<name> into ext4 /data/users/<name>, and
// THOSE LINKS BYPASS FILETREE (docs/plan/FILETREE_KERNEL_VIEW.md).
//
// on and off ask for the account's password, as sudo does: from the
// terminal without echo, or the first line of stdin when stdin is not a
// terminal. The request goes to PID 1's account gate
// (\0kanso/init/accounts), which runs kanso-accounts as root on the
// connection. That helper takes only the signed-in admin account with
// its own password, and keeps root's marker /data/kanso/dev/<name> while
// dev mode is on. Then this command runs kanso-home-setup, so the links
// come or go at once.
//
// The password is a deliberate switch, not a wall: the account owns
// /data/users/<name> and could link it by hand. It keeps a program or an
// agent from turning dev mode on without the person.
//
// Tests: KANSO_ACCOUNTS_SOCKET (another abstract name), KANSO_HOME_SETUP,
// KANSO_DEV_DIR, KANSO_CMDLINE.

#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <termios.h>
#include <unistd.h>

#include <string>

namespace {

std::string
EnvOr(const char* name, const char* fallback)
{
	const char* value = getenv(name);
	return value != nullptr && value[0] != '\0' ? value : fallback;
}

std::string
AccountName()
{
	struct passwd* pw = getpwuid(getuid());
	return pw != nullptr ? pw->pw_name : "";
}

bool
CmdlineHasDev()
{
	std::string path = EnvOr("KANSO_CMDLINE", "/proc/cmdline");
	FILE* file = fopen(path.c_str(), "re");
	if (file == nullptr)
		return false;
	char word[256];
	bool found = false;
	while (fscanf(file, "%255s", word) == 1) {
		if (strcmp(word, "kanso.dev") == 0)
			found = true;
	}
	fclose(file);
	return found;
}

std::string
MarkerPath(const std::string& name)
{
	return EnvOr("KANSO_DEV_DIR", "/data/kanso/dev") + "/" + name;
}

// The marker counts only as kanso-accounts leaves it: a root-owned file.
bool
MarkerOn(const std::string& name)
{
	struct stat st;
	if (lstat(MarkerPath(name).c_str(), &st) != 0)
		return false;
	return S_ISREG(st.st_mode) && st.st_uid == 0;
}

// The password, without its newline. From the terminal without echo, or
// stdin's first line when stdin is not a terminal. false when none.
bool
ReadPassword(const std::string& name, std::string* password)
{
	password->clear();
	if (!isatty(STDIN_FILENO)) {
		int ch;
		while ((ch = getchar()) != EOF && ch != '\n')
			password->push_back(static_cast<char>(ch));
		return !password->empty();
	}
	int tty = open("/dev/tty", O_RDWR | O_CLOEXEC);
	if (tty < 0)
		return false;
	std::string prompt = "Password for " + name + ": ";
	if (write(tty, prompt.data(), prompt.size()) < 0) {
		close(tty);
		return false;
	}
	struct termios saved;
	bool restore = tcgetattr(tty, &saved) == 0;
	if (restore) {
		struct termios quiet = saved;
		quiet.c_lflag &= ~static_cast<tcflag_t>(ECHO);
		tcsetattr(tty, TCSAFLUSH, &quiet);
	}
	char ch;
	while (read(tty, &ch, 1) == 1 && ch != '\n')
		password->push_back(ch);
	if (restore)
		tcsetattr(tty, TCSAFLUSH, &saved);
	if (write(tty, "\n", 1) < 0) {
		// The prompt's line end only.
	}
	close(tty);
	return !password->empty();
}

// One request to the account gate. true when the reply is ok.
bool
AskGate(const std::string& mode, std::string* password)
{
	std::string name = EnvOr("KANSO_ACCOUNTS_SOCKET", "kanso/init/accounts");
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (name.size() + 1 > sizeof(addr.sun_path)) {
		close(fd);
		return false;
	}
	memcpy(addr.sun_path + 1, name.data(), name.size());
	socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path)
		+ 1 + name.size());
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
		fprintf(stderr, "kanso-dev: the account gate is not there: %s\n",
			strerror(errno));
		close(fd);
		return false;
	}
	// kanso-accounts reads the request with one read.
	std::string request = "dev\n" + mode + "\n" + *password + "\n";
	bool sent = send(fd, request.data(), request.size(), MSG_NOSIGNAL)
		== static_cast<ssize_t>(request.size());
	explicit_bzero(&request[0], request.size());
	explicit_bzero(&(*password)[0], password->size());
	if (!sent) {
		close(fd);
		return false;
	}
	std::string reply;
	char buffer[256];
	ssize_t got;
	while ((got = read(fd, buffer, sizeof(buffer))) > 0)
		reply.append(buffer, static_cast<size_t>(got));
	close(fd);
	return reply.compare(0, 3, "ok\n") == 0;
}

// kanso-home-setup as this account: the links follow the new mode.
int
RunHomeSetup(const std::string& name)
{
	std::string path = EnvOr("KANSO_HOME_SETUP", "/usr/lib/kanso/kanso-home-setup");
	pid_t pid = fork();
	if (pid < 0)
		return 1;
	if (pid == 0) {
		execl(path.c_str(), path.c_str(), name.c_str(), static_cast<char*>(nullptr));
		_exit(127);
	}
	int status = 0;
	while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
	}
	return WIFEXITED(status) ? WEXITSTATUS(status) : 1;
}

int
Status(const std::string& name)
{
	if (CmdlineHasDev())
		printf("on (kanso.dev on the kernel command line)\n");
	else if (MarkerOn(name))
		printf("on (kanso-dev on; kanso-dev off ends it)\n");
	else
		printf("off\n");
	return 0;
}

int
Switch(const std::string& name, const std::string& mode)
{
	std::string password;
	if (!ReadPassword(name, &password)) {
		fprintf(stderr, "kanso-dev: no password\n");
		return 1;
	}
	if (!AskGate(mode, &password)) {
		fprintf(stderr, "kanso-dev: refused (the signed-in admin account "
			"and its password only)\n");
		return 1;
	}
	int rc = RunHomeSetup(name);
	if (mode == "on") {
		printf("DEV MODE on for %s: agent state in /data/users/%s is linked "
			"into the home. Those links bypass FileTree.\n",
			name.c_str(), name.c_str());
	} else if (CmdlineHasDev()) {
		printf("kanso-dev's switch is off, but this boot has kanso.dev: "
			"DEV MODE stays on.\n");
	} else {
		printf("DEV MODE off for %s: the links into /data are gone; "
			"the data stays in /data/users/%s.\n", name.c_str(), name.c_str());
	}
	return rc;
}

}	// namespace

int
main(int argc, char** argv)
{
	std::string mode = argc == 2 ? argv[1] : "";
	if (mode != "on" && mode != "off" && mode != "status") {
		fprintf(stderr, "usage: kanso-dev on|off|status\n");
		return 2;
	}
	std::string name = AccountName();
	if (name.empty()) {
		fprintf(stderr, "kanso-dev: this uid has no account\n");
		return 1;
	}
	if (mode == "status")
		return Status(name);
	return Switch(name, mode);
}
