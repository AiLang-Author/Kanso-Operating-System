#include "Supplicant.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <mutex>
#include <string>
#include <thread>

#include <fcntl.h>
#include <grp.h>
#include <net/if.h>
#include <signal.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include "linux/Wpa.h"


namespace {

const char* kBinary = "/usr/sbin/wpa_supplicant";
const char* kConfDir = "/etc/wpa_supplicant";
const char* kSocketDir = "/var/run/wpa_supplicant";
const int kDelayStartMs = 500;
const int kDelayCapMs = 30000;


struct Watch {
	std::string			name;
	std::atomic<bool>	stop;
	std::atomic<bool>	done;
	std::atomic<pid_t>	pid;
	std::thread			thread;

	Watch()
		:
		stop(false),
		done(false),
		pid(-1)
	{
	}
};


std::mutex gLock;
std::map<std::string, Watch*> gWatches;


bool
SafeName(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;
	if (strcmp(name, ".") == 0 || strcmp(name, "..") == 0)
		return false;
	size_t length = strlen(name);
	if (length >= IF_NAMESIZE)
		return false;
	if (strstr(name, "..") != NULL)
		return false;
	for (size_t i = 0; i < length; i++) {
		char c = name[i];
		bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')
			|| (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
		if (!ok)
			return false;
	}
	return true;
}


bool
InterfacePresent(const char* name)
{
	std::string path = std::string("/sys/class/net/") + name;
	return access(path.c_str(), F_OK) == 0;
}


void
CloseInherited()
{
	/* The child must not keep net_server's listen socket. close_range
	   is a syscall, so it is safe to call after fork. */
	syscall(SYS_close_range, 3, ~0U, 0);
}


bool
PrepareSocketDir()
{
	if (mkdir(kSocketDir, 0770) != 0 && errno != EEXIST)
		return false;

	char buffer[1024];
	struct group group;
	struct group* result = NULL;
	if (getgrnam_r("admin", &group, buffer, sizeof(buffer), &result) == 0
		&& result != NULL) {
		lchown(kSocketDir, 0, result->gr_gid);
	}
	chmod(kSocketDir, 0770);
	return true;
}


bool
PrepareConfig(const char* name)
{
	if (mkdir(kConfDir, 0755) != 0 && errno != EEXIST)
		return false;

	char path[160];
	snprintf(path, sizeof(path), "%s/%s.conf", kConfDir, name);

	/* O_EXCL so a reboot keeps the networks already written here.
	   The file holds the keys. Mode 0600, root. */
	int fd = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
		0600);
	if (fd < 0) {
		if (errno == EEXIST)
			return true;
		return false;
	}
	const char text[] =
		"ctrl_interface=DIR=/var/run/wpa_supplicant GROUP=admin\n"
		"update_config=1\n";
	ssize_t wrote = write(fd, text, sizeof(text) - 1);
	fchmod(fd, 0600);
	fchown(fd, 0, 0);
	close(fd);
	return wrote == (ssize_t)(sizeof(text) - 1);
}


void
SleepMs(Watch* watch, int delayMs)
{
	int left = delayMs;
	while (left > 0 && !watch->stop.load()) {
		int step = left > 100 ? 100 : left;
		usleep((useconds_t)step * 1000);
		left -= step;
		if (!InterfacePresent(watch->name.c_str()))
			return;
	}
}


pid_t
StartChild(const char* name, const char* config)
{
	pid_t pid = fork();
	if (pid < 0)
		return -1;
	if (pid > 0)
		return pid;

	int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
	if (devnull >= 0) {
		dup2(devnull, STDIN_FILENO);
		dup2(devnull, STDOUT_FILENO);
		if (devnull > 2)
			close(devnull);
	}
	CloseInherited();
	execl(kBinary, "wpa_supplicant", "-i", name, "-c", config, "-D",
		"nl80211", (char*)NULL);
	_exit(127);
}


void
WaitChild(Watch* watch, pid_t pid, int& livedSeconds)
{
	time_t started = time(NULL);
	time_t killAt = 0;
	for (;;) {
		int status = 0;
		pid_t got = waitpid(pid, &status, WNOHANG);
		if (got == pid || (got < 0 && errno != EINTR))
			break;
		if (watch->stop.load() || !InterfacePresent(watch->name.c_str())) {
			if (killAt == 0) {
				kill(pid, SIGTERM);
				killAt = time(NULL) + 2;
			} else if (time(NULL) >= killAt) {
				kill(pid, SIGKILL);
			}
		}
		usleep(100000);
	}
	livedSeconds = (int)(time(NULL) - started);
}


void
RunWatch(Watch* watch)
{
	if (access(kBinary, X_OK) != 0) {
		fprintf(stderr, "net_server: wpa_supplicant is not installed\n");
		watch->done.store(true);
		return;
	}

	char config[160];
	snprintf(config, sizeof(config), "%s/%s.conf", kConfDir,
		watch->name.c_str());

	int delayMs = kDelayStartMs;
	while (!watch->stop.load() && InterfacePresent(watch->name.c_str())) {
		if (!PrepareSocketDir() || !PrepareConfig(watch->name.c_str())) {
			fprintf(stderr, "net_server: cannot prepare wpa config for %s\n",
				watch->name.c_str());
			break;
		}

		fprintf(stderr, "net_server: wpa_supplicant %s\n",
			watch->name.c_str());
		pid_t pid = StartChild(watch->name.c_str(), config);
		if (pid < 0)
			break;
		watch->pid.store(pid);
		if (watch->stop.load())
			kill(pid, SIGTERM);

		int lived = 0;
		WaitChild(watch, pid, lived);
		watch->pid.store(-1);
		if (watch->stop.load() || !InterfacePresent(watch->name.c_str()))
			break;

		/* A missing binary exits 127. Retrying will not install it. */
		if (lived < 1 && access(kBinary, X_OK) != 0)
			break;

		if (lived >= 30)
			delayMs = kDelayStartMs;
		SleepMs(watch, delayMs);
		if (delayMs < kDelayCapMs) {
			delayMs *= 2;
			if (delayMs > kDelayCapMs)
				delayMs = kDelayCapMs;
		}
	}
	watch->done.store(true);
}


void
JoinWatch(Watch* watch)
{
	watch->stop.store(true);
	pid_t pid = watch->pid.load();
	if (pid > 0)
		kill(pid, SIGTERM);
	if (watch->thread.joinable())
		watch->thread.join();
	delete watch;
}

} // namespace


void
EnsureWirelessSupplicant(const char* name)
{
	if (!SafeName(name) || !kanso::SysfsWireless(name))
		return;
	if (!InterfacePresent(name))
		return;

	std::lock_guard<std::mutex> guard(gLock);
	std::map<std::string, Watch*>::iterator it = gWatches.find(name);
	if (it != gWatches.end()) {
		if (!it->second->done.load())
			return;
		Watch* finished = it->second;
		gWatches.erase(it);
		JoinWatch(finished);
	}

	Watch* watch = new Watch();
	watch->name = name;
	gWatches[name] = watch;
	watch->thread = std::thread(RunWatch, watch);
}


void
StopWirelessSupplicant(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return;
	Watch* watch = NULL;
	{
		std::lock_guard<std::mutex> guard(gLock);
		std::map<std::string, Watch*>::iterator it = gWatches.find(name);
		if (it == gWatches.end())
			return;
		watch = it->second;
		watch->stop.store(true);
		gWatches.erase(it);
	}
	JoinWatch(watch);
}


void
StopAllWirelessSupplicants()
{
	std::map<std::string, Watch*> watches;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (std::map<std::string, Watch*>::iterator it = gWatches.begin();
				it != gWatches.end(); ++it) {
			it->second->stop.store(true);
		}
		watches.swap(gWatches);
	}
	for (std::map<std::string, Watch*>::iterator it = watches.begin();
			it != watches.end(); ++it) {
		JoinWatch(it->second);
	}
}
