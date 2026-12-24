#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
// kpac-cli: the store command a shell runs (guest: /usr/bin/kpac-cli).
//
// Activation links /usr/lib/kanso/cli-bin/<command> here. argv[0] is the
// command name. The package id is the activation index, which jaild reads
// again. This process opens a pty, sends the CLI request to
// @kanso/init/jail, and relays bytes until EXIT.
//
// KANSO_JAIL_SOCKET, when it is an absolute path, is the jail socket
// (the host check). The image leaves it unset and uses the abstract name.
// KANSO_CLI_LAUNCH is the index directory.

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <unistd.h>

#include <string>
#include <vector>

namespace {

volatile sig_atomic_t g_winch = 0;

struct SavedTerm {
	bool on = false;
	struct termios saved;
};

SavedTerm g_term;

void
OnWinch(int)
{
	g_winch = 1;
}

void
RestoreTerm()
{
	if (!g_term.on)
		return;
	tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_term.saved);
	g_term.on = false;
}

std::string
BaseName(const char* path)
{
	if (path == nullptr || path[0] == '\0')
		return std::string();
	std::string text = path;
	size_t slash = text.find_last_of('/');
	if (slash != std::string::npos)
		text = text.substr(slash + 1);
	return text;
}

bool
CommandOk(const std::string& name)
{
	if (name.empty() || name.size() > 64 || name == "." || name == "..")
		return false;
	for (unsigned char c : name) {
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '_'
			|| c == '+' || c == '-')
			continue;
		return false;
	}
	return true;
}

bool
PackageOk(const std::string& name)
{
	if (name.empty() || name.size() > 128)
		return false;
	unsigned char c0 = static_cast<unsigned char>(name[0]);
	if (!((c0 >= 'A' && c0 <= 'Z') || (c0 >= 'a' && c0 <= 'z')
			|| (c0 >= '0' && c0 <= '9')))
		return false;
	for (unsigned char c : name) {
		if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z')
			|| (c >= '0' && c <= '9') || c == '.' || c == '_'
			|| c == '+' || c == '-')
			continue;
		return false;
	}
	return true;
}

bool
NoControls(const std::string& text)
{
	for (unsigned char c : text) {
		if (c < 0x20 || c == 0x7f)
			return false;
	}
	return true;
}

bool
EnvNameOk(const std::string& name)
{
	if (name == "TERM" || name == "LANG" || name == "COLORTERM"
		|| name == "COLUMNS" || name == "LINES")
		return true;
	return name.size() > 3 && name.compare(0, 3, "LC_") == 0
		&& NoControls(name);
}

std::string
LaunchDir()
{
	const char* env = getenv("KANSO_CLI_LAUNCH");
	std::string dir = (env != nullptr && env[0] == '/')
		? env : "/var/lib/kanso/cli-launch/by-name";
	while (dir.size() > 1 && dir.back() == '/')
		dir.pop_back();
	if (dir.find("/../") != std::string::npos || dir.find("/./") != std::string::npos)
		return "/var/lib/kanso/cli-launch/by-name";
	return dir;
}

bool
ReadPackage(const std::string& command, std::string* package)
{
	std::string path = LaunchDir() + "/" + command;
	int fd = open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
	if (fd < 0)
		return false;
	char buf[4096];
	std::string text;
	for (;;) {
		ssize_t n = read(fd, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n < 0) {
			close(fd);
			return false;
		}
		if (n == 0)
			break;
		text.append(buf, static_cast<size_t>(n));
		if (text.size() > 65536) {
			close(fd);
			return false;
		}
	}
	close(fd);
	const char key[] = "package ";
	if (text.compare(0, sizeof(key) - 1, key) != 0)
		return false;
	size_t nl = text.find('\n');
	*package = nl == std::string::npos ? text.substr(sizeof(key) - 1)
		: text.substr(sizeof(key) - 1, nl - (sizeof(key) - 1));
	return PackageOk(*package);
}

int
ConnectJail()
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	const char* path = getenv("KANSO_JAIL_SOCKET");
	socklen_t len = 0;
	if (path != nullptr && path[0] == '/') {
		if (strlen(path) >= sizeof(addr.sun_path)) {
			close(fd);
			return -1;
		}
		memcpy(addr.sun_path, path, strlen(path));
		len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path)
			+ strlen(path) + 1);
	} else {
		const char name[] = "kanso/init/jail";
		memcpy(addr.sun_path + 1, name, sizeof(name) - 1);
		len = static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path)
			+ 1 + sizeof(name) - 1);
	}
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

bool
WriteAll(int fd, const char* data, size_t n)
{
	size_t off = 0;
	while (off < n) {
		ssize_t w = write(fd, data + off, n - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return false;
		off += static_cast<size_t>(w);
	}
	return true;
}

bool
SendRequest(int conn, int slave, const std::string& text)
{
	struct iovec iov;
	iov.iov_base = const_cast<char*>(text.data());
	iov.iov_len = text.size();
	char control[CMSG_SPACE(sizeof(int))];
	memset(control, 0, sizeof(control));
	struct msghdr msg;
	memset(&msg, 0, sizeof(msg));
	msg.msg_iov = &iov;
	msg.msg_iovlen = 1;
	msg.msg_control = control;
	msg.msg_controllen = sizeof(control);
	struct cmsghdr* cmsg = CMSG_FIRSTHDR(&msg);
	cmsg->cmsg_level = SOL_SOCKET;
	cmsg->cmsg_type = SCM_RIGHTS;
	cmsg->cmsg_len = CMSG_LEN(sizeof(int));
	int rights = slave;
	memcpy(CMSG_DATA(cmsg), &rights, sizeof(rights));
	ssize_t n = sendmsg(conn, &msg, MSG_NOSIGNAL);
	if (n < 0)
		return false;
	size_t off = static_cast<size_t>(n);
	while (off < text.size()) {
		ssize_t w = write(conn, text.data() + off, text.size() - off);
		if (w < 0 && errno == EINTR)
			continue;
		if (w <= 0)
			return false;
		off += static_cast<size_t>(w);
	}
	return true;
}

void
CopyWinch(int master)
{
	if (!isatty(STDIN_FILENO))
		return;
	struct winsize ws;
	if (ioctl(STDIN_FILENO, TIOCGWINSZ, &ws) != 0)
		return;
	if (ioctl(master, TIOCSWINSZ, &ws) != 0) {
		// The program keeps the size it already has.
	}
}

bool
EnterRaw()
{
	if (g_term.on || !isatty(STDIN_FILENO))
		return false;
	if (tcgetattr(STDIN_FILENO, &g_term.saved) != 0)
		return false;
	struct termios raw = g_term.saved;
	cfmakeraw(&raw);
	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) != 0)
		return false;
	g_term.on = true;
	return true;
}

std::string
RequestText(const std::string& package, const std::string& command,
	int argc, char** argv)
{
	std::string text = "CLI " + package + "\nCMD " + command + "\n";
	char cwd[4096];
	if (getcwd(cwd, sizeof(cwd)) != nullptr && cwd[0] == '/' && NoControls(cwd))
		text += std::string("CWD ") + cwd + "\n";
	for (int i = 1; i < argc; i++) {
		text += "ARG ";
		text += argv[i];
		text += "\n";
	}
	for (char** env = environ; env != nullptr && *env != nullptr; env++) {
		std::string line = *env;
		size_t eq = line.find('=');
		if (eq == std::string::npos || eq == 0)
			continue;
		if (!EnvNameOk(line.substr(0, eq)) || !NoControls(line.substr(eq + 1)))
			continue;
		text += "ENV ";
		text += line;
		text += "\n";
	}
	text += "END\n";
	return text;
}

int
DecodeStatus(const std::string& line)
{
	char* end = nullptr;
	long st = strtol(line.c_str(), &end, 10);
	if (end == line.c_str())
		return 1;
	int status = static_cast<int>(st);
	if (WIFEXITED(status))
		return WEXITSTATUS(status);
	if (WIFSIGNALED(status))
		return 128 + WTERMSIG(status);
	return 1;
}

int
Relay(int conn, int master, const std::string& command)
{
	bool raw = false;
	bool stdin_on = true;
	bool master_on = true;
	std::string pending;
	char buf[4096];
	for (;;) {
		if (g_winch) {
			g_winch = 0;
			CopyWinch(master);
		}
		struct pollfd fds[3];
		fds[0].fd = stdin_on ? STDIN_FILENO : -1;
		fds[0].events = POLLIN;
		fds[0].revents = 0;
		fds[1].fd = master_on ? master : -1;
		fds[1].events = POLLIN;
		fds[1].revents = 0;
		fds[2].fd = conn;
		fds[2].events = POLLIN;
		fds[2].revents = 0;
		int pr = poll(fds, 3, -1);
		if (pr < 0 && errno == EINTR)
			continue;
		if (pr < 0)
			return 1;
		if (master_on && (fds[1].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
			ssize_t n = read(master, buf, sizeof(buf));
			if (n > 0) {
				if (!WriteAll(STDOUT_FILENO, buf, static_cast<size_t>(n)))
					return 1;
			} else if (n == 0 || errno != EINTR) {
				master_on = false;
			}
		}
		if (stdin_on && (fds[0].revents & (POLLIN | POLLHUP | POLLERR)) != 0) {
			ssize_t n = read(STDIN_FILENO, buf, sizeof(buf));
			if (n > 0)
				WriteAll(master, buf, static_cast<size_t>(n));
			else if (n == 0 || errno != EINTR)
				stdin_on = false;
		}
		if ((fds[2].revents & (POLLIN | POLLHUP | POLLERR)) == 0)
			continue;
		ssize_t n = read(conn, buf, sizeof(buf));
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return 1;
		pending.append(buf, static_cast<size_t>(n));
		if (pending.size() > 1024 * 1024)
			return 1;
		for (;;) {
			size_t nl = pending.find('\n');
			if (nl == std::string::npos)
				break;
			std::string line = pending.substr(0, nl);
			pending.erase(0, nl + 1);
			if (line == "DEV") {
				fprintf(stderr,
					"dev mode: %s can read and change your whole home\n",
					command.c_str());
				fflush(stderr);
			} else if (line.compare(0, 3, "OK ") == 0) {
				if (!raw) {
					EnterRaw();
					raw = true;
					CopyWinch(master);
				}
			} else if (line.compare(0, 4, "ERR ") == 0) {
				fprintf(stderr, "kpac-cli: %s\n", line.c_str() + 4);
			} else if (line.compare(0, 5, "EXIT ") == 0) {
				RestoreTerm();
				return DecodeStatus(line.substr(5));
			}
		}
	}
}

}  // namespace

int
main(int argc, char** argv)
{
	std::string command = BaseName(argc > 0 ? argv[0] : nullptr);
	if (!CommandOk(command)) {
		fprintf(stderr, "kpac-cli: bad command name\n");
		return 127;
	}
	for (int i = 1; i < argc; i++) {
		std::string arg = argv[i];
		if (arg.empty() || arg.size() > 4096 || !NoControls(arg)) {
			fprintf(stderr, "kpac-cli: argument refused\n");
			return 127;
		}
	}
	std::string package;
	if (!ReadPackage(command, &package)) {
		fprintf(stderr, "kpac-cli: %s is not an installed command\n",
			command.c_str());
		return 127;
	}
	int master = posix_openpt(O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (master < 0 || grantpt(master) != 0 || unlockpt(master) != 0) {
		fprintf(stderr, "kpac-cli: no pty\n");
		return 127;
	}
	char slave_name[64];
	if (ptsname_r(master, slave_name, sizeof(slave_name)) != 0) {
		fprintf(stderr, "kpac-cli: no pty\n");
		return 127;
	}
	int slave = open(slave_name, O_RDWR | O_NOCTTY | O_CLOEXEC);
	if (slave < 0) {
		fprintf(stderr, "kpac-cli: no pty\n");
		return 127;
	}
	int conn = ConnectJail();
	if (conn < 0) {
		fprintf(stderr, "kpac-cli: the jail is not there: %s\n", strerror(errno));
		close(slave);
		close(master);
		return 127;
	}
	CopyWinch(master);
	std::string text = RequestText(package, command, argc, argv);
	if (!SendRequest(conn, slave, text)) {
		fprintf(stderr, "kpac-cli: could not reach the jail\n");
		close(slave);
		close(conn);
		close(master);
		return 127;
	}
	close(slave);
	signal(SIGWINCH, OnWinch);
	signal(SIGPIPE, SIG_IGN);
	signal(SIGTTOU, SIG_IGN);
	signal(SIGTTIN, SIG_IGN);
	int rc = Relay(conn, master, command);
	RestoreTerm();
	close(conn);
	close(master);
	return rc;
}
