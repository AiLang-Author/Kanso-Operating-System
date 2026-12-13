#include "thread/jail_client.h"

#include <signal.h>
#include <stddef.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstring>

namespace kanso {

namespace {

constexpr char kLauncher[] = "kanso/init/jail";

int gJailConn = -1;

// --- child side: syscalls only ---

void
WriteAll(int fd, const char* data, size_t length)
{
	while (length > 0) {
		ssize_t n = write(fd, data, length);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			return;
		data += n;
		length -= static_cast<size_t>(n);
	}
}

void
ForwardTerm(int)
{
	int saved = errno;
	if (gJailConn >= 0)
		WriteAll(gJailConn, "TERM\n", 5);
	errno = saved;
}

[[noreturn]] void
ReportExecError(int statusWrite, int err)
{
	WriteAll(statusWrite, reinterpret_cast<const char*>(&err), sizeof(err));
	_exit(127);
}

int
ParseInt(const char* text)
{
	int value = 0;
	bool negative = false;
	if (*text == '-') {
		negative = true;
		text++;
	}
	while (*text >= '0' && *text <= '9')
		value = value * 10 + (*text++ - '0');
	return negative ? -value : value;
}

bool
StartsWith(const char* line, const char* prefix)
{
	while (*prefix != '\0') {
		if (*line++ != *prefix++)
			return false;
	}
	return true;
}

// Reads one line into buffer (no newline). False at end of stream.
bool
ReadLine(int fd, char* buffer, size_t cap)
{
	size_t n = 0;
	for (;;) {
		char c;
		ssize_t got = read(fd, &c, 1);
		if (got < 0 && errno == EINTR)
			continue;
		if (got <= 0)
			return false;
		if (c == '\n')
			break;
		if (n < cap - 1)
			buffer[n++] = c;
	}
	buffer[n] = '\0';
	return true;
}

int
ConnectLauncher()
{
	int fd = static_cast<int>(syscall(SYS_socket, AF_UNIX,
		SOCK_STREAM | SOCK_CLOEXEC, 0));
	if (fd < 0)
		return -1;
	struct sockaddr_un addr;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path + 1, kLauncher, sizeof(kLauncher) - 1);
	socklen_t len = static_cast<socklen_t>(offsetof(struct sockaddr_un,
		sun_path) + 1 + sizeof(kLauncher) - 1);
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), len) != 0) {
		int err = errno;
		close(fd);
		errno = err;
		return -1;
	}
	return fd;
}

}  // namespace

int
JailCatalogId(const char* binary, const char* catalog, std::string* id)
{
	if (binary == nullptr || binary[0] == '\0' || catalog == nullptr)
		return 0;
	FILE* file = fopen(catalog, "re");
	if (file == nullptr)
		return errno == ENOENT ? 0 : -1;
	int found = 0;
	char line[1024];
	while (found == 0 && fgets(line, sizeof(line), file) != nullptr) {
		if (line[0] == '#' || line[0] == '\n')
			continue;
		char* tab1 = strchr(line, '\t');
		if (tab1 == nullptr)
			continue;
		char* tab2 = strchr(tab1 + 1, '\t');
		if (tab2 == nullptr)
			continue;
		std::string program(tab1 + 1, static_cast<size_t>(tab2 - tab1 - 1));
		if (program == binary) {
			id->assign(line, static_cast<size_t>(tab1 - line));
			found = 1;
		}
	}
	fclose(file);
	return found;
}

bool
JailRequestText(const std::string& id, int argc, const char* const* argv,
	std::string* out)
{
	*out = "LAUNCH " + id + "\n";
	for (int i = 0; i < argc; i++) {
		const char* arg = argv[i];
		if (arg == nullptr || arg[0] == '\0' || arg[0] == '-')
			return false;
		for (const char* p = arg; *p != '\0'; p++) {
			unsigned char c = static_cast<unsigned char>(*p);
			if (c < 0x20 || c == 0x7f)
				return false;
		}
		*out += "ARG ";
		*out += arg;
		*out += "\n";
	}
	*out += "END\n";
	return true;
}

void
JailClientRun(int resumeRead, int statusWrite, int readyWrite,
	const char* request, size_t length)
{
	char ok = 0;
	WriteAll(readyWrite, &ok, 1);
	close(readyWrite);
	char byte = 0;
	for (;;) {
		ssize_t n = read(resumeRead, &byte, 1);
		if (n == 1)
			break;
		if (n == 0 || errno != EINTR)
			_exit(127);
	}
	close(resumeRead);

	int conn = ConnectLauncher();
	if (conn < 0)
		ReportExecError(statusWrite, errno != 0 ? errno : ECONNREFUSED);
	gJailConn = conn;
	struct sigaction sa;
	memset(&sa, 0, sizeof(sa));
	sa.sa_handler = ForwardTerm;
	sa.sa_flags = SA_RESTART;
	sigaction(SIGTERM, &sa, nullptr);
	sigaction(SIGINT, &sa, nullptr);
	sigaction(SIGHUP, &sa, nullptr);
	sigset_t set;
	sigemptyset(&set);
	sigaddset(&set, SIGTERM);
	sigaddset(&set, SIGINT);
	sigaddset(&set, SIGHUP);
	sigprocmask(SIG_UNBLOCK, &set, nullptr);
	signal(SIGPIPE, SIG_IGN);

	WriteAll(conn, request, length);
	char line[256];
	if (!ReadLine(conn, line, sizeof(line)))
		ReportExecError(statusWrite, EIO);
	if (StartsWith(line, "ERR ")) {
		int err = ParseInt(line + 4);
		ReportExecError(statusWrite, err > 0 ? err : EACCES);
	}
	if (!StartsWith(line, "OK "))
		ReportExecError(statusWrite, EPROTO);
	// Started: the closed status pipe reads as a successful exec.
	close(statusWrite);
	while (ReadLine(conn, line, sizeof(line))) {
		if (!StartsWith(line, "EXIT "))
			continue;
		int status = ParseInt(line + 5);
		if (WIFSIGNALED(status))
			_exit(128 + WTERMSIG(status));
		_exit(WEXITSTATUS(status));
	}
	_exit(127);
}

}  // namespace kanso
