#include "thread/team.h"

#include <pthread.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <atomic>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace kanso {

namespace {

std::atomic<pid_t> gTeam{0};

void
ForgetTeam()
{
	gTeam.store(0, std::memory_order_relaxed);
}

struct ForgetOnFork {
	ForgetOnFork() { pthread_atfork(nullptr, nullptr, ForgetTeam); }
} gForgetOnFork;

// Asks the gate at path for this process's host pid; 0 on failure.
pid_t
AskGate(const char* path)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return 0;
	struct sockaddr_un addr;
	std::memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_UNIX;
	if (std::strlen(path) >= sizeof(addr.sun_path)) {
		close(fd);
		return 0;
	}
	std::strcpy(addr.sun_path, path);
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr))
			!= 0
		|| write(fd, "WHOAMI\n", 7) != 7) {
		close(fd);
		return 0;
	}
	char reply[64];
	size_t got = 0;
	while (got < sizeof(reply) - 1) {
		ssize_t n = read(fd, reply + got, sizeof(reply) - 1 - got);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0)
			break;
		got += static_cast<size_t>(n);
		if (std::memchr(reply, '\n', got) != nullptr)
			break;
	}
	close(fd);
	reply[got] = '\0';
	if (std::strncmp(reply, "TEAM ", 5) != 0)
		return 0;
	long value = std::strtol(reply + 5, nullptr, 10);
	return value > 0 ? static_cast<pid_t>(value) : 0;
}

}  // namespace

pid_t
Team()
{
	pid_t team = gTeam.load(std::memory_order_relaxed);
	if (team > 0)
		return team;
	const char* gate = std::getenv("KANSO_GATE");
	if (gate == nullptr || gate[0] == '\0') {
		team = getpid();
	} else {
		team = AskGate(gate);
		if (team <= 0) {
			// Without the gate this process cannot be addressed; its own
			// pid keeps it working alone, and nothing outside trusts it.
			std::fprintf(stderr, "libkanso: jail gate %s did not answer\n",
				gate);
			team = getpid();
		}
	}
	gTeam.store(team, std::memory_order_relaxed);
	return team;
}

}  // namespace kanso
