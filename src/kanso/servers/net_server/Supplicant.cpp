#include "Supplicant.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <atomic>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <net/if.h>
#include <signal.h>
#include <sys/prctl.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/wait.h>

#include "NetworkStore.h"
#include "WifiNetworks.h"
#include "linux/Wpa.h"


namespace {

const char* kBinary = "/usr/sbin/wpa_supplicant";
/* In memory, because the file holds passwords of the account on the screen. */
const char* kRunDir = "/run/kanso/wpa";
const char* kSocketDir = "/var/run/wpa_supplicant";
const int kDelayStartMs = 500;
const int kDelayCapMs = 30000;
const int kRoundsPerSecond = 50;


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


/* Before the rules are read: the Wi-Fi program runs and can look for
   networks, and joins none. */
std::mutex gConfigLock;
std::string gConfig = kanso::SupplicantConfig(
	std::vector<kanso::WifiNetwork>());
/* Looking through every channel takes seconds. A new supplicant looks at these
   first, so a change of account keeps the PC off the network only briefly.
   After that it looks at all of them. */
std::vector<int> gChannels;

/* What the last supplicant of an adapter saw, until the new one has looked
   everywhere. */
struct LastScan {
	std::string	list;
	time_t		until;
};
/* A full look takes up to 25 s while the radio also serves a connection. */
const int kLastScanSeconds = 40;
std::map<std::string, LastScan> gLastScans;
std::set<std::string> gLoaded;


time_t
Uptime()
{
	timespec now;
	clock_gettime(CLOCK_BOOTTIME, &now);
	return now.tv_sec;
}


/* Before an adapter's first supplicant: what it saw before the PC was off. */
void
LoadLastScan(const char* name)
{
	{
		std::lock_guard<std::mutex> guard(gConfigLock);
		if (gLastScans.count(name) != 0 || !gLoaded.insert(name).second)
			return;
	}
	std::string list;
	if (!kanso::ReadSeenNetworks(name, &list) || list.empty())
		return;
	std::vector<int> channels = kanso::ChannelsInUse("", list);
	std::lock_guard<std::mutex> guard(gConfigLock);
	gLastScans[name] = LastScan{list, Uptime() + kLastScanSeconds};
	if (gChannels.empty())
		gChannels = channels;
}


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
	if (mkdir(kSocketDir, 0700) != 0 && errno != EEXIST)
		return false;

	/* Root only. Whoever can open the socket can join any network and read
	   which ones are there, past every rule of net_server. */
	return lchown(kSocketDir, 0, 0) == 0 && chmod(kSocketDir, 0700) == 0;
}


std::string
ConfigPath(const char* name)
{
	return std::string(kRunDir) + "/" + name + ".conf";
}


bool
WriteConfig(const char* name)
{
	struct stat st;
	if (mkdir(kRunDir, 0700) != 0 && errno != EEXIST)
		return false;
	if (lstat(kRunDir, &st) != 0 || !S_ISDIR(st.st_mode)
		|| chmod(kRunDir, 0700) != 0)
		return false;

	std::lock_guard<std::mutex> guard(gConfigLock);
	std::string path = ConfigPath(name);
	std::string next = path + ".new";
	unlink(next.c_str());
	int fd = open(next.c_str(),
		O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
	if (fd < 0)
		return false;
	std::string text = gConfig;
	for (size_t i = 0; i < gChannels.size(); i++) {
		text += (i == 0 ? "initial_freq_list=" : " ")
			+ std::to_string(gChannels[i]);
	}
	if (!gChannels.empty())
		text += "\n";
	bool wrote = write(fd, text.data(), text.size()) == (ssize_t)text.size();
	close(fd);
	if (!wrote || rename(next.c_str(), path.c_str()) != 0) {
		unlink(next.c_str());
		return false;
	}
	return true;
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

	/* It ends with this server, even when that one crashes. Left alone it
	   would keep the last account's networks and the radio. The thread that
	   started it lives as long as it does. */
	prctl(PR_SET_PDEATHSIG, SIGTERM);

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
RememberChannels(const char* name)
{
	std::string status;
	std::string scan;
	if (kanso::WpaCommand(name, "STATUS", status) != B_OK
		|| kanso::WpaCommand(name, "SCAN_RESULTS", scan) != B_OK)
		return;
	std::vector<int> channels = kanso::ChannelsInUse(status, scan);
	/* One that was stopped before it saw anything knows less than the last. */
	if (channels.empty())
		return;
	std::lock_guard<std::mutex> guard(gConfigLock);
	LastScan& last = gLastScans[name];
	/* Stopped again before it had looked everywhere: keep the rest. */
	if (!last.list.empty() && Uptime() < last.until)
		scan = kanso::MergedScan(scan, last.list);
	last.list = scan;
	last.until = Uptime() + kLastScanSeconds;
	gChannels = channels;
}


/* The first look was at a few channels. Look at all of them once the PC is
   connected, or at once when those few had nothing to connect to. Returns
   true when that is under way. */
bool
LookEverywhere(const char* name, int& connectedChecks)
{
	std::string text;
	if (kanso::WpaCommand(name, "STATUS", text) != B_OK)
		return false;
	if (text.find("wpa_state=COMPLETED") != std::string::npos) {
		/* Not while it is still getting its address. */
		if (++connectedChecks < 6)
			return false;
	} else if (text.find("wpa_state=SCANNING") == std::string::npos
		&& text.find("wpa_state=DISCONNECTED") == std::string::npos
		&& text.find("wpa_state=INACTIVE") == std::string::npos) {
		return false;
	}
	return kanso::WpaCommand(name, "SCAN", text) == B_OK;
}


void
WaitChild(Watch* watch, pid_t pid, int& livedSeconds)
{
	time_t started = time(NULL);
	time_t killAt = 0;
	bool looked = false;
	int connectedChecks = 0;
	int saveAt = 0;
	for (int round = 1;; round++) {
		int status = 0;
		pid_t got = waitpid(pid, &status, WNOHANG);
		if (got == pid || (got < 0 && errno != EINTR))
			break;
		if (watch->stop.load() || !InterfacePresent(watch->name.c_str())) {
			if (killAt == 0) {
				if (InterfacePresent(watch->name.c_str()))
					RememberChannels(watch->name.c_str());
				kill(pid, SIGTERM);
				killAt = time(NULL) + 2;
			} else if (time(NULL) >= killAt) {
				kill(pid, SIGKILL);
			}
		} else if (!looked && round >= kRoundsPerSecond && round % 25 == 0) {
			looked = LookEverywhere(watch->name.c_str(), connectedChecks);
			if (looked)
				saveAt = round + 45 * kRoundsPerSecond;
		} else if (looked && round >= saveAt) {
			/* By now every channel was looked at. */
			std::string list;
			if (kanso::WpaCommand(watch->name.c_str(), "SCAN_RESULTS", list)
					== B_OK) {
				kanso::SaveSeenNetworks(watch->name.c_str(), list);
			}
			saveAt = round + 600 * kRoundsPerSecond;
		}
		usleep(1000000 / kRoundsPerSecond);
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

	LoadLastScan(watch->name.c_str());
	std::string config = ConfigPath(watch->name.c_str());

	int delayMs = kDelayStartMs;
	while (!watch->stop.load() && InterfacePresent(watch->name.c_str())) {
		if (!PrepareSocketDir() || !WriteConfig(watch->name.c_str())) {
			fprintf(stderr, "net_server: cannot prepare wpa config for %s\n",
				watch->name.c_str());
			break;
		}

		fprintf(stderr, "net_server: wpa_supplicant %s\n",
			watch->name.c_str());
		pid_t pid = StartChild(watch->name.c_str(), config.c_str());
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
	unlink(config.c_str());
	watch->done.store(true);
}


void
JoinWatch(Watch* watch)
{
	/* Its thread asks the supplicant for the channels and then ends it. */
	watch->stop.store(true);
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


void
SetWirelessConfig(const std::string& text, bool reload)
{
	{
		std::lock_guard<std::mutex> guard(gConfigLock);
		if (gConfig == text)
			return;
		gConfig = text;
	}
	std::vector<std::string> names;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (std::map<std::string, Watch*>::iterator it = gWatches.begin();
				it != gWatches.end(); ++it) {
			if (it->second->done.load())
				continue;
			names.push_back(it->first);
			if (!WriteConfig(it->first.c_str())) {
				fprintf(stderr, "net_server: cannot write the wpa config for "
					"%s\n", it->first.c_str());
			}
		}
	}
	for (size_t i = 0; reload && i < names.size(); i++)
		ReloadWirelessConfig(names[i].c_str());
}


void
ReloadWirelessConfig(const char* name)
{
	/* One that is just starting has no socket yet, and may have read the
	   file before this change. */
	std::string reply;
	for (int attempt = 0; attempt < 10; attempt++) {
		if (kanso::WpaCommand(name, "RECONFIGURE", reply) == B_OK)
			return;
		usleep(100000);
	}
	fprintf(stderr, "net_server: wpa_supplicant on %s did not take the new "
		"networks\n", name);
}


status_t
WirelessScanResults(const char* name, std::string& list)
{
	status_t status = kanso::WpaCommand(name, "SCAN_RESULTS", list);
	std::lock_guard<std::mutex> guard(gConfigLock);
	std::map<std::string, LastScan>::iterator last = gLastScans.find(name);
	if (last == gLastScans.end())
		return status;
	if (Uptime() >= last->second.until) {
		gLastScans.erase(last);
		return status;
	}
	if (status != B_OK)
		list = last->second.list;
	else
		list = kanso::MergedScan(list, last->second.list);
	return B_OK;
}


void
ForgetWirelessNetwork(const std::string& ssid)
{
	std::vector<std::string> names;
	{
		std::lock_guard<std::mutex> guard(gLock);
		for (std::map<std::string, Watch*>::iterator it = gWatches.begin();
				it != gWatches.end(); ++it) {
			if (!it->second->done.load())
				names.push_back(it->first);
		}
	}
	for (size_t i = 0; i < names.size(); i++)
		kanso::WpaForget(names[i].c_str(), ssid);
}
