#ifndef KANSO_PRINT_STORE_H
#define KANSO_PRINT_STORE_H

#include <Message.h>
#include <SupportDefs.h>

// Printers live in the user printers directory. Each printer is a
// directory with a _printer record. Jobs are the other files in that
// directory. transport=file copies a committed spool into the record's
// address directory and writes a .job receipt beside it. A later driver
// reads that copy. This store does not render pages.

class BLocker;

class PrintStore {
public:
								PrintStore();
								~PrintStore();

			status_t			EnsureDefault();
			status_t			ActivePrinter(char* name, size_t size);
			status_t			SetActive(const char* name);
			status_t			AddPrinter(const char* name,
									const char* transport,
									const char* address);
			status_t			RemovePrinter(const char* name);
			status_t			ListPrinters(BMessage* out);
			status_t			ListJobs(const char* printer, BMessage* out);
			status_t			FillSettings(BMessage* out, float width,
									float height, bool landscape,
									int32 firstPage, int32 lastPage);
			status_t			DefaultSettings(BMessage* out);
			status_t			AcceptJob(const char* spoolPath,
									const char* jobName);
			status_t			PrintTestPage(const char* printer);
			status_t			CancelJob(const char* printer, const char* job);
			status_t			RestartJob(const char* printer, const char* job);
			status_t			DefaultAddress(char* path, size_t size);

private:
			status_t			PrintersDir(char* path, size_t size);
			status_t			ReloadUnlocked();
			// Caller holds fLock after ReloadUnlocked. AcceptJob passes
			// the active printer. The file copy and the .job receipt stay
			// the same for that path.
			status_t			DeliverUnlocked(const char* printer,
									const char* spoolPath, const char* jobName);
			int32				FindPrinter(const char* name) const;
			status_t			ReadRecord(const char* dir, char* transport,
									size_t transportSize, char* address,
									size_t addressSize, char* driver,
									size_t driverSize);
			status_t			WriteRecord(const char* dir, const char* name,
									const char* transport, const char* address,
									const char* driver);
			status_t			WriteActive(const char* name);
			void				SetStatus(const char* path, const char* status);

			BLocker*			fLock;
			char				fDir[1024];
			char				fActive[64];
			int32				fCount;
			char				fName[32][64];
			char				fTransport[32][32];
			char				fAddress[32][1024];
			char				fDriver[32][32];
};

#endif
