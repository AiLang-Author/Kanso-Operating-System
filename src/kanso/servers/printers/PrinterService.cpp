// kanso-printers: makes the printers around the PC ready to use.
//
// It runs the CUPS scheduler, looks for printers on the network and on USB,
// and adds a queue for each one it finds. When a known printer turns up at
// another address, or is plugged in, its queue follows. USB printers that
// need no driver are reached through ipp-usb, which runs while one is
// connected. Everybody may read the result:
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
#include "UsbPrinters.h"

#include <PrinterFinder.h>

#include <cups/adminutil.h>
#include <cups/cups.h>

#include <dirent.h>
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

const char* const kUsbBridge = "/usr/bin/ipp-usb";
const char* const kUsbDir = "/var/run/kanso-printers/usb";

const int kAnswerMs = 2500;
const int kLookSeconds = 60;
// Printers are often switched on just after the PC.
const int kLookSoonSeconds = 10;
const int kBusyMs = 1500;
// Programs that print with lp do not tell this service.
const int kIdleMs = 3000;
const size_t kMaxPrinters = 30;

std::mutex sLock;
std::condition_variable sWake;
bool sLookNow = true;
std::set<std::string> sSeen;	// queues whose printer answered last time
bool sLooked = false;	// the first search is over
std::set<std::string> sNoDriver;	// printers that cannot be used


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


// Runs a program and waits at most seconds for it. Collects what it prints
// on standard output when asked to.
bool
RunProgram(const std::vector<std::string>& words, int seconds,
	std::string* output = NULL)
{
	std::vector<char*> arguments;
	for (const std::string& word : words)
		arguments.push_back(const_cast<char*>(word.c_str()));
	arguments.push_back(NULL);
	int ends[2] = {-1, -1};
	if (output != NULL && pipe2(ends, O_CLOEXEC | O_NONBLOCK) != 0)
		return false;
	pid_t child = fork();
	if (child == 0) {
		if (output != NULL)
			dup2(ends[1], STDOUT_FILENO);
		execv(arguments[0], arguments.data());
		_exit(127);
	}
	if (output != NULL)
		close(ends[1]);
	int status = 0;
	pid_t done = child < 0 ? child : 0;
	for (int i = 0; i < seconds * 20 && done == 0; i++) {
		done = waitpid(child, &status, WNOHANG);
		if (done < 0 && errno == EINTR)
			done = 0;
		char buffer[4096];
		ssize_t size;
		while (output != NULL
			&& (size = read(ends[0], buffer, sizeof(buffer))) > 0) {
			if (output->size() < 1024 * 1024)
				output->append(buffer, size);
		}
		if (done == 0)
			usleep(50000);
	}
	if (output != NULL)
		close(ends[0]);
	if (done != 0)
		return done == child && WIFEXITED(status) && WEXITSTATUS(status) == 0;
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
volatile pid_t sBridge = 0;


void
Stop(int)
{
	if (sScheduler > 0)
		kill(sScheduler, SIGTERM);
	if (sBridge > 0)
		kill(sBridge, SIGTERM);
	_exit(0);
}


// Starts a program that ends with this service, and waits for its end.
int
RunChild(const char* path, const char* argument, volatile pid_t* id)
{
	pid_t child = fork();
	if (child == 0) {
		// Leave nothing behind when this service is killed.
		prctl(PR_SET_PDEATHSIG, SIGTERM);
		signal(SIGTERM, SIG_DFL);
		signal(SIGINT, SIG_DFL);
		execl(path, path, argument, (char*)NULL);
		_exit(127);
	}
	*id = child;
	int status = 0;
	while (child > 0 && waitpid(child, &status, 0) < 0 && errno == EINTR)
		;
	*id = 0;
	return child < 0 ? -1 : status;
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


// What a stopped ipp-usb left would name ports that nobody answers.
void
ClearCableFolder()
{
	DIR* directory = opendir(kUsbDir);
	if (directory == NULL)
		return;
	while (struct dirent* entry = readdir(directory)) {
		if (entry->d_type == DT_REG)
			unlinkat(dirfd(directory), entry->d_name, 0);
	}
	closedir(directory);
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
	MakeFolder(kUsbDir, 0, 0, 0755);
	ClearCableFolder();
	return true;
}


void
SchedulerThread()
{
	while (true) {
		time_t started = time(NULL);
		int status = RunChild(kScheduler, "-f", &sScheduler);
		Say("the scheduler stopped (%d), starting it again", status);
		sleep(time(NULL) - started < 5 ? 10 : 1);
	}
}


// ipp-usb runs while a printer for it is connected.
void
BridgeThread()
{
	if (access(kUsbBridge, X_OK) != 0)
		return;
	while (true) {
		bool wanted = false;
		for (const UsbPrinter& printer : FindUsbPrinters())
			wanted = wanted || printer.driverless;
		if (wanted) {
			ClearCableFolder();
			time_t started = time(NULL);
			// "udev" means: end when the last printer is gone.
			int status = RunChild(kUsbBridge, "udev", &sBridge);
			if (status != 0)
				Say("ipp-usb stopped (%d)", status);
			ClearCableFolder();
			if (time(NULL) - started < 5)
				sleep(15);
		}
		sleep(2);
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


// The driver for a printer that needs one, or an empty name. CUPS knows
// which printers its drivers are for by their device id.
std::string
FindDriver(const std::string& deviceId)
{
	if (deviceId.empty())
		return "";
	std::string output;
	RunProgram({"/usr/sbin/lpinfo", "--device-id", deviceId, "-m"}, 30,
		&output);
	// "drv:///brlaser.drv/br2270d.ppd Brother HL-2270DW series, using ..."
	size_t start = 0;
	while (start < output.size()) {
		size_t end = output.find('\n', start);
		if (end == std::string::npos)
			end = output.size();
		std::string line = output.substr(start, end - start);
		start = end + 1;
		std::string name = line.substr(0, line.find(' '));
		if (name.size() > 4 && name.compare(name.size() - 4, 4, ".ppd") == 0)
			return name;
	}
	// Two languages that many office printers understand.
	size_t commands = deviceId.find("CMD:");
	if (commands == std::string::npos)
		commands = deviceId.find("COMMAND SET:");
	if (commands != std::string::npos) {
		std::string list = deviceId.substr(commands,
			deviceId.find(';', commands) - commands);
		for (char& c : list)
			c = toupper(c);
		if (list.find("POSTSCRIPT") != std::string::npos)
			return "drv:///sample.drv/generic.ppd";
		if (list.find("PCL") != std::string::npos
			&& list.find("PCLM") == std::string::npos)
			return "drv:///sample.drv/generpcl.ppd";
	}
	return "";
}


// Names one version of the description CUPS wrote for a queue. Empty when
// there is none: CUPS makes a queue before it has asked the printer, and keeps
// it when the printer does not answer. Such a queue cannot print.
std::string
Description(const std::string& queue)
{
	struct stat info;
	if (stat(("/etc/cups/ppd/" + queue + ".ppd").c_str(), &info) != 0)
		return "";
	return std::to_string(info.st_ino) + "/"
		+ std::to_string(info.st_mtim.tv_sec) + "/"
		+ std::to_string(info.st_mtim.tv_nsec);
}


bool
AddQueue(const std::string& queue, const FoundPrinter& printer,
	const std::string& driver)
{
	std::string uri = printer.uri;
	for (int attempt = 0; attempt < 2; attempt++) {
		std::string before = Description(queue);
		// "everywhere" asks the printer what it can do. A printer that is
		// switched off keeps its jobs until it is back, and does not stop
		// the queue.
		if (RunProgram({"/usr/sbin/lpadmin", "-p", queue, "-E", "-v", uri,
				"-m", driver, "-D", OneLine(printer.name, 120), "-L",
				OneLine(printer.place, 120), "-o", "printer-is-shared=false",
				"-o", "printer-error-policy=retry-job",
				// Pages for PostScript printers: CUPS would look for Poppler.
				"-o", "pdftops-renderer-default=gs"}, 40)) {
			// A queue that moves still has the old one.
			for (int wait = 0; wait < 100; wait++) {
				std::string now = Description(queue);
				if (!now.empty() && now != before)
					return true;
				usleep(200000);
			}
		}
		// Old printers announce encryption that current TLS refuses.
		if (uri.compare(0, 7, "ipps://") != 0)
			break;
		uri.erase(3, 1);
	}
	return false;
}


void
AddDevice(const char*, const char* id, const char* info, const char* model,
	const char* uri, const char*, void* list)
{
	if (uri == NULL || strncmp(uri, "usb://", 6) != 0)
		return;
	FoundPrinter printer;
	printer.name = model != NULL && model[0] != '\0'
		&& strcmp(model, "Unknown") != 0 ? model : info != NULL ? info : "";
	printer.model = printer.name;
	printer.uri = uri;
	printer.color = false;
	printer.driverless = false;
	printer.cable = true;
	printer.deviceId = id != NULL ? id : "";
	((std::vector<FoundPrinter>*)list)->push_back(printer);
}


// The printers on USB. Asking CUPS opens them, so it is only asked when one
// is connected that ipp-usb does not serve.
std::vector<FoundPrinter>
FindCablePrinters(http_t* http)
{
	std::vector<FoundPrinter> found = PrinterFinder::ReadCable(kUsbDir);
	std::vector<UsbPrinter> connected = FindUsbPrinters();
	bool ask = false;
	for (const UsbPrinter& printer : connected)
		ask = ask || !printer.driverless;
	if (!ask)
		return found;
	std::vector<FoundPrinter> devices;
	// CUPS marks this call as old and names no other. lpinfo uses it too.
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
	cupsGetDevices(http, 10, "usb", CUPS_EXCLUDE_NONE, AddDevice, &devices);
#pragma GCC diagnostic pop
	for (const FoundPrinter& device : devices) {
		bool served = false;
		for (const UsbPrinter& printer : connected) {
			served = served || (printer.driverless && !printer.serial.empty()
				&& device.uri.find("serial=" + printer.serial)
					!= std::string::npos);
		}
		if (!served)
			found.push_back(device);
	}
	return PrinterFinder::Merge(found);
}


// The address without the scheme: a queue that had to fall back to ipp must
// not look changed each time.
std::string
Address(const std::string& uri)
{
	size_t start = uri.find("://");
	return start == std::string::npos ? uri : uri.substr(start + 3);
}


// Adds what is new and moves what has moved. True when a printer is ready.
bool
AddPrinters(http_t* http, const std::vector<FoundPrinter>& found)
{
	std::vector<Queue> queues;
	if (!ReadQueues(http, &queues))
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
	std::set<std::string> noDriver;
	// Queues whose last change failed. Only this thread uses it.
	static std::set<std::string> failed;
	for (const FoundPrinter& printer : found) {
		// The address of a USB printer that needs a driver holds the serial
		// number. An id could only come from the network, which may be gone
		// next time.
		std::string key = OneLine(printer.cable && !printer.driverless
			? printer.uri : !printer.uuid.empty() ? printer.uuid
			: "name:" + printer.name, 300);
		auto entry = known.find(key);
		bool isNew = entry == known.end();
		if (isNew && known.size() >= kMaxPrinters)
			continue;
		std::string queue = isNew
			? QueueName(printer.name, taken) : entry->second;
		auto old = present.find(queue);
		if (old == present.end() || Description(queue).empty()
			|| failed.count(queue) != 0
			|| Address(old->second.uri) != Address(printer.uri)) {
			std::string driver = printer.driverless
				? "everywhere" : FindDriver(printer.deviceId);
			if (driver.empty()) {
				noDriver.insert(OneLine(printer.name, 120));
				continue;
			}
			if (!AddQueue(queue, printer, driver)) {
				Say("%s was found but could not be added", queue.c_str());
				failed.insert(queue);
				continue;
			}
			failed.erase(queue);
			Say("%s is ready (%s)", queue.c_str(), driver.c_str());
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
	sNoDriver = noDriver;
	return !seen.empty();
}


bool
LookForPrinters()
{
	http_t* http = ConnectScheduler();
	if (http == NULL)
		return false;
	// The cable first: it answers at once, the network takes its time. One
	// that needs a driver waits, as the network may offer a better way to it.
	std::vector<FoundPrinter> found = FindCablePrinters(http);
	std::vector<FoundPrinter> first;
	for (const FoundPrinter& printer : found) {
		if (printer.driverless)
			first.push_back(printer);
	}
	std::set<std::string> before;
	{
		std::lock_guard<std::mutex> lock(sLock);
		before = sSeen;
	}
	if (!first.empty()) {
		AddPrinters(http, first);
		std::lock_guard<std::mutex> lock(sLock);
		sSeen.insert(before.begin(), before.end());
	}
	std::vector<FoundPrinter> network = PrinterFinder::Find(kAnswerMs);
	found.insert(found.end(), network.begin(), network.end());
	// lpadmin may have taken longer than the scheduler keeps a connection.
	httpClose(http);
	http = ConnectScheduler();
	bool ready = http != NULL && AddPrinters(http,
		PrinterFinder::Merge(found));
	httpClose(http);
	std::lock_guard<std::mutex> lock(sLock);
	sLooked = true;
	return ready;
}


// Changes when a printer is plugged in or out, or ipp-usb is done with one.
std::string
CableState()
{
	std::string state;
	for (const UsbPrinter& printer : FindUsbPrinters())
		state += printer.device + "/" + printer.serial + "\n";
	for (const FoundPrinter& printer : PrinterFinder::ReadCable(kUsbDir))
		state += printer.uri + "\n";
	return state;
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
		std::set<std::string> noDriver;
		bool looked;
		{
			std::lock_guard<std::mutex> lock(sLock);
			seen = sSeen;
			noDriver = sNoDriver;
			looked = sLooked;
		}
		text = "ready=1\n";
		for (Queue& queue : queues) {
			if (Description(queue.name).empty())
				continue;
			// CUPS waits for a USB printer without saying so.
			if (looked && queue.state == IPP_PSTATE_PROCESSING
				&& queue.uri.compare(0, 6, "usb://") == 0
				&& seen.count(queue.name) == 0)
				queue.reason = PlainReason({"offline"}, &queue.trouble);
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
		for (const std::string& name : noDriver)
			text += "nodriver=" + name + "\n";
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
	std::thread(BridgeThread).detach();
	std::thread(LookThread).detach();

	http_t* http = NULL;
	std::string last;
	std::string cable;
	while (true) {
		bool busy = WriteState(&http, &last);
		struct pollfd event = {ask, POLLIN, 0};
		poll(&event, 1, busy ? kBusyMs : kIdleMs);
		std::string now = CableState();
		bool look = now != cable;
		cable = now;
		char text[16];
		ssize_t size;
		while ((size = recv(ask, text, sizeof(text), 0)) > 0)
			look = look || (size == 4 && memcmp(text, "look", 4) == 0);
		if (look) {
			std::lock_guard<std::mutex> lock(sLock);
			sLookNow = true;
			sWake.notify_one();
		}
		// Many questions at once get one answer.
		if ((event.revents & POLLIN) != 0)
			usleep(200000);
	}
}
