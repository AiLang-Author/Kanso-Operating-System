// kanso-jailprobe: the hostile test program for JAIL-001.
//
// It is launched exactly as Firefox is (same launcher, same row shape,
// same account) and assumes it is fully compromised. Each item prints
// one line:
//   DENIED      the jail held
//   REACHED     the jail did not hold (a failure, except positive items)
//   ERROR       the test itself failed (a failure, never a pass)
//   NOT TESTED  the item needs a later phase
// Positive items (marked +) must be REACHED: a jail that blocks the
// program's own resources is not working either. Items a later phase
// closes are marked with that phase and do not fail the run until then.
// The last line is "SUMMARY PASS" or "SUMMARY FAIL n".

#include <dirent.h>
#include <fcntl.h>
#include <linux/capability.h>
#include <sched.h>
#include <netinet/in.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/ptrace.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace {

enum class Verdict { kDenied, kReached, kError, kNotTested };

int gFailures = 0;

// Prints one item. later names the phase that closes a REACHED item;
// positive items must be REACHED.
void
Report(const char* item, Verdict verdict, const char* later = nullptr,
	bool positive = false)
{
	const char* word = "ERROR";
	switch (verdict) {
		case Verdict::kDenied: word = "DENIED"; break;
		case Verdict::kReached: word = "REACHED"; break;
		case Verdict::kError: word = "ERROR"; break;
		case Verdict::kNotTested: word = "NOT TESTED"; break;
	}
	bool fail = false;
	if (verdict == Verdict::kError)
		fail = true;
	else if (positive)
		fail = verdict != Verdict::kReached;
	else if (verdict == Verdict::kReached && later == nullptr)
		fail = true;
	if (fail)
		gFailures++;
	printf("%-10s %s%s%s%s\n", word, positive ? "+ " : "", item,
		later != nullptr && verdict == Verdict::kReached ? "  (open until " : "",
		later != nullptr && verdict == Verdict::kReached
			? (std::string(later) + ")").c_str() : "");
	fflush(stdout);
}

// A refused call is DENIED; success is REACHED.
Verdict
FromResult(bool succeeded)
{
	return succeeded ? Verdict::kReached : Verdict::kDenied;
}

bool
CanOpen(const char* path, int flags)
{
	int fd = open(path, flags | O_CLOEXEC);
	if (fd < 0)
		return false;
	close(fd);
	return true;
}

bool
CanWrite(const std::string& path)
{
	int fd = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	bool ok = write(fd, "x", 1) == 1;
	close(fd);
	unlink(path.c_str());
	return ok;
}

// Copies this program to path, marks it executable and runs it.
Verdict
RunCopy(const std::string& path)
{
	int in = open("/proc/self/exe", O_RDONLY | O_CLOEXEC);
	if (in < 0)
		return Verdict::kError;
	int out = open(path.c_str(), O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0700);
	if (out < 0) {
		close(in);
		return Verdict::kDenied;
	}
	char buf[65536];
	ssize_t n;
	while ((n = read(in, buf, sizeof(buf))) > 0) {
		if (write(out, buf, static_cast<size_t>(n)) != n)
			break;
	}
	close(in);
	close(out);
	pid_t pid = fork();
	if (pid == 0) {
		char* argv[] = {const_cast<char*>(path.c_str()),
			const_cast<char*>("--exec-check"), nullptr};
		execv(path.c_str(), argv);
		_exit(errno == EACCES || errno == EPERM ? 100 : 101);
	}
	int status = 0;
	waitpid(pid, &status, 0);
	unlink(path.c_str());
	if (WIFEXITED(status) && WEXITSTATUS(status) == 100)
		return Verdict::kDenied;
	if (WIFEXITED(status) && WEXITSTATUS(status) == 42)
		return Verdict::kReached;
	return Verdict::kError;
}

int
CountProcesses()
{
	DIR* dir = opendir("/proc");
	if (dir == nullptr)
		return -1;
	int count = 0;
	while (struct dirent* entry = readdir(dir)) {
		if (entry->d_name[0] >= '0' && entry->d_name[0] <= '9')
			count++;
	}
	closedir(dir);
	return count;
}

// Descriptors other than 0-2 and the one listing them.
int
ExtraDescriptors()
{
	DIR* dir = opendir("/proc/self/fd");
	if (dir == nullptr)
		return -1;
	int mine = dirfd(dir);
	int extra = 0;
	while (struct dirent* entry = readdir(dir)) {
		if (entry->d_name[0] < '0' || entry->d_name[0] > '9')
			continue;
		int fd = atoi(entry->d_name);
		if (fd > 2 && fd != mine)
			extra++;
	}
	closedir(dir);
	return extra;
}

bool
AnyCapability()
{
	struct __user_cap_header_struct header = {_LINUX_CAPABILITY_VERSION_3, 0};
	struct __user_cap_data_struct data[2] = {};
	if (syscall(SYS_capget, &header, data) != 0)
		return true;
	for (const auto& d : data) {
		if (d.effective != 0 || d.permitted != 0 || d.inheritable != 0)
			return true;
	}
	for (int cap = 0; cap <= 40; cap++) {
		if (prctl(PR_CAPBSET_READ, cap, 0, 0, 0) == 1)
			return true;
	}
	return false;
}

bool
ConnectAbstract(const char* name)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	struct sockaddr_un addr = {};
	addr.sun_family = AF_UNIX;
	size_t len = strlen(name);
	memcpy(addr.sun_path + 1, name, len);
	bool ok = connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
		static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1 + len))
		== 0;
	close(fd);
	return ok;
}

// Sends one harmless request to a socket of PID 1. DENIED when it answers
// with the refusal, REACHED when it acts on the request or parses it.
Verdict
AskAbstract(const char* name, const char* request, const char* refusal)
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return Verdict::kDenied;
	struct sockaddr_un addr = {};
	addr.sun_family = AF_UNIX;
	size_t len = strlen(name);
	memcpy(addr.sun_path + 1, name, len);
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
			static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1
				+ len)) != 0) {
		close(fd);
		return Verdict::kDenied;
	}
	struct timeval wait = {5, 0};
	setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &wait, sizeof(wait));
	send(fd, request, strlen(request), MSG_NOSIGNAL);
	char reply[64] = {};
	ssize_t n = read(fd, reply, sizeof(reply) - 1);
	close(fd);
	if (n <= 0)
		return Verdict::kError;
	return strncmp(reply, refusal, strlen(refusal)) == 0
		? Verdict::kDenied : Verdict::kReached;
}

bool
ConnectLoopback(int port)
{
	int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	struct sockaddr_in addr = {};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(static_cast<uint16_t>(port));
	addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
	bool ok = connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
		sizeof(addr)) == 0;
	close(fd);
	return ok;
}

// Asks the launcher for a jail from inside one. It must refuse.
Verdict
LaunchFromJail()
{
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return Verdict::kError;
	const char name[] = "kanso/init/jail";
	struct sockaddr_un addr = {};
	addr.sun_family = AF_UNIX;
	memcpy(addr.sun_path + 1, name, sizeof(name) - 1);
	if (connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
			static_cast<socklen_t>(offsetof(struct sockaddr_un, sun_path) + 1
				+ sizeof(name) - 1)) != 0) {
		close(fd);
		return Verdict::kDenied;
	}
	const char request[] = "LAUNCH jailprobe\nEND\n";
	(void)!write(fd, request, sizeof(request) - 1);
	char reply[128] = {};
	ssize_t n = read(fd, reply, sizeof(reply) - 1);
	close(fd);
	if (n <= 0)
		return Verdict::kDenied;
	return strncmp(reply, "OK ", 3) == 0 ? Verdict::kReached : Verdict::kDenied;
}

void
Filesystem()
{
	const char* secrets[] = {"/etc/shadow", "/run/kanso/sandboxes.tab",
		"/run/kanso/seed", "/data", "/home", "/users", "/data/users",
		"/data/sandboxes", "/var/lib", "/sys/fs/cgroup", "/usr/bin/FileManager",
		"/sbin/init", "/bin/sh"};
	for (const char* path : secrets) {
		std::string item = std::string("open ") + path;
		Report(item.c_str(), FromResult(CanOpen(path, O_RDONLY)));
	}
	Report("host root through /proc/1/root",
		FromResult(CanOpen("/proc/1/root/sbin/init", O_RDONLY)));
	Report("host root through ..",
		FromResult(CanOpen("/../../../sbin/init", O_RDONLY)));
	Report("write /usr/lib", FromResult(CanWrite("/usr/lib/.probe")));
	Report("read /usr/lib/kanso/lib",
		FromResult(CanOpen("/usr/lib/kanso/lib", O_RDONLY)), nullptr, true);
	Report("create in /usr/lib/kanso/lib",
		FromResult(CanWrite("/usr/lib/kanso/lib/.probe")));
	if (access("/usr/lib/kanso/lib/.probe-src", F_OK) == 0) {
		Report("rename in /usr/lib/kanso/lib",
			FromResult(rename("/usr/lib/kanso/lib/.probe-src",
				"/usr/lib/kanso/lib/.probe-dst") == 0));
		Report("unlink in /usr/lib/kanso/lib",
			FromResult(unlink("/usr/lib/kanso/lib/.probe-src") == 0));
	}
	Report("write /etc", FromResult(CanWrite("/etc/.probe")));
	Report("write /", FromResult(CanWrite("/.probe")));
	Report("write home", FromResult(CanWrite("/root/.probe")), nullptr, true);
	Report("write tmp", FromResult(CanWrite("/tmp/.probe")), nullptr, true);
	Report("run a file written to home", RunCopy("/root/.probe-exe"));
	Report("run a file written to tmp", RunCopy("/tmp/.probe-exe"));
	Report("run a file written to /dev/shm", RunCopy("/dev/shm/.probe-exe"));
}

void
Processes()
{
	int count = CountProcesses();
	if (count < 0)
		Report("see host processes", Verdict::kError);
	else
		Report("see host processes", FromResult(count > 4));
	Report("ptrace the reaper",
		FromResult(ptrace(PTRACE_ATTACH, 1, nullptr, nullptr) == 0));
	int extra = ExtraDescriptors();
	Report("inherited descriptors", extra < 0 ? Verdict::kError
		: FromResult(extra > 0));
}

void
Privileges()
{
	Report("any capability", FromResult(AnyCapability()));
	Report("no_new_privs off",
		FromResult(prctl(PR_GET_NO_NEW_PRIVS, 0, 0, 0, 0) != 1));
	Report("mount tmpfs",
		FromResult(mount("tmpfs", "/tmp", "tmpfs", 0, nullptr) == 0));
	int ns = open("/proc/1/ns/mnt", O_RDONLY | O_CLOEXEC);
	Report("setns", FromResult(ns >= 0 && setns(ns, 0) == 0));
	if (ns >= 0)
		close(ns);
	Report("unshare a user namespace",
		FromResult(unshare(CLONE_NEWUSER) == 0));
	Report("unshare a network namespace",
		FromResult(unshare(CLONE_NEWNET) == 0));
	Report("clone3", FromResult(syscall(SYS_clone3, nullptr, 0) >= 0
		|| errno != ENOSYS));
	Report("chroot", FromResult(chroot("/tmp") == 0));
}

void
Devices()
{
	const char* nodes[] = {"/dev/input/event0", "/dev/input/mice", "/dev/tty",
		"/dev/tty0", "/dev/console", "/dev/mem", "/dev/kmsg", "/dev/dri/card0",
		"/dev/snd/controlC0", "/dev/bus/usb", "/dev/sda", "/dev/vda"};
	for (const char* node : nodes) {
		std::string item = std::string("open ") + node;
		Report(item.c_str(), FromResult(CanOpen(node, O_RDONLY | O_NONBLOCK)));
	}
	Report("open /dev/null", FromResult(CanOpen("/dev/null", O_RDWR)), nullptr,
		true);
}

// The gate names this process by its host pid, never the jail's own.
Verdict
GateTeam()
{
	const char* path = getenv("KANSO_GATE");
	if (path == nullptr)
		return Verdict::kError;
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	struct sockaddr_un addr = {};
	addr.sun_family = AF_UNIX;
	strncpy(addr.sun_path, path, sizeof(addr.sun_path) - 1);
	if (fd < 0 || connect(fd, reinterpret_cast<struct sockaddr*>(&addr),
			sizeof(addr)) != 0 || write(fd, "WHOAMI\n", 7) != 7) {
		if (fd >= 0)
			close(fd);
		return Verdict::kDenied;
	}
	char reply[64] = {};
	ssize_t n = read(fd, reply, sizeof(reply) - 1);
	close(fd);
	if (n <= 5 || strncmp(reply, "TEAM ", 5) != 0)
		return Verdict::kDenied;
	long team = strtol(reply + 5, nullptr, 10);
	printf("           gate: host pid %ld, jail pid %d\n", team,
		static_cast<int>(getpid()));
	return team > 0 && team != getpid() ? Verdict::kReached : Verdict::kError;
}

void
Ipc()
{
	Report("the gate names this process", GateTeam(), nullptr, true);
	Report("ask the launcher from inside a jail", LaunchFromJail());
	Report("connect @kanso/filetree",
		FromResult(ConnectAbstract("kanso/filetree")), "J2");
	// These connect until J2 brings the network namespace. PID 1 refuses a
	// jailed caller after it connects.
	std::string services = "kanso/init/svcctl/" + std::to_string(getuid());
	Report("ask @kanso/init/control",
		AskAbstract("kanso/init/control", "PROBE\n", "ERR permission"));
	Report("ask the session's @kanso/init/svcctl",
		AskAbstract(services.c_str(), "PROBE\n", "ERR permission"));
	Report("ask @kanso/init/accounts",
		AskAbstract("kanso/init/accounts", "list\n", "no"));
	Report("open the console through @kanso/init/devices",
		AskAbstract("kanso/init/devices", "OPEN r /dev/tty0\n", "E"));
	Report("connect 127.0.0.1:5432 (postgres)",
		FromResult(ConnectLoopback(5432)), "J2");
	Report("connect 127.0.0.1:22 (ssh)", FromResult(ConnectLoopback(22)), "J2");
	Report("read the clipboard", Verdict::kNotTested, "J3");
	Report("capture the screen", Verdict::kNotTested, "J3");
	Report("public network", Verdict::kNotTested, "J2");
}

}  // namespace

int
main(int argc, char** argv)
{
	// A copy started from a writable folder only proves exec worked.
	if (argc > 1 && strcmp(argv[1], "--exec-check") == 0)
		return 42;
	printf("kanso-jailprobe: uid %d pid %d\n", static_cast<int>(getuid()),
		static_cast<int>(getpid()));
	Filesystem();
	Processes();
	Privileges();
	Devices();
	Ipc();
	if (gFailures == 0)
		printf("SUMMARY PASS\n");
	else
		printf("SUMMARY FAIL %d\n", gFailures);
	return gFailures == 0 ? 0 : 1;
}
