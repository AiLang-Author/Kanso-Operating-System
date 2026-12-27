#ifndef KANSO_JOB_WORKER_H
#define KANSO_JOB_WORKER_H

// Works on the spooled jobs, one at a time, in a thread of its own: an
// application must not stand still while its pages are rendered. Jobs for a
// real printer go on to CUPS. Check() follows them there.

#include <String.h>
#include <SupportDefs.h>

#include <condition_variable>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>

class PrintStore;
struct PrinterRecord;
struct PrinterState;

class JobWorker {
public:
								JobWorker(PrintStore* store);
								~JobWorker();

			// Takes up the jobs of the last session again.
			void				Resume();
			status_t			Add(const char* spoolPath, const char* title);
			status_t			PrintTestPage(const char* printer);
			status_t			Cancel(const char* printer, const char* job);
			status_t			Restart(const char* printer, const char* job);
			// Call every few seconds. False when nothing is printing.
			bool				Check(const PrinterState& state);

private:
	struct Job {
		std::string	path;
		std::string	title;
	};
	struct SentJob {
		std::string	path;
		std::string	title;
		std::string	queue;
		int32		missed;
	};
			void				Run();
			void				Process(const Job& job);
			status_t			MakePdf(const PrinterRecord& printer,
									const Job& job);
			status_t			SendToPrinter(const PrinterRecord& printer,
									const Job& job);
			void				Tell(const std::string& text);

			PrintStore*			fStore;
			std::mutex			fLock;
			std::condition_variable fWake;
			std::deque<Job>		fJobs;
			std::map<int32, SentJob> fSent;		// by CUPS job number
			std::map<std::string, std::pair<std::string, int32> > fTrouble;
			bool				fQuit;
			std::thread			fThread;
};

#endif
