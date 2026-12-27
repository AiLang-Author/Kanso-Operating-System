// kanso-printers: makes the printers around the PC ready to use.
//
// It runs the CUPS scheduler, looks for printers on the network, and adds a
// queue for each one it finds. When a known printer turns up at another
// address, its queue follows. Everybody may read the result:
//
//	/var/run/kanso-printers/state	printers and jobs, in key=value lines
//	/var/run/kanso-printers/ask		a datagram socket. "look" searches for
//								printers now, anything else reads the
//								jobs again now
//
// It runs as root, because only root may add queues. The programs of the
// signed-in user never need that: they read the state file and hand their
// pages to CUPS with lp.

#include "PrinterNames.h"

#include <PrinterFinder.h>

#include <cups/cups.h>

#include <errno.h>
#include <fcntl.h>
#include <grp.h>
#include <poll.h>
#include <pwd.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

namespace {

const char* const kRunDir = "/var/run/kanso-printers";
const char* const kStatePath = "/var/run/kanso-printers/state";
const char* const kAskPath = "/var/run/kanso-printers/ask";
const char* const kKnownDir = "/var/lib/kanso-printers";
const char* const kKnownPath = "/var/lib/kanso-printers/known";
const char* const kScheduler = "/usr/sbin/cupsd";
// Not cupsServer(): it settles on localhost when it is asked before the
// scheduler has made this socket.
const char* const kSchedulerSocket = "/var/run/cups/cups.sock";

const int kAnswerMs = 2500;
const int kLookSeconds = 60;
// Printers are often switched on just after the PC.
const int kLookSoonSeconds = 10;
const int kBusyMs = 1500;
// Programs that print with lp do not tell this service.
const int kIdleMs = 5000;
const size_t kMaxPrinters = 30;

std::mutex sLock;
std::condition_variable sWake;
bool sLookNow = true;
std::set<std::string> sSeen;	// queues whose printer answered last time


void
Say(const char* format, ...)
{
	va_list arguments;
	va_start(arguments, format);
	fputs("kanso-printers: ", stderr);
	vfprintf(stderr, format, arguments);
	fputc('\n', stderr);
	va_end(arguments);
}


// Runs a program and waits at most seconds for it.
bool
RunProgram(const std::vector<std::string>& words, int seconds)
{
	std::vector<char*> arguments;
	for (const std::string& word : words)
		arguments.push_back(const_cast<char*>(word.c_str()));
	arguments.push_back(NULL);
	pid_t child = fork();
	if (child < 0)
		return false;
	if (child == 0) {
		execv(arguments[0], arguments.data());
		_exit(127);
	}
	int status = 0;
	for (int i = 0; i < seconds * 20; i++) {
		pid_t done = waitpid(child, &status, WNOHANG);
		if (done == child)
			return WIFEXITED(status) && WEXITSTATUS(status) == 0;
		if (done < 0 && errno != EINTR)
			return false;
		usleep(50000);
	}
	kill(child, SIGKILL);
	waitpid(child, &status, 0);
	Say("%s took longer than %d seconds", words[0].c_str(), seconds);
	return false;
}


bool
WriteWhole(const char* path, const std::string& text, mode_t mode)
{
	std::string temporary = std::string(path) + ".new";
	int fd = open(temporary.c_str(),
		O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, mode);
	if (fd < 0)
		return false;
	fchmod(fd, mode);
	bool ok = write(fd, text.data(), text.size()) == (ssize_t)text.size();
	ok = close(fd) == 0 && ok;
	if (ok)
		ok = rename(temporary.c_str(), path) == 0;
	if (!ok)
		unlink(temporary.c_str());
	return ok;
}


// #pragma mark - scheduler


volatile pid_t sScheduler = 0;


void
Stop(int)
{
	if (sScheduler > 0)
		kill(sScheduler, SIGTERM);
	_exit(0);
}


void
MakeFolder(const char* path, uid_t owner, gid_t group, mode_t mode)
{
	if (mkdir(path, mode) != 0 && errno != EEXIST) {
		Say("%s: %s", path, strerror(errno));
		return;
	}
	if (chown(path, owner, group) != 0 || chmod(path, mode) != 0)
		Say("%s: %s", path, strerror(errno));
}


bool
PrepareFolders()
{
	struct passwd* lp = getpwnam("lp");
	if (lp == NULL) {
		Say("the account lp is missing");
		return false;
	}
	gid_t group = lp->pw_gid;
	MakeFolder("/var/spool/cups", 0, group, 0710);
	MakeFolder("/var/spool/cups/tmp", 0, group, 01770);
	MakeFolder("/var/cache/cups", 0, group, 0770);
	MakeFolder("/var/log/cups", 0, group, 0755);
	MakeFolder("/var/run/cups", 0, group, 0755);
	MakeFolder("/var/run/cups/certs", 0, group, 0711);
	MakeFolder(kKnownDir, 0, 0, 0755);
	MakeFolder(kRunDir, 0, 0, 0755);
	return true;
}


void
SchedulerThread()
{
	while (true) {
		time_t started = time(NULL);
		pid_t child = fork();
		if (child == 0) {
			// Leave no scheduler behind when this service is stopped.
			prctl(PR_SET_PDEATHSIG, SIGTERM);
			signal(SIGTERM, SIG_DFL);
			execl(kScheduler, kScheduler, "-f", (char*)NULL);
			_exit(127);
		}
		sScheduler = child;
		int status = 0;
		while (child > 0 && waitpid(child, &status, 0) < 0 && errno == EINTR)
			;
		sScheduler = 0;
		Say("the scheduler stopped (%d), starting it again", status);
		sleep(time(NULL) - started < 5 ? 10 : 1);
	}
}


// #pragma mark - queues


http_t*
ConnectScheduler()
{
	return httpConnect2(kSchedulerSocket, 0, NULL, AF_LOCAL,
		HTTP_ENCRYPTION_NEVER, 1, 5000, NULL);
}


std::map<std::string, std::string>
ReadKnown()
{
	std::map<std::string, std::string> known;
	FILE* file = fopen(kKnownPath, "re");
	if (file == NULL)
		return known;
	char line[512];
	while (fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, "\n")] = '\0';
		char* tab = strchr(line, '\t');
		if (tab != NULL && tab[1] != '\0')
			known[std::string(line, tab)] = tab + 1;
	}
	fclose(file);
	return known;
}


void
WriteKnown(const std::map<std::string, std::string>& known)
{
	std::string text;
	for (const auto& entry : known)
		text += entry.first + "\t" + entry.second + "\n";
	if (!WriteWhole(kKnownPath, text, 0644))
		Say("%s was not written", kKnownPath);
}


struct Queue {
	std::string	name;
	std::string	info;
	std::string	model;
	std::string	place;
	std::string	uri;
	std::string	media;
	std::string	reason;
	int			state = 0;
	bool		color = false;
	bool		duplex = false;
	bool		trouble = false;
};


std::string
Text(ipp_attribute_t* attribute)
{
	const char* text = attribute == NULL
		? NULL : ippGetString(attribute, 0, NULL);
	return text == NULL ? "" : OneLine(text, 200);
}


// False when the scheduler does not answer. No queues is not an error.
bool
ReadQueues(http_t* http, std::vector<Queue>* queues)
{
	static const char* const kWanted[] = {"printer-name", "printer-info",
		"printer-make-and-model", "printer-location", "device-uri",
		"printer-state", "printer-state-reasons", "printer-state-message",
		"color-supported", "media-default", "sides-supported"};
	ipp_t* request = ippNewRequest(IPP_OP_CUPS_GET_PRINTERS);
	ippAddStrings(request, IPP_TAG_OPERATION, IPP_TAG_KEYWORD,
		"requested-attributes", sizeof(kWanted) / sizeof(kWanted[0]), NULL,
		kWanted);
	ipp_t* answer = cupsDoRequest(http, request, "/");
	if (answer == NULL)
		return false;
	ipp_status_t result = ippGetStatusCode(answer);
	if (result == IPP_STATUS_ERROR_NOT_FOUND) {
		ippDelete(answer);
		return true;
	}
	if (result >= IPP_STATUS_REDIRECTION_OTHER_SITE) {
		ippDelete(answer);
		return false;
	}
	Queue queue;
	std::string message;
	for (ipp_attribute_t* attribute = ippFirstAttribute(answer); ;
			attribute = ippNextAttribute(answer)) {
		const char* name = attribute == NULL ? NULL : ippGetName(attribute);
		if (name == NULL) {
			// A nameless attribute, or the end, closes one printer.
			if (queue.state == IPP_PSTATE_PROCESSING && queue.reason.empty()
				&& SaysUnreachable(message))
				queue.reason = PlainReason({"offline"}, &queue.trouble);
			if (!queue.name.empty())
				queues->push_back(queue);
			queue = Queue();
			message.clear();
			if (attribute == NULL)
				break;
			continue;
		}
		if (ippGetGroupTag(attribute) != IPP_TAG_PRINTER)
			continue;
		if (strcmp(name, "printer-name") == 0)
			queue.name = Text(attribute);
		else if (strcmp(name, "printer-info") == 0)
			queue.info = Text(attribute);
		else if (strcmp(name, "printer-make-and-model") == 0)
			queue.model = Text(attribute);
		else if (strcmp(name, "printer-location") == 0)
			queue.place = Text(attribute);
		else if (strcmp(name, "device-uri") == 0)
			queue.uri = Text(attribute);
		else if (strcmp(name, "media-default") == 0)
			queue.media = Text(attribute);
		else if (strcmp(name, "printer-state-message") == 0)
			message = Text(attribute);
		else if (strcmp(name, "printer-state") == 0)
			queue.state = ippGetInteger(attribute, 0);
		else if (strcmp(name, "color-supported") == 0)
			queue.color = ippGetBoolean(attribute, 0) != 0;
		else if (strcmp(name, "sides-supported") == 0)
			queue.duplex = ippGetCount(attribute) > 1;
		else if (strcmp(name, "printer-state-reasons") == 0) {
			std::vector<std::string> reasons;
			for (int i = 0; i < ippGetCount(attribute); i++) {
				const char* reason = ippGetString(attribute, i, NULL);
				if (reason != NULL)
					reasons.push_back(reason);
			}
			queue.reason = PlainReason(reasons, &queue.trouble);
		}
	}
	ippDelete(answer);
	return true;
}


bool
AddQueue(const std::string& queue, const FoundPrinter& printer,
	std::string uri)
{
	for (int attempt = 0; attempt < 2; attempt++) {
		// "everywhere" asks the printer what it can do. A printer that is
		// switched off keeps its jobs until it is back, and does not stop
		// the queue.
		if (RunProgram({"/usr/sbin/lpadmin", "-p", queue, "-E", "-v", uri,
				"-m", "everywhere", "-D", OneLine(printer.name, 120), "-L",
				OneLine(printer.place, 120), "-o", "printer-is-shared=false",
				"-o", "printer-error-policy=retry-job"}, 40))
			return true;
		// Old printers announce encryption that current TLS refuses.
		if (uri.compare(0, 7, "ipps://") != 0)
			break;
		uri.erase(3, 1);
	}
	return false;
}


// The address without the scheme: a queue that had to fall back to ipp must
// not look changed each time.
std::string
Address(const std::string& uri)
{
	size_t start = uri.find("://");
	return start == std::string::npos ? uri : uri.substr(start + 3);
}


// True when a printer is ready to use.
bool
LookForPrinters()
{
	std::vector<FoundPrinter> found = PrinterFinder::Find(kAnswerMs);
	http_t* http = ConnectScheduler();
	std::vector<Queue> queues;
	bool answered = http != NULL && ReadQueues(http, &queues);
	httpClose(http);
	if (!answered)
		return false;

	std::map<std::string, Queue> present;
	std::set<std::string> taken;
	for (const Queue& queue : queues) {
		present[queue.name] = queue;
		taken.insert(queue.name);
	}
	std::map<std::string, std::string> known = ReadKnown();
	for (const auto& entry : known)
		taken.insert(entry.second);

	std::set<std::string> seen;
	for (const FoundPrinter& printer : found) {
		if (!printer.driverless)
			continue;
		std::string key = OneLine(printer.uuid.empty()
			? "name:" + printer.name : printer.uuid, 200);
		auto entry = known.find(key);
		bool isNew = entry == known.end();
		if (isNew && known.size() >= kMaxPrinters)
			continue;
		std::string queue = isNew
			? QueueName(printer.name, taken) : entry->second;
		auto old = present.find(queue);
		if (old == present.end()
			|| Address(old->second.uri) != Address(printer.uri)) {
			if (!AddQueue(queue, printer, printer.uri)) {
				Say("%s was found but could not be added", queue.c_str());
				continue;
			}
			Say("%s is ready", queue.c_str());
		} else if (old->second.state == IPP_PSTATE_STOPPED)
			RunProgram({"/usr/sbin/cupsenable", queue}, 10);
		taken.insert(queue);
		seen.insert(queue);
		if (isNew) {
			known[key] = queue;
			WriteKnown(known);
		}
	}
	std::lock_guard<std::mutex> lock(sLock);
	sSeen = seen;
	return !seen.empty();
}


void
LookThread()
{
	while (true) {
		bool ready = LookForPrinters();
		// Show the change at once.
		int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
		struct sockaddr_un address = {};
		address.sun_family = AF_UNIX;
		strcpy(address.sun_path, kAskPath);
		sendto(fd, "jobs", 4, MSG_DONTWAIT, (struct sockaddr*)&address,
			sizeof(address));
		close(fd);

		std::unique_lock<std::mutex> lock(sLock);
		sWake.wait_for(lock, std::chrono::seconds(
			ready ? kLookSeconds : kLookSoonSeconds), [] { return sLookNow; });
		sLookNow = false;
	}
}


// #pragma mark - state


const char*
JobWord(ipp_jstate_t state)
{
	switch (state) {
		case IPP_JSTATE_PENDING:	return "waiting";
		case IPP_JSTATE_HELD:		return "held";
		case IPP_JSTATE_PROCESSING:	return "printing";
		case IPP_JSTATE_STOPPED:	return "stopped";
		case IPP_JSTATE_CANCELED:	return "canceled";
		case IPP_JSTATE_ABORTED:	return "failed";
		case IPP_JSTATE_COMPLETED:	return "done";
	}
	return "waiting";
}


// Writes the state file when something changed. True while jobs are active.
bool
WriteState(http_t** http, std::string* last)
{
	if (*http == NULL) {
		*http = ConnectScheduler();
	}
	std::vector<Queue> queues;
	std::string text;
	bool active = false;
	if (*http == NULL || !ReadQueues(*http, &queues)) {
		httpClose(*http);
		*http = NULL;
		text = "ready=0\n";
	} else {
		std::set<std::string> seen;
		{
			std::lock_guard<std::mutex> lock(sLock);
			seen = sSeen;
		}
		text = "ready=1\n";
		for (const Queue& queue : queues) {
			text += "printer=" + queue.name + "\nname="
				+ (queue.info.empty() ? queue.name : queue.info) + "\nmodel="
				+ queue.model + "\nplace=" + queue.place + "\nmedia="
				+ queue.media + "\ncolor=" + (queue.color ? "1" : "0")
				+ "\nduplex=" + (queue.duplex ? "1" : "0") + "\nseen="
				+ (seen.count(queue.name) != 0 ? "1" : "0") + "\nstate="
				+ (queue.state == IPP_PSTATE_STOPPED ? "stopped"
					: queue.state == IPP_PSTATE_PROCESSING ? "printing"
					: "idle") + "\ntrouble=" + (queue.trouble ? "1" : "0")
				+ "\nreason=" + queue.reason + "\n";
		}
		// Titles stay out of the file: every account may read it.
		cups_job_t* jobs = NULL;
		int count = cupsGetJobs2(*http, &jobs, NULL, 0, CUPS_WHICHJOBS_ALL);
		for (int i = 0; i < count; i++) {
			text += "job=" + std::to_string(jobs[i].id) + "\nqueue="
				+ OneLine(jobs[i].dest, 100) + "\njobstate="
				+ JobWord(jobs[i].state) + "\n";
			if (jobs[i].state < IPP_JSTATE_CANCELED)
				active = true;
		}
		cupsFreeJobs(count > 0 ? count : 0, jobs);
	}
	if (text != *last && WriteWhole(kStatePath, text, 0644))
		*last = text;
	return active || *http == NULL;
}


int
OpenAskSocket()
{
	int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
	if (fd < 0)
		return -1;
	struct sockaddr_un address = {};
	address.sun_family = AF_UNIX;
	strcpy(address.sun_path, kAskPath);
	unlink(kAskPath);
	if (bind(fd, (struct sockaddr*)&address, sizeof(address)) != 0
		|| chmod(kAskPath, 0666) != 0) {
		close(fd);
		return -1;
	}
	return fd;
}

}  // namespace


int
main()
{
	signal(SIGPIPE, SIG_IGN);
	umask(022);
	setenv("CUPS_SERVER", kSchedulerSocket, 1);
	// lpadmin and libcups print in the language of the environment.
	setenv("LC_ALL", "C.UTF-8", 1);
	if (!PrepareFolders())
		return 1;
	// The folder outlives a restart of the PC. Old news must not.
	unlink(kStatePath);
	int ask = OpenAskSocket();
	if (ask < 0) {
		Say("%s: %s", kAskPath, strerror(errno));
		return 1;
	}
	signal(SIGTERM, Stop);
	signal(SIGINT, Stop);
	std::thread(SchedulerThread).detach();
	std::thread(LookThread).detach();

	http_t* http = NULL;
	std::string last;
	while (true) {
		bool busy = WriteState(&http, &last);
		struct pollfd event = {ask, POLLIN, 0};
		if (poll(&event, 1, busy ? kBusyMs : kIdleMs) <= 0)
			continue;
		char text[16];
		ssize_t size;
		bool look = false;
		while ((size = recv(ask, text, sizeof(text), 0)) > 0)
			look = look || (size == 4 && memcmp(text, "look", 4) == 0);
		if (look) {
			std::lock_guard<std::mutex> lock(sLock);
			sLookNow = true;
			sWake.notify_one();
		}
		// Many questions at once get one answer.
		usleep(200000);
	}
}
