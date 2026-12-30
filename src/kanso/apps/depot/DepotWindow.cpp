#include "DepotWindow.h"

#include "Helper.h"
#include "Http.h"
#include "Inspect.h"
#include "Name.h"
#include "Password.h"
#include "kpac_install.h"

#include <Application.h>
#include <Bitmap.h>
#include <Button.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <Node.h>
#include <NodeInfo.h>
#include <ListItem.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MessageFilter.h>
#include <Messenger.h>
#include <Path.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextControl.h>
#include <TextView.h>
#include <View.h>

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

void
CloseFiles(std::vector<int>* fds, std::vector<std::string>* paths)
{
	for (size_t i = 0; i < fds->size(); i++)
		close((*fds)[i]);
	for (size_t i = 0; i < paths->size(); i++)
		unlink((*paths)[i].c_str());
	fds->clear();
	paths->clear();
}

struct ActionJob {
	char user[33];
	char pass[129];
	bool remove;
	bool update;
	// The fds hold one file the user opened.
	bool own_file;
	std::string name;
	// What to download. The package itself and all it needs.
	std::vector<DepotPackage> files;
	std::string dir;
	std::vector<int> fds;
	std::vector<std::string> paths;
	BMessenger messenger;
	std::shared_ptr<std::atomic<bool> > cancel;
	uint64_t noted;
	uint64_t before;
	uint64_t total;

	ActionJob()
	{
		explicit_bzero(user, sizeof(user));
		explicit_bzero(pass, sizeof(pass));
		remove = false;
		update = false;
		own_file = false;
		noted = 0;
		before = 0;
		total = 0;
	}

	~ActionJob()
	{
		explicit_bzero(user, sizeof(user));
		explicit_bzero(pass, sizeof(pass));
		CloseFiles(&fds, &paths);
	}
};

// The name column shows the display name. The field also keeps the package id.
class NameField : public BStringField {
public:
	NameField(const char* label, const char* package)
		:
		BStringField(label),
		fPackage(package == nullptr ? "" : package)
	{
	}

	const char* Package() const
	{
		return fPackage.c_str();
	}

private:
	std::string fPackage;
};

bool
IsUpdate(const DepotPackage& pkg)
{
	return pkg.installed && CatalogNewer(pkg.installed_version.c_str(),
		pkg.version.c_str());
}

class IconView : public BView {
public:
	IconView()
		:
		BView("package-icon", B_WILL_DRAW),
		fBitmap(nullptr)
	{
		SetExplicitMinSize(BSize(32, 32));
		SetExplicitMaxSize(BSize(32, 32));
	}

	void SetBitmap(BBitmap* bitmap)
	{
		fBitmap = bitmap;
		Invalidate();
	}

	void Draw(BRect updateRect)
	{
		SetLowColor(ViewColor());
		FillRect(updateRect, B_SOLID_LOW);
		if (fBitmap == nullptr)
			return;
		BRect bounds = fBitmap->Bounds();
		int width = bounds.IntegerWidth() + 1;
		int height = bounds.IntegerHeight() + 1;
		BRect frame = Bounds();
		int x = ((frame.IntegerWidth() + 1) - width) / 2;
		int y = ((frame.IntegerHeight() + 1) - height) / 2;
		DrawBitmap(fBitmap, BPoint(x, y));
	}

private:
	BBitmap* fBitmap;
};

class CategoryItem : public BStringItem {
public:
	CategoryItem(const char* key, const char* label)
		:
		BStringItem(label),
		fKey(key == nullptr ? "" : key)
	{
	}

	const char* Key() const
	{
		return fKey.c_str();
	}

private:
	std::string fKey;
};

BBitmap*
MakeGenericIcon()
{
	BBitmap* bitmap = new BBitmap(BRect(0, 0, 15, 15), B_RGBA32);
	if (bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return nullptr;
	}
	uint8_t* bits = (uint8_t*)bitmap->Bits();
	int32 stride = bitmap->BytesPerRow();
	for (int y = 0; y < 16; y++) {
		uint8_t* row = bits + y * stride;
		for (int x = 0; x < 16; x++) {
			bool edge = x == 0 || y == 0 || x == 15 || y == 15;
			uint8_t* pixel = row + x * 4;
			if (edge) {
				pixel[0] = 70;
				pixel[1] = 90;
				pixel[2] = 120;
			} else {
				pixel[0] = 170;
				pixel[1] = 190;
				pixel[2] = 210;
			}
			pixel[3] = 255;
		}
	}
	return bitmap;
}

std::string
FoldName(const std::string& text)
{
	std::string out = text;
	for (size_t i = 0; i < out.size(); i++) {
		if (out[i] >= 'A' && out[i] <= 'Z')
			out[i] = out[i] - 'A' + 'a';
	}
	return out;
}

void
RememberProgram(std::map<std::string, std::string>* paths,
	const std::string& key, const std::string& path)
{
	if (key.empty() || path.empty())
		return;
	if (paths->find(key) == paths->end())
		(*paths)[key] = path;
}

std::string
ProgramPath(const std::map<std::string, std::string>& paths,
	const std::string& package)
{
	std::string key = FoldName(package);
	std::map<std::string, std::string>::const_iterator found = paths.find(key);
	if (found != paths.end())
		return found->second;
	// Package kanso2048 is the program /usr/bin/2048.
	if (key.size() > 5 && key.compare(0, 5, "kanso") == 0) {
		std::string rest = key.substr(5);
		if (!rest.empty() && rest[0] == '-')
			rest.erase(0, 1);
		found = paths.find(rest);
		if (found != paths.end())
			return found->second;
	}
	return std::string();
}

BBitmap*
LoadProgramIcon(const std::string& path, int size)
{
	if (path.empty() || size < 1)
		return nullptr;
	BBitmap* bitmap = new BBitmap(BRect(0, 0, size - 1, size - 1), B_RGBA32);
	if (bitmap->InitCheck() != B_OK) {
		delete bitmap;
		return nullptr;
	}
	BNode node(path.c_str());
	BNodeInfo info(&node);
	icon_size which = size >= 32 ? B_LARGE_ICON : B_MINI_ICON;
	if (info.InitCheck() != B_OK || info.GetIcon(bitmap, which) != B_OK) {
		delete bitmap;
		return nullptr;
	}
	return bitmap;
}

void
SetLine(BStringView* view, const std::string& text)
{
	view->SetText(text.c_str());
	if (text.empty()) {
		if (!view->IsHidden())
			view->Hide();
	} else if (view->IsHidden()) {
		view->Show();
	}
}

std::string
ShownVersion(const DepotPackage& pkg)
{
	if (IsUpdate(pkg))
		return pkg.version;
	if (pkg.installed && !pkg.installed_version.empty())
		return pkg.installed_version;
	return pkg.version;
}

void
AddPackageRow(BColumnListView* list, const DepotPackage& pkg, BBitmap* icon)
{
	BRow* row = new BRow();
	std::string name = PackageDisplayName(pkg);
	std::string version = ShownVersion(pkg);
	std::string size = pkg.size_bytes == 0
		? std::string() : FormatBytes(pkg.size_bytes);
	row->SetField(new BBitmapField(icon), 0);
	row->SetField(new NameField(name.c_str(), pkg.name.c_str()), 1);
	row->SetField(new BStringField(pkg.summary.c_str()), 2);
	row->SetField(new BStringField(pkg.category.c_str()), 3);
	row->SetField(new BStringField(version.c_str()), 4);
	row->SetField(new BStringField(size.c_str()), 5);
	row->SetField(new BStringField(PackageState(pkg)), 6);
	list->AddRow(row);
}

void
AddExtraRow(BColumnListView* list, const InstalledPackage& row, BBitmap* icon)
{
	BRow* item = new BRow();
	const char* category = row.category == "cli" ? "Command-line Tools" : "";
	item->SetField(new BBitmapField(icon), 0);
	item->SetField(new NameField(row.name.c_str(), row.name.c_str()), 1);
	item->SetField(new BStringField(""), 2);
	item->SetField(new BStringField(category), 3);
	item->SetField(new BStringField(row.version.c_str()), 4);
	item->SetField(new BStringField(""), 5);
	item->SetField(new BStringField("Installed"), 6);
	list->AddRow(item);
}

bool
TierFocused(BWindow* window)
{
	if (window == nullptr)
		return false;
	for (BView* view = window->CurrentFocus(); view != nullptr;
			view = view->Parent()) {
		if (view->Name() != nullptr && strcmp(view->Name(), "tier") == 0)
			return true;
	}
	return false;
}

class TierKeyFilter : public BMessageFilter {
public:
	TierKeyFilter(BWindow* window)
		:
		BMessageFilter(B_KEY_DOWN),
		fWindow(window)
	{
	}

	filter_result Filter(BMessage* message, BHandler** target)
	{
		(void)target;
		// "key" is the hardware code. Arrow characters arrive in "raw_char",
		// which is what BMenuField::KeyDown compares with B_RIGHT_ARROW.
		int32 key = 0;
		if (message->FindInt32("raw_char", &key) != B_OK)
			return B_DISPATCH_MESSAGE;
		int32 step = 0;
		if (key == B_RIGHT_ARROW)
			step = 1;
		else if (key == B_LEFT_ARROW)
			step = -1;
		else
			return B_DISPATCH_MESSAGE;
		if (!TierFocused(fWindow))
			return B_DISPATCH_MESSAGE;
		BMessage cycle(kMsgCycle);
		cycle.AddInt32("step", step);
		fWindow->PostMessage(&cycle);
		return B_SKIP_MESSAGE;
	}

private:
	BWindow* fWindow;
};

std::string
RowPackageName(BRow* row)
{
	if (row == nullptr)
		return std::string();
	NameField* field = dynamic_cast<NameField*>(row->GetField(1));
	if (field == nullptr || field->Package() == nullptr)
		return std::string();
	return std::string(field->Package());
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
NoteProgress(void* user, uint64_t got, uint64_t)
{
	ActionJob* job = (ActionJob*)user;
	if (job->cancel && job->cancel->load())
		return 1;
	got += job->before;
	if (job->noted != 0 && got < job->noted + 65536)
		return 0;
	job->noted = got;
	BMessage msg(kMsgProgress);
	msg.AddInt64("got", (int64)got);
	msg.AddInt64("total", (int64)job->total);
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

// Download one file and check it. False fills *status and *error. The fd
// and path are in the job either way.
bool
FetchFile(ActionJob* job, const DepotPackage& pkg, int* status,
	std::string* error)
{
	*status = -1;
	std::string pattern = job->dir + "/download-XXXXXX";
	std::vector<char> tmpl(pattern.begin(), pattern.end());
	tmpl.push_back('\0');
	int fd = mkstemp(tmpl.data());
	if (fd < 0) {
		*error = "could not create a download file";
		return false;
	}
	fcntl(fd, F_SETFD, FD_CLOEXEC);
	std::string path(tmpl.data());
	job->fds.push_back(fd);
	job->paths.push_back(path);
	std::string url = PackageUrl(pkg.download_url);
	int saved = HttpSave(url.c_str(), fd, pkg.size_bytes, kDepotName,
		NoteProgress, job, error);
	if (job->cancel && job->cancel->load()) {
		error->clear();
		return false;
	}
	if (saved != 0)
		return false;
	job->before += pkg.size_bytes;
	if (Sha256Matches(path.c_str(), pkg.sha256.c_str()) != 0) {
		*status = 4;
		return false;
	}
	int cpu = PackageCpuOk(path.c_str());
	if (cpu != 1) {
		*error = cpu == 0 ? "this CPU cannot run " + pkg.name
			: std::string("Not a Kanso package");
		return false;
	}
	int signed_ok = SignedByKanso(path.c_str());
	if (signed_ok != 1) {
		if (signed_ok < 0)
			*error = "The Kanso signing key is not on this system";
		else
			*status = 11;
		return false;
	}
	return true;
}

status_t
ActionThread(void* arg)
{
	std::unique_ptr<ActionJob> job((ActionJob*)arg);
	if (job->remove || !job->fds.empty()) {
		HelperResult result;
		int rc;
		if (job->remove)
			rc = HelperRemove(job->user, job->pass, job->name.c_str(), &result);
		else if (job->own_file)
			rc = HelperInstall(job->user, job->pass, job->fds[0], &result);
		else
			rc = HelperApply(job->user, job->pass, job->name.c_str(),
				job->update, job->fds, &result);
		explicit_bzero(job->pass, sizeof(job->pass));
		PostDone(job.get(), rc != 0 ? -1 : result.status, result.line.c_str());
		return 0;
	}

	for (size_t i = 0; i < job->files.size(); i++)
		job->total += job->files[i].size_bytes;
	for (size_t i = 0; i < job->files.size(); i++) {
		const DepotPackage& pkg = job->files[i];
		int status;
		std::string error;
		if (!FetchFile(job.get(), pkg, &status, &error)) {
			PostDone(job.get(), status, error.c_str());
			return 0;
		}
		if (pkg.name != job->name)
			continue;
		int net = -1;
		ReadNet(job->paths.back().c_str(), &net);
		std::string hosts;
		FetchHosts(job->paths.back().c_str(), &hosts);
		BMessage facts(kMsgFacts);
		facts.AddString("name", job->name.c_str());
		facts.AddInt32("net", net);
		facts.AddInt32("signed", 1);
		facts.AddString("hosts", hosts.c_str());
		job->messenger.SendMessage(&facts);
	}
	// The password is asked only after the files check out, then wiped
	// as soon as the helper has read the fds.
	BMessage need(kMsgNeedPass);
	need.AddString("name", job->name.c_str());
	for (size_t i = 0; i < job->fds.size(); i++) {
		need.AddInt32("fd", job->fds[i]);
		need.AddString("path", job->paths[i].c_str());
	}
	if (job->messenger.SendMessage(&need) == B_OK) {
		// The window owns the files now.
		job->fds.clear();
		job->paths.clear();
	}
	return 0;
}

}  // namespace

DepotWindow::DepotWindow()
	:
	BWindow(BRect(16, 28, 1264, 730), kDepotName, B_TITLED_WINDOW,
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
	fTierMenu(nullptr),
	fTierLabel(nullptr),
	fCommand(nullptr),
	fSummaryScroll(nullptr),
	fDescriptionScroll(nullptr),
	fIconView(nullptr),
	fIcon(nullptr),
	fProgramsLoaded(false),
	fFactNet(-1),
	fFactSigned(0),
	fBusy(false),
	fFilling(false),
	fReady(false),
	fHaveOpened(false),
	fPicked(false),
	fOwnFile(false),
	fUpdating(false)
{
	fIcon = MakeGenericIcon();
	fCategories = new BListView("categories");
	fCategories->SetSelectionMessage(new BMessage(kMsgCategory));
	BScrollView* categories = new BScrollView("category-scroll", fCategories,
		0, false, true);
	float categoryWidth = be_plain_font->StringWidth(
		"Development & Engineering (64)") + 28;
	categories->SetExplicitMinSize(BSize(categoryWidth, 200));

	fSearch = new BTextControl("search", "Search:", "",
		new BMessage(kMsgSearch));
	fSearch->SetModificationMessage(new BMessage(kMsgSearch));

	BPopUpMenu* tiers = new BPopUpMenu("All");
	tiers->SetRadioMode(true);
	struct TierItem {
		const char* label;
		const char* tier;
	};
	const TierItem tierItems[] = {
		{ "All", "" },
		{ "Kanso Native", "native" },
		{ "Integrated Ports", "port" },
		{ "CLI Tools", "cli" }
	};
	for (size_t i = 0; i < sizeof(tierItems) / sizeof(tierItems[0]); i++) {
		BMessage* message = new BMessage(kMsgTier);
		message->AddString("tier", tierItems[i].tier);
		BMenuItem* item = new BMenuItem(tierItems[i].label, message);
		tiers->AddItem(item);
		if (i == 0)
			item->SetMarked(true);
	}
	fTierMenu = new BMenuField("tier", "Show:", tiers);

	fPackages = new BColumnListView("packages", B_NAVIGABLE, B_FANCY_BORDER,
		false);
	fPackages->SetSelectionMode(B_SINGLE_SELECTION_LIST);
	fPackages->SetSelectionMessage(new BMessage(kMsgSelect));
	fPackages->SetSortingEnabled(false);
	fPackages->SetExplicitMinSize(BSize(560, 220));
	fPackages->AddColumn(new BBitmapColumn("", 22, 20, 28, B_ALIGN_CENTER), 0);
	fPackages->AddColumn(new BStringColumn("Name", 108, 72, 200,
		B_TRUNCATE_END), 1);
	fPackages->AddColumn(new BStringColumn("Summary", 150, 72, 360,
		B_TRUNCATE_END), 2);
	fPackages->AddColumn(new BStringColumn("Category", 108, 72, 180,
		B_TRUNCATE_END), 3);
	fPackages->AddColumn(new BStringColumn("Version", 64, 52, 120,
		B_TRUNCATE_END), 4);
	fPackages->AddColumn(new BStringColumn("Size", 64, 52, 100,
		B_TRUNCATE_END), 5);
	fPackages->AddColumn(new BStringColumn("State", 72, 64, 100,
		B_TRUNCATE_END), 6);

	fIconView = new IconView();
	fName = new BStringView("pkg-name", "");
	fVersion = new BStringView("pkg-version", "");
	fTierLabel = new BStringView("pkg-tier", "");
	fSummary = new BTextView("summary");
	fDescription = new BTextView("description");
	fSummary->MakeEditable(false);
	fDescription->MakeEditable(false);
	fSummary->SetWordWrap(true);
	fDescription->SetWordWrap(true);
	fSummaryScroll = new BScrollView("summary-scroll", fSummary,
		0, false, true);
	fDescriptionScroll = new BScrollView("description-scroll",
		fDescription, 0, false, true);
	fSummaryScroll->SetExplicitMinSize(BSize(168, 48));
	fDescriptionScroll->SetExplicitMinSize(BSize(168, 72));
	fSize = new BStringView("pkg-size", "");
	fCommand = new BStringView("pkg-command", "");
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
				.AddGroup(B_HORIZONTAL, B_USE_DEFAULT_SPACING)
					.Add(fSearch)
					.Add(fTierMenu)
				.End()
				.Add(fPackages)
			.End()
			.AddGroup(B_VERTICAL, B_USE_SMALL_SPACING)
				.AddGroup(B_HORIZONTAL, B_USE_SMALL_SPACING)
					.Add(fIconView)
					.AddGroup(B_VERTICAL, 0)
						.Add(fName)
						.Add(fVersion)
						.Add(fTierLabel)
					.End()
				.End()
				.Add(fSummaryScroll)
				.Add(fDescriptionScroll)
				.Add(fSize)
				.Add(fCommand)
				.Add(fNetwork)
				.Add(fSigned)
				.Add(fStatus)
				.Add(fUpdated)
				.AddGlue()
				.Add(fAction)
			.End()
		.End();

	SetDetailVisible(false);
	AddCommonFilter(new TierKeyFilter(this));
	PostMessage(kMsgReady);
}

DepotWindow::~DepotWindow()
{
	if (fPackages != nullptr)
		fPackages->Clear();
	for (std::map<std::string, BBitmap*>::iterator it = fMiniIcons.begin();
			it != fMiniIcons.end(); ++it)
		delete it->second;
	for (std::map<std::string, BBitmap*>::iterator it = fLargeIcons.begin();
			it != fLargeIcons.end(); ++it)
		delete it->second;
	delete fIcon;
	fIcon = nullptr;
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
	fOpened.installed_by.clear();
	for (size_t i = 0; i < fInstalled.size(); i++) {
		if (fInstalled[i].name != fOpened.name)
			continue;
		fOpened.installed = true;
		fOpened.installed_version = fInstalled[i].version;
		fOpened.installed_by = fInstalled[i].installed_by;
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
		if (!on)
			fCatalog.packages[i].installed_by.clear();
		else if (fCatalog.packages[i].installed_by.empty())
			fCatalog.packages[i].installed_by = "admin";
		break;
	}
	if (fHaveOpened && fOpened.name == name) {
		fOpened.installed = on;
		fOpened.installed_version = on ? version : std::string();
		if (!on)
			fOpened.installed_by.clear();
		else if (fOpened.installed_by.empty())
			fOpened.installed_by = "admin";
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
		row.installed_by = "admin";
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
	return RowPackageName(fPackages->CurrentSelection());
}

void
DepotWindow::MarkTier()
{
	if (fTierMenu == nullptr || fTierMenu->Menu() == nullptr)
		return;
	BMenu* menu = fTierMenu->Menu();
	for (int32 i = 0; i < menu->CountItems(); i++) {
		BMenuItem* item = menu->ItemAt(i);
		if (item == nullptr || item->Message() == nullptr)
			continue;
		const char* value = nullptr;
		item->Message()->FindString("tier", &value);
		bool mark = fTier == (value == nullptr ? "" : value);
		if (item->IsMarked() != mark)
			item->SetMarked(mark);
	}
}

void
DepotWindow::LoadPrograms()
{
	if (fProgramsLoaded)
		return;
	fProgramsLoaded = true;
	BDirectory dir("/usr/bin");
	if (dir.InitCheck() == B_OK) {
		BEntry entry;
		while (dir.GetNextEntry(&entry) == B_OK) {
			if (entry.IsDirectory())
				continue;
			BPath path;
			if (entry.GetPath(&path) != B_OK || path.Leaf() == nullptr)
				continue;
			RememberProgram(&fPrograms, FoldName(path.Leaf()), path.Path());
		}
	}
	FILE* tab = fopen("/usr/share/kanso/deskbar/applications.tab", "r");
	if (tab == nullptr)
		return;
	char line[512];
	while (fgets(line, (int)sizeof(line), tab) != nullptr) {
		char* first = strchr(line, '\t');
		if (first == nullptr)
			continue;
		char* second = strchr(first + 1, '\t');
		if (second == nullptr)
			continue;
		*second = '\0';
		std::string name = first + 1;
		std::string path = second + 1;
		while (!path.empty()
			&& (path[path.size() - 1] == '\n' || path[path.size() - 1] == '\r'))
			path.erase(path.size() - 1);
		RememberProgram(&fPrograms, FoldName(name), path);
		size_t slash = path.rfind('/');
		std::string base = slash == std::string::npos
			? path : path.substr(slash + 1);
		RememberProgram(&fPrograms, FoldName(base), path);
	}
	fclose(tab);
}

BBitmap*
DepotWindow::IconFor(const std::string& name, bool large)
{
	LoadPrograms();
	if (fNoIcon.find(name) != fNoIcon.end())
		return fIcon;
	std::map<std::string, BBitmap*>& cache = large ? fLargeIcons : fMiniIcons;
	std::map<std::string, BBitmap*>::iterator have = cache.find(name);
	if (have != cache.end() && have->second != nullptr)
		return have->second;
	BBitmap* bitmap = LoadProgramIcon(ProgramPath(fPrograms, name),
		large ? 32 : 16);
	if (bitmap == nullptr) {
		// A missing mini icon means the program has no icon at all.
		if (!large)
			fNoIcon.insert(name);
		return fIcon;
	}
	cache[name] = bitmap;
	return bitmap;
}

void
DepotWindow::SetDetailVisible(bool on)
{
	BView* views[] = {
		fIconView, fTierLabel, fSummaryScroll, fDescriptionScroll,
		fSize, fCommand, fNetwork, fSigned, fAction
	};
	for (size_t i = 0; i < sizeof(views) / sizeof(views[0]); i++) {
		if (views[i] == nullptr)
			continue;
		if (on) {
			if (views[i]->IsHidden())
				views[i]->Show();
		} else if (!views[i]->IsHidden()) {
			views[i]->Hide();
		}
	}
}

bool
DepotWindow::CategoryHoldsCli(const std::string& category) const
{
	if (category == "Command-line Tools")
		return true;
	for (size_t i = 0; i < fCatalog.packages.size(); i++) {
		const DepotPackage& pkg = fCatalog.packages[i];
		if (pkg.category == category && pkg.ui_tier == "cli")
			return true;
	}
	return false;
}

int
DepotWindow::CategoryCount(const std::string& category) const
{
	int count = CountShown(fCatalog, category, "");
	bool installed = category == kCategoryInstalled;
	bool cli = !installed && CategoryHoldsCli(category);
	if (!installed && !cli)
		return count;
	for (size_t i = 0; i < fInstalled.size(); i++) {
		const InstalledPackage& row = fInstalled[i];
		if (!UserAdded(row))
			continue;
		if (FindPackage(row.name) != nullptr)
			continue;
		if (installed || row.category == "cli")
			count++;
	}
	return count;
}

void
DepotWindow::ShowHeading()
{
	const char* title = fCategory.empty() ? kCategoryAll : fCategory.c_str();
	fName->SetText(title);
	std::string counted = fCategory.empty() ? std::string(kCategoryAll) : fCategory;
	int count = CategoryCount(counted);
	char line[64];
	snprintf(line, sizeof(line), "%d %s", count,
		count == 1 ? "package" : "packages");
	fVersion->SetText(line);
	fSummary->SetText("");
	fDescription->SetText("");
	fAction->SetLabel("Install");
	fAction->SetEnabled(false);
	SetDetailVisible(false);
	if (fIconView != nullptr)
		((IconView*)fIconView)->SetBitmap(nullptr);
}

void
DepotWindow::FillCategories()
{
	fFilling = true;
	while (fCategories->CountItems() > 0)
		delete fCategories->RemoveItem((int32)0);

	int featured = CountShown(fCatalog, kCategoryFeatured, "");
	if (featured > 0) {
		char label[64];
		snprintf(label, sizeof(label), "%s (%d)", kCategoryFeatured, featured);
		fCategories->AddItem(new CategoryItem(kCategoryFeatured, label));
	}
	char allLabel[64];
	snprintf(allLabel, sizeof(allLabel), "%s (%d)", kCategoryAll,
		CountShown(fCatalog, kCategoryAll, ""));
	fCategories->AddItem(new CategoryItem(kCategoryAll, allLabel));

	std::vector<std::string> names;
	for (size_t i = 0; i < fCatalog.packages.size(); i++) {
		const std::string& category = fCatalog.packages[i].category;
		if (category.empty())
			continue;
		if (std::find(names.begin(), names.end(), category) == names.end())
			names.push_back(category);
	}
	std::sort(names.begin(), names.end());
	for (size_t i = 0; i < names.size(); i++) {
		int count = CategoryCount(names[i]);
		std::string label = names[i] + " (" + std::to_string(count) + ")";
		fCategories->AddItem(new CategoryItem(names[i].c_str(), label.c_str()));
	}

	char installedLabel[64];
	char updatesLabel[64];
	snprintf(installedLabel, sizeof(installedLabel), "%s (%d)",
		kCategoryInstalled, CategoryCount(kCategoryInstalled));
	snprintf(updatesLabel, sizeof(updatesLabel), "%s (%d)",
		kCategoryUpdates, CountShown(fCatalog, kCategoryUpdates, ""));
	fCategories->AddItem(new CategoryItem(kCategoryInstalled, installedLabel));
	fCategories->AddItem(new CategoryItem(kCategoryUpdates, updatesLabel));

	int32 select = 0;
	if (fPicked && !fCategory.empty()) {
		for (int32 i = 0; i < fCategories->CountItems(); i++) {
			CategoryItem* item = (CategoryItem*)fCategories->ItemAt(i);
			if (item != nullptr && fCategory == item->Key()) {
				select = i;
				break;
			}
		}
	}
	fCategories->Select(select);
	CategoryItem* chosen = (CategoryItem*)fCategories->ItemAt(select);
	if (chosen != nullptr)
		fCategory = chosen->Key();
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
		if (!PackageShown(pkg, fCategory, query, fTier))
			continue;
		AddPackageRow(fPackages, pkg, IconFor(pkg.name, false));
	}
	if (fHaveOpened && PackageShown(fOpened, fCategory, query, fTier))
		AddPackageRow(fPackages, fOpened, IconFor(fOpened.name, false));
	bool wantInstalled = fCategory == kCategoryInstalled;
	bool wantCli = CategoryHoldsCli(fCategory);
	if (wantInstalled || wantCli) {
		for (size_t i = 0; i < fInstalled.size(); i++) {
			const InstalledPackage& row = fInstalled[i];
			if (FindPackage(row.name) != nullptr)
				continue;
			if (!UserAdded(row))
				continue;
			if (!wantInstalled && row.category != "cli")
				continue;
			bool tierOk = fTier.empty()
				|| (fTier == "cli" && row.category == "cli");
			if (!tierOk)
				continue;
			if (!QueryMatches(row.name, "", query))
				continue;
			AddExtraRow(fPackages, row, IconFor(row.name, false));
		}
	}
	if (!keep.empty()) {
		for (int32 i = 0; i < fPackages->CountRows(); i++) {
			BRow* row = fPackages->RowAt(i);
			if (keep == RowPackageName(row)) {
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
		ShowHeading();
		return;
	}
	SetDetailVisible(true);
	if (fIconView != nullptr) {
		const std::string& iconName = extra_on ? extra.name : pkg->name;
		((IconView*)fIconView)->SetBitmap(IconFor(iconName, true));
	}
	bool installed = extra_on || (pkg != nullptr && pkg->installed);
	bool update = pkg != nullptr && IsUpdate(*pkg);
	bool builtin = pkg != nullptr && PackageBuiltIn(*pkg);
	std::string version = extra_on ? extra.version : ShownVersion(*pkg);
	std::string title = extra_on ? extra.name : PackageDisplayName(*pkg);
	fName->SetText(title.c_str());
	fVersion->SetText(version.c_str());
	SetLine(fTierLabel, pkg != nullptr ? PackageTierLabel(*pkg) : std::string());
	fSummary->SetText(pkg != nullptr ? pkg->summary.c_str() : "");
	fDescription->SetText(pkg != nullptr ? pkg->description.c_str() : "");
	if (pkg != nullptr && pkg->size_bytes != 0)
		SetLine(fSize, FormatBytes(pkg->size_bytes));
	else
		SetLine(fSize, "");
	SetLine(fCommand, std::string("kpac install ") + fSelected);
	std::string netLine;
	if (fFactName == fSelected && fFactNet == 0)
		netLine = "Uses the network";
	else if (fFactName == fSelected && fFactNet == 1)
		netLine = "Does not use the network";
	if (fFactName == fSelected && !fFactHosts.empty()) {
		if (!netLine.empty())
			netLine += ", ";
		netLine += "downloads from ";
		netLine += fFactHosts;
	}
	SetLine(fNetwork, netLine);
	if (fFactName == fSelected && fFactSigned == 1)
		SetLine(fSigned, "Signed by Kanso");
	else if (fFactName == fSelected && fFactSigned == 0)
		SetLine(fSigned, "Not signed by the Kanso key");
	else if (fFactName == fSelected && fFactSigned < 0)
		SetLine(fSigned, "The Kanso signing key is not on this system");
	else
		SetLine(fSigned, "");
	// Image programs show Built in and have no Remove. A newer catalog
	// version still offers Update.
	if (builtin && !update) {
		fAction->SetEnabled(false);
		if (!fAction->IsHidden())
			fAction->Hide();
		return;
	}
	if (fAction->IsHidden())
		fAction->Show();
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
	CloseFiles(&fPkgFds, &fPkgPaths);
}

void
DepotWindow::StartHelper(bool remove)
{
	char user[33];
	char pass[129];
	explicit_bzero(user, sizeof(user));
	explicit_bzero(pass, sizeof(pass));
	PasswordWindow* dialog = new PasswordWindow(this,
		remove ? "" : fAlso.c_str());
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
		job->update = fUpdating;
		job->own_file = fOwnFile;
		job->fds.swap(fPkgFds);
		job->paths.swap(fPkgPaths);
	}
	fBusy = true;
	fAction->SetEnabled(false);
	SetStatus(remove ? "Removing..." : "Installing...");
	thread_id tid = spawn_thread(ActionThread, "depot helper",
		B_NORMAL_PRIORITY, job);
	if (tid < B_OK || resume_thread(tid) != B_OK) {
		if (tid >= B_OK)
			kill_thread(tid);
		delete job;
		fBusy = false;
		ShowSelected();
		SetStatus("could not start the install");
	}
}

bool
DepotWindow::PlanInstall(bool update, std::vector<DepotPackage>* files)
{
	std::string body;
	std::string etag;
	if (!LoadCache(fDir, &body, &etag)) {
		SetStatus("could not read the catalog");
		return false;
	}
	std::vector<kpac_install_installed> installed(fInstalled.size());
	for (size_t i = 0; i < fInstalled.size(); i++) {
		installed[i].name = fInstalled[i].name.c_str();
		installed[i].version = fInstalled[i].version.c_str();
		installed[i].install_reason = nullptr;
	}
	kpac_solv_job job;
	job.op = update ? KPAC_SOLV_JOB_UPDATE : KPAC_SOLV_JOB_INSTALL;
	job.name = fSelected.c_str();
	kpac_install_view view;
	memset(&view, 0, sizeof(view));
	if (kpac_install_plan_catalog(nullptr, body.data(), body.size(),
			installed.data(), installed.size(), &job, &view) != 0
		|| view.sentence == nullptr) {
		kpac_install_view_free(&view);
		SetStatus("could not make a plan");
		return false;
	}
	std::string problem;
	if (view.ndownloads == 0)
		problem = view.sentence;
	else if (view.ndownloads > 64)
		problem = "The plan has more than 64 packages";
	std::string also;
	size_t others = 0;
	for (size_t i = 0; problem.empty() && i < view.ndownloads; i++) {
		const kpac_install_download& row = view.downloads[i];
		if (fSelected != row.name) {
			if (others < 3)
				also += (others == 0 ? "" : ", ") + std::string(row.name);
			others++;
		}
		const DepotPackage* pkg = FindPackage(row.name);
		if (pkg == nullptr || pkg->version != row.version
			|| pkg->sha256 != row.sha256) {
			problem = std::string("The catalog has no file for ") + row.name;
			break;
		}
		std::string url = PackageUrl(pkg->download_url);
		if (url.empty() || !UrlIsDepot(url.c_str()))
			problem = "The download URL is not on kansoos.com";
		else if (pkg->size_bytes == 0 || pkg->size_bytes > kDepotMaxPackage)
			problem = "The catalog did not name a size the helper can read";
		files->push_back(*pkg);
	}
	fAlso.clear();
	if (others > 0)
		fAlso = "Also installs " + also;
	if (others > 3)
		fAlso += " and " + std::to_string(others - 3) + " more";
	fUpdating = update;
	fOwnFile = false;
	kpac_install_view_free(&view);
	if (problem.empty())
		return true;
	SetStatus(problem.c_str());
	return false;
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
	if (pkg != nullptr && PackageBuiltIn(*pkg) && !update)
		return;
	if (extra_on && !UserAdded(extra))
		return;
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
		if (PackageCpuOk(fOpenedPath.c_str()) == 0) {
			SetStatus((std::string("this CPU cannot run ") + fSelected).c_str());
			return;
		}
		int fd = open(fOpenedPath.c_str(), O_RDONLY | O_CLOEXEC);
		if (fd < 0) {
			SetStatus("Not a file");
			return;
		}
		CloseDownload();
		fPkgFds.push_back(fd);
		fOwnFile = true;
		fAlso.clear();
		fBusy = true;
		fAction->SetEnabled(false);
		StartHelper(false);
		return;
	}
	std::vector<DepotPackage> files;
	if (!PlanInstall(update, &files))
		return;
	ActionJob* job = new ActionJob();
	job->remove = false;
	job->name = fSelected;
	job->files.swap(files);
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
	if (fTierMenu != nullptr && fTierMenu->Menu() != nullptr)
		fTierMenu->Menu()->SetTargetForItems(this);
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
		if (pkg.display_name.empty())
			pkg.display_name = fCatalog.packages[i].display_name;
		if (pkg.ui_tier.empty())
			pkg.ui_tier = fCatalog.packages[i].ui_tier;
		if (pkg.ui_tier_label.empty())
			pkg.ui_tier_label = fCatalog.packages[i].ui_tier_label;
		pkg.featured = fCatalog.packages[i].featured;
		break;
	}
	for (size_t i = 0; i < fInstalled.size(); i++) {
		if (fInstalled[i].name != pkg.name)
			continue;
		pkg.installed = true;
		pkg.installed_version = fInstalled[i].version;
		pkg.installed_by = fInstalled[i].installed_by;
		break;
	}
	fOpened = pkg;
	fHaveOpened = true;
	fOpenedPath = path;
	fSelected = pkg.name;
	fFactName = pkg.name;
	fFactHosts.clear();
	FetchHosts(path.c_str(), &fFactHosts);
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
		CategoryItem* item = (CategoryItem*)fCategories->ItemAt(index);
		if (item == nullptr)
			return;
		std::string key = item->Key();
		if (key != fCategory)
			fPicked = true;
		fCategory = key;
		Refill();
		return;
	}
	case kMsgTier:
	{
		const char* tier = nullptr;
		if (message->FindString("tier", &tier) == B_OK && tier != nullptr)
			fTier = tier;
		else
			fTier.clear();
		MarkTier();
		if (!fFilling)
			Refill();
		return;
	}
	case kMsgCycle:
	{
		if (!TierFocused(this))
			return;
		int32 step = 1;
		message->FindInt32("step", &step);
		const char* values[] = { "", "native", "port", "cli" };
		int index = 0;
		for (int i = 0; i < 4; i++) {
			if (fTier == values[i])
				index = i;
		}
		index += step < 0 ? -1 : 1;
		if (index < 0)
			index = 3;
		if (index > 3)
			index = 0;
		fTier = values[index];
		MarkTier();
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
		const char* name = nullptr;
		message->FindString("name", &name);
		if (name != nullptr)
			fSelected = name;
		CloseDownload();
		int32 fd;
		const char* path;
		for (int32 i = 0; message->FindInt32("fd", i, &fd) == B_OK
				&& message->FindString("path", i, &path) == B_OK; i++) {
			fPkgFds.push_back(fd);
			fPkgPaths.push_back(path);
		}
		if (fPkgFds.empty()) {
			fBusy = false;
			ShowSelected();
			SetStatus("could not keep the download");
			return;
		}
		// The last progress line is a byte count, not news.
		SetStatus("");
		StartHelper(false);
		return;
	}
	case kMsgFacts:
	{
		const char* name = nullptr;
		int32 net = -1;
		int32 signed_ok = 0;
		const char* hosts = nullptr;
		message->FindString("name", &name);
		message->FindInt32("net", &net);
		message->FindInt32("signed", &signed_ok);
		message->FindString("hosts", &hosts);
		if (name != nullptr)
			fFactName = name;
		fFactHosts = hosts == nullptr ? "" : hosts;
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
		// This window is still the old program.
		if (status == 0 && !remove && name != nullptr
			&& strcmp(name, "depot") == 0)
			sentence = "Updated. Close and open the App Store to use it";
		SetStatus(sentence.c_str());
		if (status == 0 && !remove && name != nullptr && fFactName == name)
			fFactSigned = 1;
		if (status == 0 && name != nullptr) {
			const DepotPackage* pkg = FindPackage(name);
			std::string version = pkg != nullptr ? pkg->version : std::string();
			Remember(name, !remove, version);
		}
		RefreshInstalled();
		FillCategories();
		Refill();
		return;
	}
	default:
		BWindow::MessageReceived(message);
	}
}
