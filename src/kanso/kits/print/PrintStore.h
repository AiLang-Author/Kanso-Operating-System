#ifndef KANSO_PRINT_STORE_H
#define KANSO_PRINT_STORE_H

#include <Message.h>
#include <SupportDefs.h>

// Printers live in the user printers directory. Each printer is a
// directory with a _printer record. Jobs are the other files in that
// directory. The transport says where the pages go:
//	cups	to the queue named by the address, see kanso-printers
//	pdf		to a PDF in the address directory
//	file	the spool is copied to the address directory, unrendered,
//			with a .job receipt beside it
// This store does not render pages, print_server does.

struct PrinterState;

class BLocker;

struct PrinterRecord {
			char				name[64];
			char				transport[32];
			char				address[1024];
};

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
			// Gives every printer the service made ready a record. The
			// first real printer becomes the default.
			status_t			SyncPrinters(const PrinterState& state);
			status_t			GetPrinter(const char* name,
									PrinterRecord* record);
			// The printer in whose directory the spool file lies.
			status_t			PrinterForJob(const char* spoolPath,
									PrinterRecord* record);
			status_t			CopySpool(const PrinterRecord& printer,
									const char* spoolPath, const char* jobName);
			// Makes the waiting job for a test page, without pages.
			status_t			MakeTestPage(const char* printer, char* path,
									size_t size);
	static	bool				IsTestPage(const char* spoolPath);
			status_t			JobPath(const char* printer, const char* job,
									char* path, size_t size);
	static	void				SetStatus(const char* path, const char* status);
	static	void				GetStatus(const char* path, char* status,
									size_t size);
			status_t			DefaultAddress(char* path, size_t size);

private:
			status_t			PrintersDir(char* path, size_t size);
			status_t			ReloadUnlocked();
			int32				FindPrinter(const char* name) const;
			status_t			ReadRecord(const char* dir, char* transport,
									size_t transportSize, char* address,
									size_t addressSize, char* driver,
									size_t driverSize);
			status_t			WriteRecord(const char* dir, const char* name,
									const char* transport, const char* address,
									const char* driver);
			status_t			WriteActive(const char* name);
			status_t			EnsurePdfUnlocked();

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
