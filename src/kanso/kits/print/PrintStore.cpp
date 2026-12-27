#include "PrintStore.h"

#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Node.h>
#include <Path.h>
#include <String.h>

#include <Autolock.h>
#include <Locker.h>

#include <PrinterState.h>
#include <pr_server.h>

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <new>
#include <string>

namespace {

const float kMargin = 18.0f;
const int64 kResolution = 72;
const char* const kPdfPrinter = "Save as PDF";
const char* const kTestPageText = "Test page\n";

bool
NameOk(const char* name)
{
	if (name == NULL || name[0] == '\0' || name[0] == '.')
		return false;
	size_t length = strlen(name);
	if (length > 48)
		return false;
	for (size_t i = 0; i < length; i++) {
		unsigned char c = (unsigned char)name[i];
		bool letter = (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
		bool digit = c >= '0' && c <= '9';
		if (letter || digit || c == ' ' || c == '_' || c == '-' || c == '.')
			continue;
		return false;
	}
	return true;
}


void
CopyField(char* dest, size_t size, const char* src)
{
	if (size == 0)
		return;
	if (src == NULL)
		src = "";
	snprintf(dest, size, "%s", src);
}


// The same rule as NameOk, for names that come from a printer.
void
FolderName(const std::string& name, char* folder, size_t size)
{
	size_t length = 0;
	for (size_t i = 0; i < name.size() && length < 44 && length + 1 < size;
			i++) {
		char c = name[i];
		char one[2] = {c, '\0'};
		if (length == 0 && (c == '.' || c == ' '))
			continue;
		if (c != '.' && !NameOk(one))
			c = ' ';
		if (c == ' ' && length > 0 && folder[length - 1] == ' ')
			continue;
		folder[length++] = c;
	}
	while (length > 0 && folder[length - 1] == ' ')
		length--;
	folder[length] = '\0';
	if (length == 0)
		CopyField(folder, size, "Printer");
}


status_t
MakeDir(const char* path)
{
	if (path == NULL || path[0] != '/')
		return B_BAD_VALUE;
	char buf[1024];
	size_t length = strlen(path);
	if (length == 0 || length >= sizeof(buf))
		return B_NAME_TOO_LONG;
	memcpy(buf, path, length + 1);
	for (size_t i = 1; i < length; i++) {
		if (buf[i] != '/')
			continue;
		buf[i] = '\0';
		if (mkdir(buf, 0755) != 0 && errno != EEXIST) {
			buf[i] = '/';
			return B_IO_ERROR;
		}
		buf[i] = '/';
	}
	if (mkdir(buf, 0755) != 0 && errno != EEXIST)
		return B_IO_ERROR;
	return B_OK;
}


bool
ReadKey(FILE* file, const char* key, char* dest, size_t size)
{
	char line[1200];
	rewind(file);
	size_t keyLen = strlen(key);
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, key, keyLen) != 0 || line[keyLen] != '=')
			continue;
		char* value = line + keyLen + 1;
		size_t n = strlen(value);
		while (n > 0 && (value[n - 1] == '\n' || value[n - 1] == '\r')) {
			value[n - 1] = '\0';
			n--;
		}
		CopyField(dest, size, value);
		return true;
	}
	return false;
}


status_t
CopyFile(const char* from, const char* to)
{
	FILE* in = fopen(from, "rb");
	if (in == NULL)
		return B_ENTRY_NOT_FOUND;
	FILE* out = fopen(to, "wb");
	if (out == NULL) {
		fclose(in);
		return B_IO_ERROR;
	}
	char buf[8192];
	size_t n;
	status_t status = B_OK;
	while ((n = fread(buf, 1, sizeof(buf), in)) > 0) {
		if (fwrite(buf, 1, n, out) != n) {
			status = B_IO_ERROR;
			break;
		}
	}
	if (ferror(in))
		status = B_IO_ERROR;
	if (fclose(out) != 0)
		status = B_IO_ERROR;
	fclose(in);
	if (status != B_OK)
		unlink(to);
	return status;
}


bool
InsideDir(const char* dir, const char* path, char* base, size_t baseSize)
{
	char* realDir = realpath(dir, NULL);
	char* realPath = realpath(path, NULL);
	if (realDir == NULL || realPath == NULL) {
		free(realDir);
		free(realPath);
		return false;
	}
	size_t dirLen = strlen(realDir);
	bool inside = strncmp(realPath, realDir, dirLen) == 0
		&& realPath[dirLen] == '/';
	const char* name = realPath + dirLen + 1;
	if (inside && (name[0] == '\0' || strchr(name, '/') != NULL))
		inside = false;
	if (inside)
		CopyField(base, baseSize, name);
	free(realDir);
	free(realPath);
	return inside;
}

}  // namespace


PrintStore::PrintStore()
	:
	fLock(new BLocker("print-store")),
	fCount(0)
{
	fDir[0] = '\0';
	fActive[0] = '\0';
}


PrintStore::~PrintStore()
{
	delete fLock;
}


status_t
PrintStore::PrintersDir(char* path, size_t size)
{
	BPath printers;
	status_t status = find_directory(B_USER_PRINTERS_DIRECTORY, &printers,
		true);
	if (status != B_OK)
		return status;
	CopyField(path, size, printers.Path());
	return MakeDir(path);
}


status_t
PrintStore::DefaultAddress(char* path, size_t size)
{
	BPath spool;
	status_t status = find_directory(B_USER_SPOOL_DIRECTORY, &spool, true);
	if (status != B_OK)
		return status;
	char buf[1024];
	snprintf(buf, sizeof(buf), "%s/print", spool.Path());
	status = MakeDir(buf);
	if (status != B_OK)
		return status;
	CopyField(path, size, buf);
	return B_OK;
}


status_t
PrintStore::ReadRecord(const char* dir, char* transport, size_t transportSize,
	char* address, size_t addressSize, char* driver, size_t driverSize)
{
	char path[1200];
	snprintf(path, sizeof(path), "%s/_printer", dir);
	FILE* file = fopen(path, "r");
	if (file == NULL)
		return B_ENTRY_NOT_FOUND;
	CopyField(transport, transportSize, "file");
	address[0] = '\0';
	CopyField(driver, driverSize, "Preview");
	ReadKey(file, "transport", transport, transportSize);
	ReadKey(file, "address", address, addressSize);
	ReadKey(file, "driver", driver, driverSize);
	fclose(file);
	if (address[0] == '\0')
		return B_BAD_DATA;
	return B_OK;
}


status_t
PrintStore::WriteRecord(const char* dir, const char* name,
	const char* transport, const char* address, const char* driver)
{
	status_t status = MakeDir(dir);
	if (status != B_OK)
		return status;
	char path[1200];
	snprintf(path, sizeof(path), "%s/_printer", dir);
	char tmp[1200];
	snprintf(tmp, sizeof(tmp), "%s/_printer.new", dir);
	FILE* file = fopen(tmp, "w");
	if (file == NULL)
		return B_IO_ERROR;
	fprintf(file, "name=%s\ntransport=%s\naddress=%s\ndriver=%s\n",
		name, transport, address, driver);
	if (fclose(file) != 0) {
		unlink(tmp);
		return B_IO_ERROR;
	}
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return B_IO_ERROR;
	}
	return B_OK;
}


status_t
PrintStore::WriteActive(const char* name)
{
	char path[1200];
	snprintf(path, sizeof(path), "%s/active", fDir);
	char tmp[1200];
	snprintf(tmp, sizeof(tmp), "%s/active.new", fDir);
	FILE* file = fopen(tmp, "w");
	if (file == NULL)
		return B_IO_ERROR;
	fprintf(file, "%s\n", name);
	if (fclose(file) != 0 || rename(tmp, path) != 0) {
		unlink(tmp);
		return B_IO_ERROR;
	}
	CopyField(fActive, sizeof(fActive), name);
	return B_OK;
}


status_t
PrintStore::ReloadUnlocked()
{
	fCount = 0;
	fActive[0] = '\0';
	status_t status = PrintersDir(fDir, sizeof(fDir));
	if (status != B_OK)
		return status;

	char activePath[1200];
	snprintf(activePath, sizeof(activePath), "%s/active", fDir);
	FILE* active = fopen(activePath, "r");
	if (active != NULL) {
		char line[80];
		if (fgets(line, sizeof(line), active) != NULL) {
			size_t n = strlen(line);
			while (n > 0 && (line[n - 1] == '\n' || line[n - 1] == '\r')) {
				line[n - 1] = '\0';
				n--;
			}
			if (NameOk(line))
				CopyField(fActive, sizeof(fActive), line);
		}
		fclose(active);
	}

	// glibc readdir and the flat dirent layout do not agree on d_name.
	// BDirectory reads names through the storage kit.
	BDirectory directory;
	status_t dirStatus = directory.SetTo(fDir);
	if (dirStatus != B_OK)
		return dirStatus;
	BEntry entry;
	while (fCount < 32 && directory.GetNextEntry(&entry) == B_OK) {
		char name[B_FILE_NAME_LENGTH];
		if (entry.GetName(name) != B_OK || !NameOk(name) || !entry.IsDirectory())
			continue;
		char child[1200];
		snprintf(child, sizeof(child), "%s/%s", fDir, name);
		char transport[32];
		char address[1024];
		char driver[32];
		if (ReadRecord(child, transport, sizeof(transport), address,
				sizeof(address), driver, sizeof(driver)) != B_OK)
			continue;
		CopyField(fName[fCount], sizeof(fName[fCount]), name);
		CopyField(fTransport[fCount], sizeof(fTransport[fCount]), transport);
		CopyField(fAddress[fCount], sizeof(fAddress[fCount]), address);
		CopyField(fDriver[fCount], sizeof(fDriver[fCount]), driver);
		fCount++;
	}

	bool found = false;
	for (int32 i = 0; i < fCount; i++) {
		if (strcmp(fName[i], fActive) == 0)
			found = true;
	}
	if (!found)
		fActive[0] = '\0';
	if (fActive[0] == '\0' && fCount > 0)
		WriteActive(fName[0]);
	return B_OK;
}


status_t
PrintStore::EnsurePdfUnlocked()
{
	BPath documents;
	status_t status = find_directory(B_USER_DIRECTORY, &documents);
	if (status == B_OK)
		status = documents.Append("Documents");
	if (status != B_OK)
		return status;
	char dir[1200];
	snprintf(dir, sizeof(dir), "%s/%s", fDir, kPdfPrinter);
	status = WriteRecord(dir, kPdfPrinter, "pdf", documents.Path(), "PDF");
	if (status != B_OK)
		return status;

	// Older versions made "Local", which kept jobs in a form that nothing
	// opens. Its job files stay on the disk.
	int32 local = FindPrinter("Local");
	char address[1024];
	bool replace = local >= 0 && strcmp(fTransport[local], "file") == 0
		&& DefaultAddress(address, sizeof(address)) == B_OK
		&& strcmp(fAddress[local], address) == 0;
	if (replace) {
		snprintf(dir, sizeof(dir), "%s/Local/_printer", fDir);
		unlink(dir);
		snprintf(dir, sizeof(dir), "%s/Local", fDir);
		rmdir(dir);
	}
	if (fActive[0] == '\0' || (replace && strcmp(fActive, "Local") == 0))
		status = WriteActive(kPdfPrinter);
	return status;
}


status_t
PrintStore::EnsureDefault()
{
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	if (FindPrinter(kPdfPrinter) >= 0)
		return B_OK;
	status = EnsurePdfUnlocked();
	if (status != B_OK)
		return status;
	return ReloadUnlocked();
}


status_t
PrintStore::SyncPrinters(const PrinterState& state)
{
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	bool changed = false;
	for (const ReadyPrinter& printer : state.printers) {
		bool known = false;
		for (int32 i = 0; i < fCount; i++) {
			known = known || (strcmp(fTransport[i], "cups") == 0
				&& printer.queue == fAddress[i]);
		}
		if (known || printer.queue.empty())
			continue;
		char base[64];
		FolderName(printer.name, base, sizeof(base));
		char name[64];
		char dir[1200];
		CopyField(name, sizeof(name), base);
		for (int n = 2; ; n++) {
			// Any directory counts, also one without a record: its files
			// belong to another printer.
			snprintf(dir, sizeof(dir), "%s/%s", fDir, name);
			if (access(dir, F_OK) != 0 || n > 99)
				break;
			snprintf(name, sizeof(name), "%.44s %d", base, n);
		}
		status = WriteRecord(dir, name, "cups", printer.queue.c_str(),
			"Automatic");
		if (status != B_OK)
			return status;
		// Somebody with a real printer wants that one, not the PDF. Only
		// the first printer does this: later the choice is the user's.
		bool first = true;
		for (int32 i = 0; i < fCount; i++)
			first = first && strcmp(fTransport[i], "cups") != 0;
		if (first && (fActive[0] == '\0'
				|| strcmp(fActive, kPdfPrinter) == 0))
			WriteActive(name);
		changed = true;
		status = ReloadUnlocked();
		if (status != B_OK)
			return status;
	}
	return changed ? B_OK : B_NAME_IN_USE;
}


status_t
PrintStore::ActivePrinter(char* name, size_t size)
{
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	if (fActive[0] == '\0')
		return B_NAME_NOT_FOUND;
	CopyField(name, size, fActive);
	return B_OK;
}


status_t
PrintStore::SetActive(const char* name)
{
	if (!NameOk(name))
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	for (int32 i = 0; i < fCount; i++) {
		if (strcmp(fName[i], name) == 0)
			return WriteActive(name);
	}
	return B_NAME_NOT_FOUND;
}


status_t
PrintStore::AddPrinter(const char* name, const char* transport,
	const char* address)
{
	if (!NameOk(name))
		return B_BAD_VALUE;
	if (transport == NULL || strcmp(transport, "file") != 0)
		return B_BAD_VALUE;
	if (address == NULL || address[0] != '/')
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	for (int32 i = 0; i < fCount; i++) {
		if (strcmp(fName[i], name) == 0)
			return B_FILE_EXISTS;
	}
	status = MakeDir(address);
	if (status != B_OK)
		return status;
	char dir[1200];
	snprintf(dir, sizeof(dir), "%s/%s", fDir, name);
	status = WriteRecord(dir, name, "file", address, "Preview");
	if (status != B_OK)
		return status;
	if (fActive[0] == '\0')
		WriteActive(name);
	return ReloadUnlocked();
}


status_t
PrintStore::RemovePrinter(const char* name)
{
	if (!NameOk(name))
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	if (strcmp(fActive, name) == 0)
		return B_NOT_ALLOWED;
	char dir[1200];
	snprintf(dir, sizeof(dir), "%s/%s", fDir, name);
	char record[1200];
	snprintf(record, sizeof(record), "%s/_printer", dir);
	unlink(record);
	if (rmdir(dir) != 0)
		return B_BUSY;
	return ReloadUnlocked();
}


status_t
PrintStore::ListPrinters(BMessage* out)
{
	if (out == NULL)
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	for (int32 i = 0; i < fCount; i++) {
		out->AddString("name", fName[i]);
		out->AddString("transport", fTransport[i]);
		out->AddString("address", fAddress[i]);
		out->AddString("driver", fDriver[i]);
		out->AddBool("active", strcmp(fName[i], fActive) == 0);
	}
	return B_OK;
}


status_t
PrintStore::ListJobs(const char* printer, BMessage* out)
{
	if (out == NULL || !NameOk(printer))
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	char dir[1200];
	snprintf(dir, sizeof(dir), "%s/%s", fDir, printer);
	BDirectory directory;
	if (directory.SetTo(dir) != B_OK)
		return B_ENTRY_NOT_FOUND;
	int32 listed = 0;
	BEntry entry;
	while (listed < 64 && directory.GetNextEntry(&entry) == B_OK) {
		char name[B_FILE_NAME_LENGTH];
		if (entry.GetName(name) != B_OK)
			continue;
		if (name[0] == '.' || name[0] == '_' || !entry.IsFile())
			continue;
		char path[1400];
		snprintf(path, sizeof(path), "%s/%s", dir, name);
		int32 pages = -1;
		char statusText[32];
		CopyField(statusText, sizeof(statusText), "");
		BNode node(path);
		if (node.InitCheck() == B_OK) {
			node.ReadAttr(PSRV_SPOOL_ATTR_PAGECOUNT, B_INT32_TYPE, 0,
				&pages, sizeof(pages));
			node.ReadAttr(PSRV_SPOOL_ATTR_STATUS, B_STRING_TYPE, 0,
				statusText, sizeof(statusText) - 1);
			statusText[sizeof(statusText) - 1] = '\0';
		}
		char description[240];
		memset(description, 0, sizeof(description));
		off_t size = -1;
		if (node.InitCheck() == B_OK) {
			node.ReadAttr(PSRV_SPOOL_ATTR_DESCRIPTION, B_STRING_TYPE, 0,
				description, sizeof(description) - 1);
			node.GetSize(&size);
		}
		out->AddString("job", name);
		out->AddString("status", statusText);
		out->AddInt32("pages", pages);
		out->AddString("description", description);
		out->AddInt64("size", (int64)size);
		listed++;
	}
	return B_OK;
}


status_t
PrintStore::FillSettings(BMessage* out, float width, float height,
	bool landscape, int32 firstPage, int32 lastPage)
{
	if (out == NULL || width < 36.0f || height < 36.0f)
		return B_BAD_VALUE;
	if (firstPage < 1)
		firstPage = 1;
	if (lastPage < firstPage)
		lastPage = firstPage;
	char printer[64];
	status_t status = ActivePrinter(printer, sizeof(printer));
	if (status != B_OK)
		return status;
	float pageW = landscape ? height : width;
	float pageH = landscape ? width : height;
	BRect paper(0, 0, pageW, pageH);
	BRect printable(kMargin, kMargin, pageW - kMargin, pageH - kMargin);
	out->AddString(PSRV_FIELD_CURRENT_PRINTER, printer);
	out->AddString("printer_name", printer);
	out->AddRect(PSRV_FIELD_PAPER_RECT, paper);
	out->AddRect(PSRV_FIELD_PRINTABLE_RECT, printable);
	out->AddInt64(PSRV_FIELD_XRES, kResolution);
	out->AddInt64(PSRV_FIELD_YRES, kResolution);
	out->AddInt32(PSRV_FIELD_FIRST_PAGE, firstPage);
	out->AddInt32(PSRV_FIELD_LAST_PAGE, lastPage);
	out->AddString(PSRV_FIELD_ORIENTATION, landscape ? "landscape" : "portrait");
	out->AddInt32("color", 1);
	return B_OK;
}


status_t
PrintStore::DefaultSettings(BMessage* out)
{
	float width = 612.0f;
	float height = 792.0f;
	char name[64];
	PrinterRecord record;
	if (ActivePrinter(name, sizeof(name)) == B_OK
		&& GetPrinter(name, &record) == B_OK
		&& strcmp(record.transport, "cups") == 0) {
		PrinterState state = PrinterState::Read();
		const ReadyPrinter* printer = state.Find(record.address);
		if (printer != NULL && printer->media.compare(0, 6, "iso_a4") == 0) {
			width = 595.0f;
			height = 842.0f;
		}
	}
	return FillSettings(out, width, height, false, 1, 999);
}


void
PrintStore::SetStatus(const char* path, const char* status)
{
	BNode node(path);
	if (node.InitCheck() != B_OK || status == NULL)
		return;
	node.WriteAttr(PSRV_SPOOL_ATTR_STATUS, B_STRING_TYPE, 0,
		status, strlen(status) + 1);
}


void
PrintStore::GetStatus(const char* path, char* status, size_t size)
{
	memset(status, 0, size);
	BNode node(path);
	if (node.InitCheck() == B_OK) {
		node.ReadAttr(PSRV_SPOOL_ATTR_STATUS, B_STRING_TYPE, 0, status,
			size - 1);
	}
}


int32
PrintStore::FindPrinter(const char* name) const
{
	for (int32 i = 0; i < fCount; i++) {
		if (strcmp(fName[i], name) == 0)
			return i;
	}
	return -1;
}


status_t
PrintStore::GetPrinter(const char* name, PrinterRecord* record)
{
	if (!NameOk(name))
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	int32 index = FindPrinter(name);
	if (index < 0)
		return B_NAME_NOT_FOUND;
	CopyField(record->name, sizeof(record->name), fName[index]);
	CopyField(record->transport, sizeof(record->transport),
		fTransport[index]);
	CopyField(record->address, sizeof(record->address), fAddress[index]);
	return B_OK;
}


status_t
PrintStore::PrinterForJob(const char* spoolPath, PrinterRecord* record)
{
	if (spoolPath == NULL || spoolPath[0] != '/')
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	for (int32 i = 0; i < fCount; i++) {
		char dir[1200];
		snprintf(dir, sizeof(dir), "%s/%s", fDir, fName[i]);
		char base[256];
		if (!InsideDir(dir, spoolPath, base, sizeof(base)))
			continue;
		if (base[0] == '_' || base[0] == '.')
			return B_BAD_VALUE;
		// A copy: GetPrinter reads the list again.
		char name[64];
		CopyField(name, sizeof(name), fName[i]);
		return GetPrinter(name, record);
	}
	return B_BAD_VALUE;
}


status_t
PrintStore::JobPath(const char* printer, const char* job, char* path,
	size_t size)
{
	if (!NameOk(printer) || job == NULL || job[0] == '\0' || job[0] == '.'
		|| job[0] == '_' || strchr(job, '/') != NULL)
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	if (FindPrinter(printer) < 0)
		return B_NAME_NOT_FOUND;
	if ((size_t)snprintf(path, size, "%s/%s/%s", fDir, printer, job) >= size)
		return B_NAME_TOO_LONG;
	BEntry entry(path);
	if (entry.InitCheck() != B_OK || !entry.IsFile())
		return B_ENTRY_NOT_FOUND;
	return B_OK;
}


status_t
PrintStore::CopySpool(const PrinterRecord& printer, const char* spoolPath,
	const char* jobName)
{
	const char* address = printer.address;
	const char* base = strrchr(spoolPath, '/') + 1;
	status_t status = MakeDir(address);
	if (status != B_OK)
		return status;

	char dest[1400];
	snprintf(dest, sizeof(dest), "%s/%s", address, base);
	status = CopyFile(spoolPath, dest);
	if (status != B_OK)
		return status;

	int32 pages = -1;
	BNode node(spoolPath);
	if (node.InitCheck() == B_OK) {
		node.ReadAttr(PSRV_SPOOL_ATTR_PAGECOUNT, B_INT32_TYPE, 0,
			&pages, sizeof(pages));
	}
	char receipt[1400];
	snprintf(receipt, sizeof(receipt), "%s/%s.job", address, base);
	FILE* file = fopen(receipt, "w");
	if (file != NULL) {
		const char* label = jobName != NULL ? jobName : base;
		fprintf(file, "job=%s\nprinter=%s\npages=%d\nstatus=%s\nspool=%s\n",
			label, printer.name, (int)pages, PSRV_JOB_STATUS_COMPLETED, dest);
		fclose(file);
	}
	return B_OK;
}


status_t
PrintStore::MakeTestPage(const char* printer, char* path, size_t size)
{
	if (!NameOk(printer))
		return B_BAD_VALUE;
	BAutolock lock(fLock);
	status_t status = ReloadUnlocked();
	if (status != B_OK)
		return status;
	if (FindPrinter(printer) < 0)
		return B_NAME_NOT_FOUND;

	char base[64];
	bool slot = false;
	for (int n = 1; n < 1000; n++) {
		if (n == 1)
			snprintf(base, sizeof(base), "TestPage");
		else
			snprintf(base, sizeof(base), "TestPage-%d", n);
		snprintf(path, size, "%s/%s/%s", fDir, printer, base);
		if (access(path, F_OK) != 0) {
			slot = true;
			break;
		}
	}
	if (!slot)
		return B_FILE_EXISTS;

	FILE* file = fopen(path, "w");
	if (file == NULL)
		return B_IO_ERROR;
	fprintf(file, "%sPrinter: %s\n", kTestPageText, printer);
	if (fclose(file) != 0) {
		unlink(path);
		return B_IO_ERROR;
	}

	int32 pages = 1;
	const char* description = "Test page";
	BNode node(path);
	if (node.InitCheck() == B_OK) {
		node.WriteAttr(PSRV_SPOOL_ATTR_PAGECOUNT, B_INT32_TYPE, 0,
			&pages, sizeof(pages));
		node.WriteAttr(PSRV_SPOOL_ATTR_DESCRIPTION, B_STRING_TYPE, 0,
			description, strlen(description) + 1);
		node.WriteAttr(PSRV_SPOOL_ATTR_PRINTER, B_STRING_TYPE, 0,
			printer, strlen(printer) + 1);
		node.WriteAttr(PSRV_SPOOL_ATTR_STATUS, B_STRING_TYPE, 0,
			PSRV_JOB_STATUS_WAITING, strlen(PSRV_JOB_STATUS_WAITING) + 1);
	}
	return B_OK;
}


bool
PrintStore::IsTestPage(const char* spoolPath)
{
	char start[32];
	size_t length = strlen(kTestPageText);
	FILE* file = fopen(spoolPath, "r");
	if (file == NULL)
		return false;
	size_t count = fread(start, 1, length, file);
	fclose(file);
	return count == length && memcmp(start, kTestPageText, length) == 0;
}
