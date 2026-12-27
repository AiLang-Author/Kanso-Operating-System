#include "JobWorker.h"

#include "JobRenderer.h"

#include <Alert.h>
#include <Message.h>
#include <Node.h>
#include <TypeConstants.h>

#include <PrintStore.h>
#include <PrinterState.h>
#include <pr_server.h>

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <vector>

extern char** environ;

namespace {

// The number of the job in CUPS, on the spool file.
const char* const kNumberAttribute = "_spool/Queue Job";
// Check() runs about every two seconds.
const int32 kTroubleChecks = 4;
const int32 kMissedChecks = 10;
const time_t kKeepSeconds = 7 * 24 * 60 * 60;


// Runs a program and returns what it printed. Empty output on failure.
bool
Run(const std::vector<std::string>& words, std::string* output)
{
	int ends[2];
	if (pipe2(ends, O_CLOEXEC) != 0)
		return false;
	posix_spawn_file_actions_t actions;
	posix_spawn_file_actions_init(&actions);
	posix_spawn_file_actions_addopen(&actions, 0, "/dev/null", O_RDONLY, 0);
	posix_spawn_file_actions_adddup2(&actions, ends[1], 1);
	posix_spawn_file_actions_adddup2(&actions, ends[1], 2);
	std::vector<char*> arguments;
	for (const std::string& word : words)
		arguments.push_back(const_cast<char*>(word.c_str()));
	arguments.push_back(NULL);
	pid_t child = -1;
	int error = posix_spawn(&child, arguments[0], &actions, NULL,
		arguments.data(), environ);
	posix_spawn_file_actions_destroy(&actions);
	close(ends[1]);
	if (error != 0) {
		close(ends[0]);
		return false;
	}
	time_t end = time(NULL) + 30;
	bool late = false;
	char buffer[512];
	while (true) {
		struct pollfd event = {ends[0], POLLIN, 0};
		int ready = poll(&event, 1, 1000);
		if (ready > 0) {
			ssize_t size = read(ends[0], buffer, sizeof(buffer));
			if (size <= 0)
				break;
			if (output->size() < 4096)
				output->append(buffer, size);
		} else if (time(NULL) >= end) {
			kill(child, SIGKILL);
			late = true;
			break;
		}
	}
	close(ends[0]);
	int status = 0;
	while (waitpid(child, &status, 0) < 0 && errno == EINTR)
		;
	return !late && WIFEXITED(status) && WEXITSTATUS(status) == 0;
}


// A file name from a job title: "Letter to Ana.odt" gives "Letter to Ana".
std::string
FileTitle(const std::string& title)
{
	std::string name;
	for (unsigned char c : title)
		name += c < 0x20 || c == 0x7f || c == '/' ? ' ' : (char)c;
	size_t dot = name.rfind('.');
	if (dot != std::string::npos && dot > 0 && name.size() - dot <= 5)
		name.resize(dot);
	size_t length = 80;
	if (name.size() > length) {
		while (length > 0 && ((unsigned char)name[length] & 0xc0) == 0x80)
			length--;
		name.resize(length);
	}
	while (!name.empty() && (name[0] == '.' || name[0] == ' '))
		name.erase(0, 1);
	while (!name.empty() && name.back() == ' ')
		name.pop_back();
	return name.empty() ? "Printed pages" : name;
}


const char*
PaperName(BRect paper)
{
	float width = min_c(paper.Width(), paper.Height());
	float height = max_c(paper.Width(), paper.Height());
	static const struct {
		const char* name;
		float width;
		float height;
	} kPapers[] = {{"Letter", 612, 792}, {"Legal", 612, 1008},
		{"A4", 595, 842}, {"A5", 420, 595}, {"A3", 842, 1191}};
	for (const auto& entry : kPapers) {
		if (width > entry.width - 3 && width < entry.width + 3
			&& height > entry.height - 3 && height < entry.height + 3)
			return entry.name;
	}
	return NULL;
}

}  // namespace


JobWorker::JobWorker(PrintStore* store)
	:
	fStore(store),
	fQuit(false),
	fThread([this] { Run(); })
{
}


JobWorker::~JobWorker()
{
	{
		std::lock_guard<std::mutex> lock(fLock);
		fQuit = true;
		fWake.notify_all();
	}
	fThread.join();
}


void
JobWorker::Resume()
{
	BMessage printers;
	if (fStore->ListPrinters(&printers) != B_OK)
		return;
	const char* printer = NULL;
	for (int32 i = 0; printers.FindString("name", i, &printer) == B_OK; i++) {
		const char* transport = "";
		const char* queue = "";
		printers.FindString("transport", i, &transport);
		printers.FindString("address", i, &queue);
		if (strcmp(transport, "file") == 0)
			continue;
		BMessage jobs;
		fStore->ListJobs(printer, &jobs);
		const char* job = NULL;
		for (int32 j = 0; jobs.FindString("job", j, &job) == B_OK; j++) {
			char path[1400];
			char status[32];
			const char* title = job;
			if (fStore->JobPath(printer, job, path, sizeof(path)) != B_OK)
				continue;
			jobs.FindString("description", j, &title);
			PrintStore::GetStatus(path, status, sizeof(status));
			struct stat info;
			if (strcmp(status, PSRV_JOB_STATUS_COMPLETED) == 0) {
				if (stat(path, &info) == 0
					&& info.st_mtime + kKeepSeconds < time(NULL))
					unlink(path);
				continue;
			}
			if (strcmp(status, PSRV_JOB_STATUS_PROCESSING) != 0)
				continue;
			int32 number = 0;
			BNode node(path);
			node.ReadAttr(kNumberAttribute, B_INT32_TYPE, 0, &number,
				sizeof(number));
			if (number > 0) {
				std::lock_guard<std::mutex> lock(fLock);
				fSent[number] = {path, title, queue, 0};
			} else
				PrintStore::SetStatus(path, PSRV_JOB_STATUS_FAILED);
		}
	}
}


status_t
JobWorker::Add(const char* spoolPath, const char* title)
{
	PrinterRecord printer;
	status_t status = fStore->PrinterForJob(spoolPath, &printer);
	if (status != B_OK)
		return status;
	PrintStore::SetStatus(spoolPath, PSRV_JOB_STATUS_WAITING);
	std::lock_guard<std::mutex> lock(fLock);
	fJobs.push_back({spoolPath, title != NULL ? title : ""});
	fWake.notify_all();
	return B_OK;
}


status_t
JobWorker::PrintTestPage(const char* printer)
{
	char path[1400];
	status_t status = fStore->MakeTestPage(printer, path, sizeof(path));
	return status == B_OK ? Add(path, "Test page") : status;
}


status_t
JobWorker::Cancel(const char* printer, const char* job)
{
	char path[1400];
	status_t status = fStore->JobPath(printer, job, path, sizeof(path));
	if (status != B_OK)
		return status;
	std::string cancel;
	{
		std::lock_guard<std::mutex> lock(fLock);
		for (auto entry = fJobs.begin(); entry != fJobs.end(); entry++) {
			if (entry->path == path) {
				fJobs.erase(entry);
				break;
			}
		}
		for (auto entry = fSent.begin(); entry != fSent.end(); entry++) {
			if (entry->second.path == path) {
				cancel = entry->second.queue + "-"
					+ std::to_string(entry->first);
				fSent.erase(entry);
				break;
			}
		}
	}
	char text[32];
	PrintStore::GetStatus(path, text, sizeof(text));
	if (!cancel.empty()) {
		// It may have come out just now. The job is over in any case.
		std::string output;
		::Run({"/usr/bin/cancel", cancel}, &output);
	} else if (strcmp(text, PSRV_JOB_STATUS_PROCESSING) == 0)
		return B_BUSY;
	return unlink(path) == 0 ? B_OK : B_IO_ERROR;
}


status_t
JobWorker::Restart(const char* printer, const char* job)
{
	char path[1400];
	status_t status = fStore->JobPath(printer, job, path, sizeof(path));
	if (status != B_OK)
		return status;
	char text[32];
	PrintStore::GetStatus(path, text, sizeof(text));
	if (strcmp(text, PSRV_JOB_STATUS_FAILED) != 0)
		return B_BAD_VALUE;
	char title[240] = "";
	BNode node(path);
	node.RemoveAttr(kNumberAttribute);
	node.ReadAttr(PSRV_SPOOL_ATTR_DESCRIPTION, B_STRING_TYPE, 0, title,
		sizeof(title) - 1);
	return Add(path, title);
}


bool
JobWorker::Check(const PrinterState& state)
{
	std::vector<std::string> texts;
	bool busy;
	{
		std::lock_guard<std::mutex> lock(fLock);
		std::map<std::string, std::string> waiting;
		for (auto entry = fSent.begin();
				state.ready && entry != fSent.end();) {
			SentJob& job = entry->second;
			auto found = state.jobs.find(entry->first);
			std::string now = found == state.jobs.end() ? "" : found->second;
			// CUPS forgets old jobs. The state may also be older than a
			// job that was sent a moment ago.
			if (now.empty() && ++job.missed >= kMissedChecks)
				now = "done";
			if (now == "done")
				PrintStore::SetStatus(job.path.c_str(),
					PSRV_JOB_STATUS_COMPLETED);
			else if (now == "failed" || now == "canceled") {
				PrintStore::SetStatus(job.path.c_str(),
					PSRV_JOB_STATUS_FAILED);
				if (now == "failed") {
					texts.push_back("\"" + job.title
						+ "\" was not printed. The printer did not accept it.");
				}
			} else {
				waiting.insert({job.queue, job.title});
				entry++;
				continue;
			}
			entry = fSent.erase(entry);
		}

		// Somebody waits for pages and the printer needs help: say so, once
		// for each problem, and not for one that passes by itself.
		for (const ReadyPrinter& printer : state.printers) {
			auto job = waiting.find(printer.queue);
			if (job == waiting.end() || !printer.trouble) {
				fTrouble.erase(printer.queue);
				continue;
			}
			std::pair<std::string, int32>& trouble = fTrouble[printer.queue];
			if (trouble.first != printer.reason)
				trouble = {printer.reason, 0};
			if (++trouble.second == kTroubleChecks) {
				texts.push_back(printer.name + "\n\n" + printer.reason
					+ "\n\n\"" + job->second
					+ "\" will print once that is fixed.");
			}
		}
		busy = !fSent.empty() || !fJobs.empty();
	}
	for (const std::string& text : texts)
		Tell(text);
	return busy;
}


void
JobWorker::Run()
{
	while (true) {
		Job job;
		{
			std::unique_lock<std::mutex> lock(fLock);
			fWake.wait(lock, [this] { return fQuit || !fJobs.empty(); });
			if (fQuit)
				return;
			job = fJobs.front();
			fJobs.pop_front();
			// Under the lock, so that Cancel finds the job in one state.
			PrintStore::SetStatus(job.path.c_str(),
				PSRV_JOB_STATUS_PROCESSING);
		}
		Process(job);
	}
}


void
JobWorker::Process(const Job& job)
{
	PrinterRecord printer;
	status_t status = fStore->PrinterForJob(job.path.c_str(), &printer);
	bool sent = false;
	if (status == B_OK) {
		if (strcmp(printer.transport, "cups") == 0) {
			status = SendToPrinter(printer, job);
			sent = status == B_OK;
		} else if (strcmp(printer.transport, "pdf") == 0)
			status = MakePdf(printer, job);
		else if (strcmp(printer.transport, "file") == 0) {
			status = fStore->CopySpool(printer, job.path.c_str(),
				job.title.c_str());
		} else
			status = B_UNSUPPORTED;
	}
	if (status == B_OK) {
		if (!sent)
			PrintStore::SetStatus(job.path.c_str(), PSRV_JOB_STATUS_COMPLETED);
		return;
	}
	fprintf(stderr, "print_server: \"%s\" failed: %s\n", job.title.c_str(),
		strerror(status));
	PrintStore::SetStatus(job.path.c_str(), PSRV_JOB_STATUS_FAILED);
	Tell("\"" + job.title + "\" was not printed.\n\n"
		+ (status == B_DEVICE_FULL ? "The disk is full."
			: status == B_NOT_ALLOWED ? "Its folder cannot be written."
			: "The printing service did not take it. Try it again from the "
				"Printers window."));
}


status_t
JobWorker::MakePdf(const PrinterRecord& printer, const Job& job)
{
	if (mkdir(printer.address, 0755) != 0 && errno != EEXIST)
		return B_NOT_ALLOWED;
	std::string title = FileTitle(job.title);
	std::string path;
	int fd = -1;
	for (int n = 1; n < 1000 && fd < 0; n++) {
		path = std::string(printer.address) + "/" + title
			+ (n > 1 ? " " + std::to_string(n) : "") + ".pdf";
		fd = open(path.c_str(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0644);
		if (fd < 0 && errno != EEXIST)
			return errno == ENOSPC ? B_DEVICE_FULL : B_NOT_ALLOWED;
	}
	if (fd < 0)
		return B_FILE_EXISTS;
	status_t status;
	if (PrintStore::IsTestPage(job.path.c_str()))
		status = RenderTestPage(printer.name, BRect(), fd);
	else {
		RenderedJob rendered;
		status = RenderSpoolFile(job.path.c_str(), fd, &rendered);
	}
	if (status != B_OK)
		unlink(path.c_str());
	return status;
}


status_t
JobWorker::SendToPrinter(const PrinterRecord& printer, const Job& job)
{
	// Beside the PDFs' folder nothing of a job stays behind: the file is
	// removed when lp has handed it over.
	char path[1100];
	status_t status = fStore->DefaultAddress(path, sizeof(path));
	if (status != B_OK)
		return status;
	strlcat(path, "/pages-XXXXXX", sizeof(path));
	int fd = mkostemp(path, O_CLOEXEC);
	if (fd < 0)
		return errno == ENOSPC ? B_DEVICE_FULL : B_NOT_ALLOWED;

	RenderedJob rendered;
	if (PrintStore::IsTestPage(job.path.c_str())) {
		PrinterState state = PrinterState::Read();
		const ReadyPrinter* ready = state.Find(printer.address);
		bool a4 = ready != NULL && ready->media.compare(0, 6, "iso_a4") == 0;
		rendered.paper = a4 ? BRect(0, 0, 595, 842) : BRect(0, 0, 612, 792);
		status = RenderTestPage(ready != NULL ? ready->name.c_str()
			: printer.name, rendered.paper, fd);
	} else
		status = RenderSpoolFile(job.path.c_str(), fd, &rendered);
	if (status != B_OK) {
		unlink(path);
		return status;
	}

	std::vector<std::string> words = {"/usr/bin/lp", "-d", printer.address,
		"-t", job.title.empty() ? "Kanso" : job.title};
	int32 copies = 1;
	rendered.settings.FindInt32(PSRV_FIELD_COPIES, &copies);
	if (copies > 1) {
		words.push_back("-n");
		words.push_back(std::to_string(min_c(copies, 999)));
	}
	const char* paper = PaperName(rendered.paper);
	if (paper != NULL) {
		words.push_back("-o");
		words.push_back(std::string("media=") + paper);
	}
	bool both = false;
	if (rendered.settings.FindBool("duplex", &both) == B_OK && both) {
		bool wide = rendered.paper.Width() > rendered.paper.Height();
		words.push_back("-o");
		words.push_back(wide
			? "sides=two-sided-short-edge" : "sides=two-sided-long-edge");
	}
	bool color = true;
	if (rendered.settings.FindBool("use_color", &color) == B_OK && !color) {
		words.push_back("-o");
		words.push_back("print-color-mode=monochrome");
	}
	words.push_back("--");
	words.push_back(path);

	// "request id is Office-12 (1 file(s))"
	std::string output;
	bool ok = ::Run(words, &output);
	unlink(path);
	std::string start = std::string(" ") + printer.address + "-";
	size_t at = output.find(start);
	int32 number = ok && at != std::string::npos
		? atoi(output.c_str() + at + start.size()) : 0;
	if (number <= 0) {
		fprintf(stderr, "print_server: lp: %s\n", output.c_str());
		return B_ERROR;
	}
	BNode node(job.path.c_str());
	node.WriteAttr(kNumberAttribute, B_INT32_TYPE, 0, &number,
		sizeof(number));
	{
		std::lock_guard<std::mutex> lock(fLock);
		fSent[number] = {job.path, job.title, printer.address, 0};
	}
	PrinterState::Ask("jobs");
	return B_OK;
}


void
JobWorker::Tell(const std::string& text)
{
	BAlert* alert = new BAlert("Printing", text.c_str(), "OK", NULL, NULL,
		B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	// Without waiting: printing goes on behind it.
	alert->Go(NULL);
}
