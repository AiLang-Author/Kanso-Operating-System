// kanso-net-once
//
// Arm one restart that comes up with the network and SSH on, and nobody
// signed in. It asks for the administrator's name and password. The
// account on the screen is not enough: PID 1 checks the name and the
// password, then writes the record. The record lasts 1 hour. A crash
// after it is erased cannot arm a second start.
//
// From a shell, including an SSH session during the open window:
//   kanso-net-once
// Two lines on stdin when stdin is not a terminal: the name, then the
// password. The password is not an argument.

#include <errno.h>
#include <fcntl.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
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

bool
ReadLine(int fd, std::string* out)
{
	out->clear();
	char ch;
	while (read(fd, &ch, 1) == 1 && ch != '\n') {
		if (ch != '\r')
			out->push_back(ch);
	}
	return !out->empty();
}

// Name and password. The password is not echoed on a terminal.
bool
ReadCredentials(std::string* name, std::string* password)
{
	name->clear();
	password->clear();
	if (!isatty(STDIN_FILENO))
		return ReadLine(STDIN_FILENO, name) && ReadLine(STDIN_FILENO, password);

	int tty = open("/dev/tty", O_RDWR | O_CLOEXEC);
	if (tty < 0)
		return false;
	const char* namePrompt = "Administrator name: ";
	if (write(tty, namePrompt, strlen(namePrompt)) < 0) {
		close(tty);
		return false;
	}
	if (!ReadLine(tty, name)) {
		close(tty);
		return false;
	}
	std::string prompt = "Password for " + *name + ": ";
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
	bool ok = ReadLine(tty, password);
	if (restore)
		tcsetattr(tty, TCSAFLUSH, &saved);
	if (write(tty, "\n", 1) < 0) {
		// The prompt's line end only.
	}
	close(tty);
	return ok;
}

bool
AskGate(const std::string& name, std::string* password)
{
	std::string sock = EnvOr("KANSO_ACCOUNTS_SOCKET", "kanso/init/accounts");
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (sock.size() + 1 > sizeof(addr.sun_path)) {
		close(fd);
		return false;
	}
	memcpy(addr.sun_path + 1, sock.data(), sock.size());
	socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path)
		+ 1 + sock.size());
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
		fprintf(stderr, "kanso-net-once: the account gate is not there: %s\n",
			strerror(errno));
		close(fd);
		return false;
	}
	std::string request = "netonce\n" + name + "\n" + *password + "\n";
	bool sent = send(fd, request.data(), request.size(), MSG_NOSIGNAL)
		== static_cast<ssize_t>(request.size());
	explicit_bzero(&request[0], request.size());
	explicit_bzero(&(*password)[0], password->size());
	password->clear();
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

}	// namespace

int
main(int argc, char** argv)
{
	if (argc != 1) {
		fprintf(stderr, "usage: kanso-net-once\n");
		return 2;
	}
	(void)argv;
	std::string name;
	std::string password;
	if (!ReadCredentials(&name, &password)) {
		fprintf(stderr, "kanso-net-once: no name or password\n");
		return 1;
	}
	if (name.size() > 64 || password.size() > 64) {
		explicit_bzero(&password[0], password.size());
		fprintf(stderr, "kanso-net-once: the name and the password must "
			"each be 64 characters or fewer\n");
		return 1;
	}
	if (!AskGate(name, &password)) {
		explicit_bzero(&password[0], password.size());
		fprintf(stderr, "kanso-net-once: refused (the administrator's name "
			"and password)\n");
		return 1;
	}
	printf("Armed. The next restart within 1 hour comes up with the network "
		"on for 30 minutes, or until an administrator connects.\n");
	return 0;
}
