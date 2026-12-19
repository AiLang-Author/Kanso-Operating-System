#include "DepotWindow.h"

#include "Helper.h"
#include "Http.h"
#include "Inspect.h"
#include "Name.h"
#include "Password.h"

#include <Application.h>
#include <Button.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <ListItem.h>
#include <ListView.h>
#include <Messenger.h>
#include <Path.h>
#include <ScrollView.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>

#include <OS.h>

#include <cstddef>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>

namespace {

struct FetchJob {
	std::string dir;
	std::string version;
	std::string etag;
	BMessenger messenger;
};

struct ActionJob {
	char user[33];
	char pass[129];
	bool remove;
	std::string name;
	std::string url;
	std::string sha;
	uint64_t size;
	std::string dir;
	std::string path;
	int pkg_fd;
	BMessenger messenger;
	std::shared_ptr<std::atomic<bool> > cancel;
	uint64_t noted;

	ActionJob()
	{
		explicit_bzero(user, sizeof(user));
		explicit_bzero(pass, sizeof(pass));
		remove = false;
		size = 0;
		pkg_fd = -1;
		noted = 0;
	}

	~ActionJob()
	{
		explicit_bzero(user, sizeof(user));
		explicit_bzero(pass, sizeof(pass));
	}
};

bool
IsUpdate(const DepotPackage& pkg)
{
	return pkg.installed && CatalogNewer(pkg.installed_version.c_str(),
		pkg.version.c_str());
}

void
AddPackageRow(BColumnListView* list, const DepotPackage& pkg)
{
	BRow* row = new BRow();
	bool update = IsUpdate(pkg);
	std::string version = update ? pkg.version
		: (pkg.installed && !pkg.installed_version.empty()
			? pkg.installed_version : pkg.version);
	if (pkg.category == kCategoryCli)
		version += "  Command-line tool";
	std::string size = pkg.size_bytes == 0
		? std::string() : FormatBytes(pkg.size_bytes);
	const char* state = update ? "Update"
		: (pkg.installed ? "Installed" : "Install");
	row->SetField(new BStringField(pkg.name.c_str()), 0);
	row->SetField(new BStringField(version.c_str()), 1);
	row->SetField(new BStringField(size.c_str()), 2);
	row->SetField(new BStringField(state), 3);
	list->AddRow(row);
}

bool
MakeDepotDir(std::string* dir)
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path, true) != B_OK)
		return false;
	path.Append(kDepotName);
	if (mkdir(path.Path(), 0700) != 0 && errno != EEXIST)
		return false;
	*dir = path.Path();
	return true;
}

status_t
FetchThread(void* arg)
{
	FetchJob* job = (FetchJob*)arg;
	HttpBody body;
	std::string url = CatalogUrl(job->version);
	int rc = HttpGet(url.c_str(), job->etag.c_str(), 8u * 1024u * 1024u,
		kDepotName, &body);
	BMessage msg(kMsgCatalog);
	if (rc != 0) {
		msg.AddBool("ok", false);
		msg.AddString("error", body.error.c_str());
	} else if (body.code == 304) {
		msg.AddBool("ok", true);
		msg.AddBool("fresh", false);
	} else {
		std::string error;
		DepotCatalog parsed;
		std::string etag = body.etag.empty() ? parsed.etag : body.etag;
		if (!CatalogFromJson(body.body.data(), body.body.size(), &parsed,
				&error)) {
			msg.AddBool("ok", false);
			msg.AddString("error", error.c_str());
		} else {
			if (etag.empty())
				etag = parsed.etag;
			if (!SaveCache(job->dir, body.body, etag)) {
				msg.AddBool("ok", false);
				msg.AddString("error", "could not save the catalog");
			} else {
				msg.AddBool("ok", true);
				msg.AddBool("fresh", true);
			}
		}
	}
	job->messenger.SendMessage(&msg);
	delete job;
	return 0;
}

void
PostDone(ActionJob* job, int status, const char* line)
{
	BMessage msg(kMsgDone);
	msg.AddInt32("status", status);
	msg.AddBool("remove", job->remove);
	msg.AddString("line", line == nullptr ? "" : line);
	msg.AddString("name", job->name.c_str());
	job->messenger.SendMessage(&msg);
}

int
NoteProgress(void* user, uint64_t got, uint64_t total)
{
	ActionJob* job = (ActionJob*)user;
	if (job->cancel && job->cancel->load())
		return 1;
	if (job->noted != 0 && got < job->noted + 65536)
		return 0;
	job->noted = got;
	BMessage msg(kMsgProgress);
	msg.AddInt64("got", (int64)got);
	msg.AddInt64("total", (int64)total);
	job->messenger.SendMessage(&msg);
	return 0;
}

void
ReadNet(const char* path, int* net)
{
	*net = -1;
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0)
		return;
	uint8_t header[176];
	size_t n = 0;
	while (n < sizeof(header)) {
		ssize_t got = read(fd, header + n, sizeof(header) - n);
		if (got < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		if (got == 0)
			break;
		n += (size_t)got;
	}
	close(fd);
	*net = NetFromHeader(header, n);
}

status_t
ActionThread(void* arg)
{
	ActionJob* job = (ActionJob*)arg;
	if (job->pkg_fd >= 0) {
		HelperResult result;
		int rc = HelperInstall(job->user, job->pass, job->pkg_fd, &result);
		explicit_bzero(job->pass, sizeof(job->pass));
		close(job->pkg_fd);
		if (!job->path.empty())
			unlink(job->path.c_str());
		if (rc != 0)
			PostDone(job, -1, result.line.c_str());
		else
			PostDone(job, result.status, result.line.c_str());
		delete job;
		return 0;
	}
	if (job->remove) {
		HelperResult result;
		int rc = HelperRemove(job->user, job->pass, job->name.c_str(),
			&result);
		explicit_bzero(job->pass, sizeof(job->pass));
		if (rc != 0)
			PostDone(job, -1, result.line.c_str());
		else
			PostDone(job, result.status, result.line.c_str());
		delete job;
		return 0;
	}

	std::string pattern = job->dir + "/download-XXXXXX";
	std::vector<char> tmpl(pattern.begin(), pattern.end());
	tmpl.push_back('\0');
	int fd = mkstemp(tmpl.data());
	if (fd >= 0)
		fcntl(fd, F_SETFD, FD_CLOEXEC);
	if (fd < 0) {
		explicit_bzero(job->pass, sizeof(job->pass));
		PostDone(job, -1, "could not create a download file");
		delete job;
		return 0;
	}
	std::string path(tmpl.data());
	std::string error;
	int saved = HttpSave(job->url.c_str(), fd, job->size, kDepotName,
		NoteProgress, job, &error);
	if (saved != 0 || (job->cancel && job->cancel->load())) {
		close(fd);
		unlink(path.c_str());
		explicit_bzero(job->pass, sizeof(job->pass));
		if (job->cancel && job->cancel->load())
			PostDone(job, -1, "");
		else
			PostDone(job, -1, error.c_str());
		delete job;
		return 0;
	}
	if (Sha256Matches(path.c_str(), job->sha.c_str()) != 0) {
		close(fd);
		unlink(path.c_str());
		explicit_bzero(job->pass, sizeof(job->pass));
		PostDone(job, 4, "");
		delete job;
		return 0;
	}
	int net = -1;
	ReadNet(path.c_str(), &net);
	int signed_ok = SignedByKanso(path.c_str());
	if (signed_ok != 1) {
		close(fd);
		unlink(path.c_str());
		explicit_bzero(job->pass, sizeof(job->pass));
		if (signed_ok < 0)
			PostDone(job, -1,
				"The Kanso signing key is not on this system");
		else
			PostDone(job, 11, "");
		delete job;
		return 0;
	}
	BMessage facts(kMsgFacts);
	facts.AddString("name", job->name.c_str());
	facts.AddInt32("net", net);
	facts.AddInt32("signed", signed_ok);
	job->messenger.SendMessage(&facts);
	// The password is asked only after the file checks out, then wiped
	// as soon as the helper has read this fd.
	BMessage need(kMsgNeedPass);
	need.AddInt32("fd", fd);
	need.AddString("path", path.c_str());
	need.AddString("name", job->name.c_str());
	explicit_bzero(job->pass, sizeof(job->pass));
	if (job->messenger.SendMessage(&need) != B_OK) {
		close(fd);
		unlink(path.c_str());
	}
	delete job;
	return 0;
}

}  // namespace

DepotWindow::DepotWindow()
	:
	BWindow(BRect(80, 60, 1080, 720), kDepotName, B_TITLED_WINDOW,
		B_AUTO_UPDATE_SIZE_LIMITS),
	fCategories(nullptr),
	fSearch(nullptr),
	fPackages(nullptr),
	fName(nullptr),
	fVersion(nullptr),
	fSummary(nullptr),
	fDescription(nullptr),
	fSize(nullptr),
	fNetwork(nullptr),
	fSigned(nullptr),
	fStatus(nullptr),
	fUpdated(nullptr),
	fAction(nullptr),
	fFactNet(-1),
	fFactSigned(0),
	fBusy(false),
	fFilling(false),
	fReady(false),
	fHaveOpened(false),
	fPkgFd(-1)
{
	fCategories = new BListView("categories");
	fCategories->SetSelectionMessage(new BMessage(kMsgCategory));
	BScrollView* categories = new BScrollView("category-scroll", fCategories,
		0, false, true);
	categories->SetExplicitMinSize(BSize(150, 200));

	fSearch = new BTextControl("search", "Search:", "",
		new BMessage(kMsgSearch));
	fSearch->SetModificationMessage(new BMessage(kMsgSearch));

	fPackages = new BColumnListView("packages", 0, B_FANCY_BORDER, false);
	fPackages->SetSelectionMode(B_SINGLE_SELECTION_LIST);
	fPackages->SetSelectionMessage(new BMessage(kMsgSelect));
	fPackages->SetSortingEnabled(false);
	fPackages->SetExplicitMinSize(BSize(360, 200));
	float pad = be_plain_font->StringWidth("Version") + 24;
	fPackages->AddColumn(new BStringColumn("Name", pad * 2, pad, pad * 4,
		B_TRUNCATE_END), 0);
	fPackages->AddColumn(new BStringColumn("Version", pad, pad * 0.6f,
		pad * 2, B_TRUNCATE_END), 1);
	fPackages->AddColumn(new BStringColumn("Size", pad, pad * 0.6f, pad * 2,
		B_TRUNCATE_END), 2);
	fPackages->AddColumn(new BStringColumn("State", pad, pad * 0.6f, pad * 2,
		B_TRUNCATE_END), 3);

	fName = new BStringView("pkg-name", "");
	fVersion = new BStringView("pkg-version", "");
	fSummary = new BTextView("summary");
	fDescription = new BTextView("description");
	fSummary->MakeEditable(false);
	fDescription->MakeEditable(false);
	fSummary->SetWordWrap(true);
	fDescription->SetWordWrap(true);
	BScrollView* summary = new BScrollView("summary-scroll", fSummary,
		0, false, true);
	BScrollView* description = new BScrollView("description-scroll",
		fDescription, 0, false, true);
	summary->SetExplicitMinSize(BSize(220, 48));
	description->SetExplicitMinSize(BSize(220, 72));
	fSize = new BStringView("pkg-size", "");
	fNetwork = new BStringView("pkg-net", "");
	fSigned = new BStringView("pkg-signed", "");
	fStatus = new BStringView("status", "");
	fUpdated = new BStringView("updated", "");
	// Launch is not implemented. The button is Install, Update or Remove.
	fAction = new BButton("action", "Install", new BMessage(kMsgAction));
	fAction->SetEnabled(false);

	BLayoutBuilder::Group<>(this, B_VERTICAL)
		.SetInsets(B_USE_WINDOW_INSETS)
		.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
			.Add(categories, 0)
			.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING)
				.Add(fSearch)
				.Add(fPackages)
			.End()
			.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING)
				.Add(fName)
				.Add(fVersion)
				.Add(summary)
				.Add(description)
				.Add(fSize)
				.Add(fNetwork)
				.Add(fSigned)
				.Add(fStatus)
				.Add(fUpdated)
				.AddGlue()
				.Add(fAction)
			.End()
		.End();

	PostMessage(kMsgReady);
}

bool
DepotWindow::QuitRequested()
{
	if (fCancel)
		fCancel->store(true);
	CloseDownload();
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}

void
DepotWindow::SetStatus(const char* text)
{
	fStatus->SetText(text == nullptr ? "" : text);
}

bool
DepotWindow::LoadCached()
{
	std::string body;
	std::string etag;
	if (!LoadCache(fDir, &body, &etag))
		return true;
	std::string error;
	if (!CatalogFromJson(body.data(), body.size(), &fCatalog, &error)) {
		fCatalog.packages.clear();
		SetStatus(error.c_str());
		return false;
	}
	fEtag = etag.empty() ? fCatalog.etag : etag;
	std::string stamp;
	if (CacheStamp(fDir, &stamp))
		fUpdated->SetText(stamp.c_str());
	return true;
}

void
DepotWindow::RefreshInstalled()
{
	HelperResult result;
	if (HelperList(&result) != 0 || result.status != 0)
		return;
	fInstalled.swap(result.installed);
	ApplyInstalled(&fCatalog, fInstalled);
	if (!fHaveOpened)
		return;
	fOpened.installed = false;
	fOpened.installed_version.clear();
	for (size_t i = 0; i < fInstalled.size(); i++) {
		if (fInstalled[i].name != fOpened.name)
			continue;
		fOpened.installed = true;
		fOpened.installed_version = fInstalled[i].version;
		break;
	}
}

void
DepotWindow::Remember(const std::string& name, bool on,
	const std::string& version)
{
	for (size_t i = 0; i < fCatalog.packages.size(); i++) {
		if (fCatalog.packages[i].name != name)
			continue;
		fCatalog.packages[i].installed = on;
		fCatalog.packages[i].installed_version = on ? version : std::string();
		break;
	}
	if (fHaveOpened && fOpened.name == name) {
		fOpened.installed = on;
		fOpened.installed_version = on ? version : std::string();
	}
	for (size_t i = 0; i < fInstalled.size(); i++) {
		if (fInstalled[i].name != name)
			continue;
		if (!on)
			fInstalled.erase(fInstalled.begin() + (std::ptrdiff_t)i);
		else
			fInstalled[i].version = version;
		return;
	}
	if (on) {
		InstalledPackage row;
		row.name = name;
		row.version = version;
		fInstalled.push_back(row);
	}
}

const DepotPackage*
DepotWindow::FindPackage(const std::string& name) const
{
	if (fHaveOpened && fOpened.name == name)
		return &fOpened;
	for (size_t i = 0; i < fCatalog.packages.size(); i++) {
		if (fCatalog.packages[i].name == name)
			return &fCatalog.packages[i];
	}
	return nullptr;
}

bool
DepotWindow::FindExtra(const std::string& name, InstalledPackage* out) const
{
	if (FindPackage(name) != nullptr)
		return false;
	for (size_t i = 0; i < fInstalled.size(); i++) {
		if (fInstalled[i].name == name) {
			if (out != nullptr)
				*out = fInstalled[i];
			return true;
		}
	}
	return false;
}

std::string
DepotWindow::SelectedName() const
{
	BRow* row = fPackages->CurrentSelection();
	if (row == nullptr)
		return std::string();
	BStringField* field = (BStringField*)row->GetField(0);
	if (field == nullptr || field->String() == nullptr)
		return std::string();
	return std::string(field->String());
}

void
DepotWindow::FillCategories()
{
	fFilling = true;
	while (fCategories->CountItems() > 0)
		delete fCategories->RemoveItem((int32)0);
	fCategories->AddItem(new BStringItem(kCategoryInstalled));
	fCategories->AddItem(new BStringItem(kCategoryUpdates));
	std::vector<std::string> names;
	for (size_t i = 0; i < fCatalog.packages.size(); i++) {
		const std::string& category = fCatalog.packages[i].category;
		if (category.empty())
			continue;
		if (std::find(names.begin(), names.end(), category) == names.end())
			names.push_back(category);
	}
	for (size_t i = 0; i < fInstalled.size(); i++) {
		if (fInstalled[i].category != "cli")
			continue;
		if (std::find(names.begin(), names.end(), kCategoryCli) == names.end())
			names.push_back(kCategoryCli);
	}
	std::sort(names.begin(), names.end());
	for (size_t i = 0; i < names.size(); i++)
		fCategories->AddItem(new BStringItem(names[i].c_str()));

	int32 select = 0;
	if (!fCategory.empty()) {
		for (int32 i = 0; i < fCategories->CountItems(); i++) {
			BStringItem* item = (BStringItem*)fCategories->ItemAt(i);
			if (item != nullptr && fCategory == item->Text()) {
				select = i;
				break;
			}
		}
	} else if (fCategories->CountItems() > 2)
		select = 2;
	fCategories->Select(select);
	BStringItem* item = (BStringItem*)fCategories->ItemAt(select);
	if (item != nullptr && item->Text() != nullptr)
		fCategory = item->Text();
	fFilling = false;
}

void
DepotWindow::Refill()
{
	fFilling = true;
	std::string keep = fSelected.empty() ? SelectedName() : fSelected;
	fPackages->Clear();
	std::string query = fSearch->Text() == nullptr ? "" : fSearch->Text();
	for (size_t i = 0; i < fCatalog.packages.size(); i++) {
		const DepotPackage& pkg = fCatalog.packages[i];
		if (fHaveOpened && pkg.name == fOpened.name)
			continue;
		if (!PackageShown(pkg, fCategory, query))
			continue;
		AddPackageRow(fPackages, pkg);
	}
	if (fHaveOpened && QueryMatches(fOpened.name, fOpened.summary, query))
		AddPackageRow(fPackages, fOpened);
	if (fCategory == kCategoryInstalled || fCategory == kCategoryCli) {
		for (size_t i = 0; i < fInstalled.size(); i++) {
			if (FindPackage(fInstalled[i].name) != nullptr)
				continue;
			if (fCategory == kCategoryCli && fInstalled[i].category != "cli")
				continue;
			if (!QueryMatches(fInstalled[i].name, "", query))
				continue;
			std::string version = fInstalled[i].version;
			if (fInstalled[i].category == "cli")
				version += "  Command-line tool";
			BRow* row = new BRow();
			row->SetField(new BStringField(fInstalled[i].name.c_str()), 0);
			row->SetField(new BStringField(version.c_str()), 1);
			row->SetField(new BStringField(""), 2);
			row->SetField(new BStringField("Installed"), 3);
			fPackages->AddRow(row);
		}
	}
	if (!keep.empty()) {
		for (int32 i = 0; i < fPackages->CountRows(); i++) {
			BRow* row = fPackages->RowAt(i);
			BStringField* field = (BStringField*)row->GetField(0);
			if (field != nullptr && field->String() != nullptr
				&& keep == field->String()) {
				fPackages->AddToSelection(row);
				fSelected = keep;
				break;
			}
		}
	}
	fFilling = false;
	ShowSelected();
}

void
DepotWindow::ShowSelected()
{
	fSelected = SelectedName();
	const DepotPackage* pkg = FindPackage(fSelected);
	InstalledPackage extra;
	bool extra_on = pkg == nullptr && FindExtra(fSelected, &extra);
	if (pkg == nullptr && !extra_on) {
		fName->SetText("");
		fVersion->SetText("");
		fSummary->SetText("");
		fDescription->SetText("");
		fSize->SetText("");
		fNetwork->SetText("");
		fSigned->SetText("");
		fAction->SetLabel("Install");
		fAction->SetEnabled(false);
		return;
	}
	bool installed = extra_on || (pkg != nullptr && pkg->installed);
	bool update = pkg != nullptr && IsUpdate(*pkg);
	const char* version = extra_on ? extra.version.c_str()
		: (update ? pkg->version.c_str()
			: (installed && !pkg->installed_version.empty()
				? pkg->installed_version.c_str() : pkg->version.c_str()));
	bool cli = (pkg != nullptr && pkg->category == kCategoryCli)
		|| (extra_on && extra.category == "cli");
	if (!cli) {
		for (size_t i = 0; i < fInstalled.size(); i++) {
			if (fInstalled[i].name == fSelected
				&& fInstalled[i].category == "cli")
				cli = true;
		}
	}
	std::string version_label = version == nullptr ? std::string() : version;
	if (cli)
		version_label += "  Command-line tool";
	fName->SetText(fSelected.c_str());
	fVersion->SetText(version_label.c_str());
	fSummary->SetText(pkg != nullptr ? pkg->summary.c_str() : "");
	fDescription->SetText(pkg != nullptr ? pkg->description.c_str() : "");
	if (pkg != nullptr && pkg->size_bytes != 0)
		fSize->SetText(FormatBytes(pkg->size_bytes).c_str());
	else
		fSize->SetText("");
	if (fFactName == fSelected && fFactNet == 0)
		fNetwork->SetText("Uses the network");
	else if (fFactName == fSelected && fFactNet == 1)
		fNetwork->SetText("Does not use the network");
	else
		fNetwork->SetText("");
	if (fFactName == fSelected && fFactSigned == 1)
		fSigned->SetText("Signed by Kanso");
	else if (fFactName == fSelected && fFactSigned == 0)
		fSigned->SetText("Not signed by the Kanso key");
	else if (fFactName == fSelected && fFactSigned < 0)
		fSigned->SetText("The Kanso signing key is not on this system");
	else if (installed)
		fSigned->SetText("Open is not available yet.");
	else
		fSigned->SetText("");
	if (update)
		fAction->SetLabel("Update");
	else
		fAction->SetLabel(installed ? "Remove" : "Install");
	fAction->SetEnabled(!fBusy);
}

void
DepotWindow::StartFetch()
{
	if (!ReadOsVersion(&fVersionId) || fVersionId.empty()) {
		SetStatus("VERSION_ID is not set in /etc/os-release");
		return;
	}
	FetchJob* job = new FetchJob();
	job->dir = fDir;
	job->version = fVersionId;
	job->etag = fEtag;
	job->messenger = BMessenger(this);
	thread_id tid = spawn_thread(FetchThread, "depot catalog",
		B_NORMAL_PRIORITY, job);
	if (tid < B_OK || resume_thread(tid) != B_OK) {
		if (tid >= B_OK)
			kill_thread(tid);
		delete job;
		SetStatus("could not fetch the catalog");
	}
}

void
DepotWindow::CloseDownload()
{
	if (fPkgFd >= 0)
		close(fPkgFd);
	fPkgFd = -1;
	if (!fPkgPath.empty())
		unlink(fPkgPath.c_str());
	fPkgPath.clear();
}

void
DepotWindow::StartHelper(bool remove)
{
	char user[33];
	char pass[129];
	explicit_bzero(user, sizeof(user));
	explicit_bzero(pass, sizeof(pass));
	PasswordWindow* dialog = new PasswordWindow(this);
	status_t got = dialog->Go(user, sizeof(user), pass, sizeof(pass));
	bool accepted = got == B_OK
		&& HelperAccepts(user, pass, remove ? fSelected.c_str() : nullptr);
	if (!accepted) {
		explicit_bzero(user, sizeof(user));
		explicit_bzero(pass, sizeof(pass));
		if (!remove)
			CloseDownload();
		fBusy = false;
		ShowSelected();
		if (got == B_OK)
			SetStatus("The name or password is not valid");
		return;
	}
	ActionJob* job = new ActionJob();
	memcpy(job->user, user, sizeof(job->user));
	memcpy(job->pass, pass, sizeof(job->pass));
	explicit_bzero(user, sizeof(user));
	explicit_bzero(pass, sizeof(pass));
	job->remove = remove;
	job->name = fSelected;
	job->messenger = BMessenger(this);
	if (!remove) {
		job->pkg_fd = fPkgFd;
		job->path = fPkgPath;
		fPkgFd = -1;
		fPkgPath.clear();
	}
	fBusy = true;
	fAction->SetEnabled(false);
	SetStatus(remove ? "Removing..." : "Installing...");
	thread_id tid = spawn_thread(ActionThread, "depot helper",
		B_NORMAL_PRIORITY, job);
	if (tid < B_OK || resume_thread(tid) != B_OK) {
		if (tid >= B_OK)
			kill_thread(tid);
		if (job->pkg_fd >= 0) {
			close(job->pkg_fd);
			if (!job->path.empty())
				unlink(job->path.c_str());
		}
		delete job;
		fBusy = false;
		ShowSelected();
		SetStatus("could not start the install");
	}
}

void
DepotWindow::StartAction()
{
	if (fBusy)
		return;
	const DepotPackage* pkg = FindPackage(fSelected);
	InstalledPackage extra;
	bool extra_on = pkg == nullptr && FindExtra(fSelected, &extra);
	if (pkg == nullptr && !extra_on)
		return;
	bool update = pkg != nullptr && IsUpdate(*pkg);
	bool remove = !update && (extra_on || (pkg != nullptr && pkg->installed));
	if (remove) {
		fBusy = true;
		fAction->SetEnabled(false);
		StartHelper(true);
		return;
	}
	// A .kpac opened from the file is installed as that file. The helper
	// still checks the signature. The user's file is not deleted.
	if (fHaveOpened && fSelected == fOpened.name && !fOpenedPath.empty()) {
		int fd = open(fOpenedPath.c_str(), O_RDONLY | O_CLOEXEC);
		if (fd < 0) {
			SetStatus("Not a file");
			return;
		}
		fPkgFd = fd;
		fPkgPath.clear();
		fBusy = true;
		fAction->SetEnabled(false);
		StartHelper(false);
		return;
	}
	std::string url = PackageUrl(pkg->download_url);
	if (url.empty() || !UrlIsDepot(url.c_str())) {
		SetStatus("The download URL is not on kansoos.com");
		return;
	}
	if (pkg->size_bytes == 0 || pkg->size_bytes > kDepotMaxPackage) {
		SetStatus("The catalog did not name a size the helper can read");
		return;
	}
	ActionJob* job = new ActionJob();
	job->remove = false;
	job->name = fSelected;
	job->url = url;
	job->sha = pkg->sha256;
	job->size = pkg->size_bytes;
	job->dir = fDir;
	job->messenger = BMessenger(this);
	fCancel = std::shared_ptr<std::atomic<bool> >(new std::atomic<bool>(false));
	job->cancel = fCancel;
	fBusy = true;
	fAction->SetEnabled(false);
	thread_id tid = spawn_thread(ActionThread, "depot download",
		B_NORMAL_PRIORITY, job);
	if (tid < B_OK || resume_thread(tid) != B_OK) {
		if (tid >= B_OK)
			kill_thread(tid);
		delete job;
		fBusy = false;
		fAction->SetEnabled(true);
		SetStatus("could not start the download");
	}
}

void
DepotWindow::Ready()
{
	if (!MakeDepotDir(&fDir)) {
		SetStatus("could not open the settings directory");
		fReady = true;
		if (!fPendingOpen.empty()) {
			std::string path = fPendingOpen;
			fPendingOpen.clear();
			OpenPackage(path);
		}
		return;
	}
	if (!ReadOsVersion(&fVersionId))
		fVersionId.clear();
	LoadCached();
	RefreshInstalled();
	FillCategories();
	Refill();
	StartFetch();
	fReady = true;
	if (!fPendingOpen.empty()) {
		std::string path = fPendingOpen;
		fPendingOpen.clear();
		OpenPackage(path);
	}
}

void
DepotWindow::OpenPackage(const std::string& path)
{
	DepotPackage pkg;
	int net = -1;
	int signed_ok = 0;
	if (ReadPackageFile(path.c_str(), &pkg, &net, &signed_ok) != 0) {
		SetStatus("Not a Kanso package");
		return;
	}
	for (size_t i = 0; i < fCatalog.packages.size(); i++) {
		if (fCatalog.packages[i].name != pkg.name)
			continue;
		if (pkg.description.empty())
			pkg.description = fCatalog.packages[i].description;
		if (pkg.summary.empty())
			pkg.summary = fCatalog.packages[i].summary;
		if (pkg.category.empty())
			pkg.category = fCatalog.packages[i].category;
		break;
	}
	for (size_t i = 0; i < fInstalled.size(); i++) {
		if (fInstalled[i].name != pkg.name)
			continue;
		pkg.installed = true;
		pkg.installed_version = fInstalled[i].version;
		break;
	}
	fOpened = pkg;
	fHaveOpened = true;
	fOpenedPath = path;
	fSelected = pkg.name;
	fFactName = pkg.name;
	fFactNet = net;
	fFactSigned = signed_ok;
	Refill();
}

void
DepotWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
	case kMsgReady:
		Ready();
		return;
	case kMsgCategory:
	{
		if (fFilling)
			return;
		int32 index = fCategories->CurrentSelection();
		BStringItem* item = (BStringItem*)fCategories->ItemAt(index);
		if (item != nullptr && item->Text() != nullptr)
			fCategory = item->Text();
		Refill();
		return;
	}
	case kMsgSearch:
		if (!fFilling)
			Refill();
		return;
	case kMsgSelect:
		if (!fFilling)
			ShowSelected();
		return;
	case kMsgAction:
		StartAction();
		return;
	case kMsgOpen:
	{
		const char* path = nullptr;
		if (message->FindString("path", &path) != B_OK || path == nullptr)
			return;
		if (!fReady) {
			fPendingOpen = path;
			return;
		}
		OpenPackage(path);
		return;
	}
	case kMsgCatalog:
	{
		bool ok = false;
		bool fresh = false;
		message->FindBool("ok", &ok);
		message->FindBool("fresh", &fresh);
		if (!ok) {
			const char* error = nullptr;
			if (message->FindString("error", &error) != B_OK || error == nullptr)
				error = "the catalog is not available";
			if (fCatalog.packages.empty())
				SetStatus(error);
			else
				SetStatus("Offline");
			return;
		}
		if (fresh && !LoadCached())
			return;
		RefreshInstalled();
		FillCategories();
		Refill();
		if (fCatalog.packages.empty())
			SetStatus("No packages yet");
		else if (fStatus->Text() != nullptr
			&& strcmp(fStatus->Text(), "Offline") == 0)
			SetStatus("");
		return;
	}
	case kMsgProgress:
	{
		const char* text = nullptr;
		if (message->FindString("text", &text) == B_OK && text != nullptr) {
			SetStatus(text);
			return;
		}
		int64 got = 0;
		int64 total = 0;
		message->FindInt64("got", &got);
		message->FindInt64("total", &total);
		if (got < 0)
			got = 0;
		if (total < 0)
			total = 0;
		std::string line = FormatBytes((uint64_t)got) + " / "
			+ FormatBytes((uint64_t)total);
		SetStatus(line.c_str());
		return;
	}
	case kMsgNeedPass:
	{
		int32 fd = -1;
		const char* path = nullptr;
		const char* name = nullptr;
		message->FindInt32("fd", &fd);
		message->FindString("path", &path);
		message->FindString("name", &name);
		if (name != nullptr)
			fSelected = name;
		CloseDownload();
		fPkgFd = fd;
		fPkgPath = path == nullptr ? "" : path;
		if (fPkgFd < 0) {
			fBusy = false;
			ShowSelected();
			SetStatus("could not keep the download");
			return;
		}
		// The last progress line is a partial byte count. The file has
		// already checked out, so that count is not a warning.
		SetStatus("");
		StartHelper(false);
		return;
	}
	case kMsgFacts:
	{
		const char* name = nullptr;
		int32 net = -1;
		int32 signed_ok = 0;
		message->FindString("name", &name);
		message->FindInt32("net", &net);
		message->FindInt32("signed", &signed_ok);
		if (name != nullptr)
			fFactName = name;
		fFactNet = net;
		fFactSigned = signed_ok;
		ShowSelected();
		return;
	}
	case kMsgDone:
	{
		int32 status = -1;
		bool remove = false;
		const char* line = nullptr;
		const char* name = nullptr;
		message->FindInt32("status", &status);
		message->FindBool("remove", &remove);
		message->FindString("line", &line);
		message->FindString("name", &name);
		fBusy = false;
		std::string sentence;
		if (status < 0)
			sentence = line != nullptr ? line : "the install helper is not running";
		else
			StatusSentence(status, line, remove, &sentence);
		SetStatus(sentence.c_str());
		if (status == 0 && !remove && name != nullptr && fFactName == name)
			fFactSigned = 1;
		if (status == 0 && name != nullptr) {
			const DepotPackage* pkg = FindPackage(name);
			std::string version = pkg != nullptr ? pkg->version : std::string();
			Remember(name, !remove, version);
		}
		RefreshInstalled();
		Refill();
		return;
	}
	default:
		BWindow::MessageReceived(message);
	}
}
