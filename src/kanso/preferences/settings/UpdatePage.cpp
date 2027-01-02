/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 *
 * System Update. The system is one package, kanso-system, in the store's
 * catalog. This page looks for a newer one, gets it, checks it and hands it
 * to the install service, which wants the password and does the work. The
 * service also keeps the version before this one and can put it back.
 */


#include "Setting.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <algorithm>
#include <fstream>
#include <mutex>
#include <sstream>
#include <thread>

#include <Button.h>
#include <Catalog.h>
#include <FindDirectory.h>
#include <LayoutBuilder.h>
#include <Messenger.h>
#include <Path.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include "AccountDialogs.h"
#include "Catalog.h"
#include "Helper.h"
#include "Http.h"
#include "Inspect.h"
#include "SettingsWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "UpdatePage"


static const char* const kAgent = "Kanso-Settings";
static const char* const kSystemPackage = "kanso-system";
static const char* const kDeskbar = "application/x-vnd.Be-TSKB";
// Deskbar's Restart (BarApp.h). "confirm" makes it ask first.
static const uint32 kDeskbarRestart = 302;
static const uint32 kMsgGo = 'upgo';


enum UpdatePhase {
	kIdle,			// the last look failed
	kChecking,
	kCurrent,		// nothing newer
	kFound,
	kGetting,
	kReady,			// downloaded and checked, the password is next
	kInstalling,
	kGoingBack,
	kRestart		// done, the PC has to restart
};


struct UpdateState {
	~UpdateState() { Drop(); }

	// With the lock held.
	void Drop()
	{
		if (file < 0)
			return;
		close(file);
		file = -1;
		unlink(path.c_str());
	}

	std::mutex		lock;
	UpdatePhase		phase = kChecking;
	bool			looked = false;
	std::string		have;
	DepotPackage	found;
	uint64_t		got = 0;
	// The downloaded package. It keeps its name while it is needed: a file
	// without one can't be read from /users.
	int				file = -1;
	std::string		path;
	bool			canGoBack = false;
	// What went wrong last.
	BString			problem;
};

typedef std::shared_ptr<UpdateState> UpdateRef;


// "kanso_base = 2026.4.2", written by the image and by every system package.
static std::string
system_version()
{
	std::ifstream file("/usr/share/kanso/base-provides");
	std::string name, equals, version;
	std::string line;
	while (std::getline(file, line)) {
		std::istringstream words(line);
		if (words >> name >> equals >> version && name == "kanso_base"
			&& equals == "=") {
			return version;
		}
	}
	return "";
}


static void
finish(const UpdateRef& state, UpdatePhase phase, const char* problem)
{
	std::lock_guard<std::mutex> guard(state->lock);
	state->phase = phase;
	state->problem = problem;
}


static BString
reason(const char* text, const std::string& detail)
{
	BString result(text);
	if (!detail.empty())
		result << " " << detail.c_str() << ".";
	return result;
}


static void
check_for_update(UpdateRef state)
{
	std::string version;
	HttpBody body;
	DepotCatalog catalog;
	std::string error;
	if (!ReadOsVersion(&version)) {
		finish(state, kIdle,
			B_TRANSLATE("The version of this system is not known."));
		return;
	}
	if (HttpGet(CatalogUrl(version).c_str(), "", 8u * 1024u * 1024u, kAgent,
			&body) != 0) {
		finish(state, kIdle, reason(
			B_TRANSLATE("The store could not be reached:"), body.error));
		return;
	}
	if (!CatalogFromJson(body.body.data(), body.body.size(), &catalog,
			&error)) {
		finish(state, kIdle, reason(
			B_TRANSLATE("The store's answer was not understood:"), error));
		return;
	}

	std::lock_guard<std::mutex> guard(state->lock);
	state->phase = kCurrent;
	state->problem = "";
	for (const DepotPackage& package : catalog.packages) {
		if (package.name == kSystemPackage
			&& CatalogNewer(state->have.c_str(), package.version.c_str())) {
			state->found = package;
			state->phase = kFound;
		}
	}
}


static int
note_progress(void* data, uint64_t got, uint64_t)
{
	UpdateState* state = (UpdateState*)data;
	std::lock_guard<std::mutex> guard(state->lock);
	state->got = got;
	return 0;
}


// Downloads the package, checks it, and asks the service whether it would
// take it: that is where apps that are not ready are named.
static BString
get_package(const UpdateRef& state, const DepotPackage& package)
{
	std::string url = PackageUrl(package.download_url);
	if (url.empty() || package.size_bytes == 0
		|| package.size_bytes > kDepotMaxPackage) {
		return B_TRANSLATE("The store's answer was not understood.");
	}

	BPath path;
	if (find_directory(B_USER_CACHE_DIRECTORY, &path, true) != B_OK
		|| path.Append("system-update.kpac") != B_OK) {
		return B_TRANSLATE("There is no place to keep the download.");
	}
	// One name, so what an interrupted download left is used up by the next.
	const char* name = path.Path();
	unlink(name);
	int fd = open(name, O_RDWR | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC,
		0600);
	if (fd < 0) {
		return reason(B_TRANSLATE("The download could not be kept:"),
			strerror(errno));
	}
	{
		std::lock_guard<std::mutex> guard(state->lock);
		state->file = fd;
		state->path = name;
	}

	BString problem;
	std::string error;
	if (HttpSave(url.c_str(), fd, package.size_bytes, kAgent, note_progress,
			state.get(), &error) != 0) {
		problem = reason(B_TRANSLATE("The download did not finish:"), error);
	} else if (Sha256Matches(name, package.sha256.c_str()) != 0)
		problem = B_TRANSLATE("The download is damaged. Try again.");
	else if (SignedByKanso(name) != 1)
		problem = B_TRANSLATE("The update is not signed by Kanso.");
	else if (PackageCpuOk(name) != 1)
		problem = B_TRANSLATE("This PC's processor can't run the update.");
	return problem;
}


// Asks for the password, then installs the update or goes back.
class UpdatePassword : public BWindow {
public:
	UpdatePassword(const UpdateRef& state, const BString& user, bool back)
		:
		BWindow(BRect(0, 0, 380, 160), back
				? B_TRANSLATE("Go back to the previous version")
				: B_TRANSLATE("Install the update"),
			B_TITLED_WINDOW_LOOK, B_MODAL_APP_WINDOW_FEEL,
			B_NOT_ZOOMABLE | B_NOT_MINIMIZABLE | B_NOT_RESIZABLE
				| B_AUTO_UPDATE_SIZE_LIMITS | B_CLOSE_ON_ESCAPE),
		fState(state),
		fUser(user),
		fBack(back)
	{
		fPassword = new BTextControl("password", B_TRANSLATE("Password:"), "",
			NULL);
		AccountHideTyping(fPassword);
		fProblem = new BStringView("problem", "");
		BButton* cancel = new BButton("cancel", B_TRANSLATE("Cancel"),
			new BMessage(B_QUIT_REQUESTED));
		BButton* go = new BButton("go", back ? B_TRANSLATE("Go back")
			: B_TRANSLATE("Install"), new BMessage(kMsgGo));
		BLayoutBuilder::Group<>(this, B_VERTICAL, B_USE_SMALL_SPACING)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(new BStringView("intro", back
				? B_TRANSLATE("The version before this one comes back. Your "
					"files and apps stay.")
				: B_TRANSLATE("The update is downloaded and checked. Type "
					"your password to install it.")))
			.AddGrid(B_USE_SMALL_SPACING, B_USE_SMALL_SPACING)
				.AddTextControl(fPassword, 0, 0)
			.End()
			.Add(fProblem)
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(cancel)
				.Add(go)
			.End();
		go->MakeDefault(true);
		fPassword->MakeFocus(true);
		CenterOnScreen();
	}

	virtual void MessageReceived(BMessage* message)
	{
		if (message->what != kMsgGo) {
			BWindow::MessageReceived(message);
			return;
		}
		std::string password(fPassword->Text());
		fPassword->SetText("");
		if (password.empty()) {
			fProblem->SetText(B_TRANSLATE("Type your password."));
			return;
		}
		UpdatePhase before;
		{
			std::lock_guard<std::mutex> guard(fState->lock);
			before = fState->phase;
			if (before == kInstalling || before == kGoingBack)
				return;
			fState->phase = fBack ? kGoingBack : kInstalling;
			fState->problem = "";
		}
		std::thread(&UpdatePassword::_Work, fState, fUser, password, fBack,
			before).detach();
		explicit_bzero(&password[0], password.size());
		Quit();
	}

private:
	static void _Work(UpdateRef state, BString user, std::string password,
		bool back, UpdatePhase before)
	{
		HelperResult result;
		int file;
		{
			std::lock_guard<std::mutex> guard(state->lock);
			file = state->file;
		}
		int sent = back
			? HelperSystemGoBack(user.String(), password.c_str(), &result)
			: HelperApply(user.String(), password.c_str(), kSystemPackage,
				false, std::vector<int>(1, file), &result);
		explicit_bzero(&password[0], password.size());
		if (sent == 0 && result.status == 0) {
			{
				std::lock_guard<std::mutex> guard(state->lock);
				state->Drop();
			}
			finish(state, kRestart, "");
			return;
		}
		std::string why = result.line;
		if (sent == 0 && result.status > 0)
			StatusSentence(result.status, result.line.c_str(), false, &why);
		finish(state, before, reason(back
			? B_TRANSLATE("Nothing was changed:")
			: B_TRANSLATE("The update was not installed:"), why));
	}

	UpdateRef		fState;
	BString			fUser;
	bool			fBack;
	BTextControl*	fPassword;
	BStringView*	fProblem;
};


static BString
status_line(const UpdateState& state)
{
	BString text;
	switch (state.phase) {
		case kIdle:
			break;
		case kChecking:
			text = B_TRANSLATE("Looking for an update" B_UTF8_ELLIPSIS);
			break;
		case kCurrent:
			text = B_TRANSLATE("This is the newest version.");
			break;
		case kFound:
		case kReady:
			text = B_TRANSLATE("Kanso OS %version% is ready to install "
				"(%size%).");
			break;
		case kGetting:
			text = B_TRANSLATE("Getting %version%: %percent% % of %size%");
			break;
		case kInstalling:
			text = B_TRANSLATE("Installing %version%. Keep the PC on.");
			break;
		case kGoingBack:
			text = B_TRANSLATE("Going back. Keep the PC on.");
			break;
		case kRestart:
			text = B_TRANSLATE("Done. Restart the PC to finish.");
			break;
	}
	text.ReplaceFirst("%version%", state.found.version.c_str());
	text.ReplaceFirst("%size%", FormatBytes(state.found.size_bytes).c_str());
	uint64_t size = std::max(state.found.size_bytes, (uint64_t)1);
	text.ReplaceFirst("%percent%", number(state.got * 100 / size));
	return text;
}


// A button that is there in one or two phases.
static Setting&
add_phase_button(Tab& tab, const UpdateRef& state, const char* label,
	const char* action, UpdatePhase first, UpdatePhase second, uint32 flags)
{
	Setting& button = tab.Add(kButton, label, flags);
	button.action = action;
	button.visible = [state, first, second]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->phase == first || state->phase == second;
	};
	return button;
}


Page
make_update_page(const Person& person)
{
	Page page;
	page.id = "update";
	page.name = B_TRANSLATE("System Update");

	UpdateRef state = std::make_shared<UpdateState>();
	BString user(person.name);
	state->have = system_version();

	Tab& tab = page.Add("system", B_TRANSLATE("System Update"));
	tab.refresh = 500000;
	// Opening the page looks once. The button looks again.
	tab.load = [state, user]() -> std::function<void()> {
		bool first;
		{
			std::lock_guard<std::mutex> guard(state->lock);
			first = !state->looked;
			state->looked = true;
		}
		if (first) {
			std::thread(check_for_update, state).detach();
			std::thread([state, user]() {
				HelperResult back;
				bool can = HelperSystemPlan(user.String(), -1, &back) == 0
					&& back.status == 0;
				std::lock_guard<std::mutex> guard(state->lock);
				state->canGoBack = can;
			}).detach();
		}
		return std::function<void()>();
	};

	BString now(B_TRANSLATE("This PC has Kanso OS %version%."));
	now.ReplaceFirst("%version%", state->have.c_str());
	tab.Note(now);
	Setting& status = tab.Note("");
	status.get = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return status_line(*state);
	};
	status.visible = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->phase != kIdle;
	};
	Setting& news = tab.Note("");
	news.get = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return BString((state->found.description.empty()
			? state->found.summary : state->found.description).c_str());
	};
	news.visible = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->phase == kFound || state->phase == kReady;
	};
	Setting& problem = tab.Note("");
	problem.get = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->problem;
	};
	problem.visible = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return !state->problem.IsEmpty();
	};

	// Grey while something runs: a tab without a control is not shown.
	Setting& check = tab.Add(kButton, B_TRANSLATE("Updates"));
	check.action = B_TRANSLATE("Check for updates");
	check.visible = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->phase != kFound && state->phase != kReady
			&& state->phase != kRestart;
	};
	check.blocked = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return BString(state->phase == kIdle || state->phase == kCurrent
			? "" : B_TRANSLATE("Please wait"));
	};
	check.press = [state](SettingsWindow* window) -> status_t {
		{
			std::lock_guard<std::mutex> guard(state->lock);
			state->phase = kChecking;
			state->problem = "";
		}
		std::thread(check_for_update, state).detach();
		window->Reload();
		return B_OK;
	};

	add_phase_button(tab, state, B_TRANSLATE("Updates"),
		B_TRANSLATE("Install" B_UTF8_ELLIPSIS),
		kFound, kReady, kAdmin).press
		= [state, user](SettingsWindow* window) -> status_t {
			DepotPackage package;
			{
				std::lock_guard<std::mutex> guard(state->lock);
				if (state->phase == kReady) {
					(new UpdatePassword(state, user, false))->Show();
					return B_OK;
				}
				state->Drop();
				state->phase = kGetting;
				state->got = 0;
				state->problem = "";
				package = state->found;
			}
			BMessenger settings(window);
			std::thread([state, user, package, settings]() {
				BString why = get_package(state, package);
				if (why.IsEmpty()) {
					HelperResult plan;
					if (HelperSystemPlan(user.String(), state->file, &plan) != 0
						|| plan.status != 0) {
						why = reason(B_TRANSLATE(
							"The update can't be installed:"), plan.line);
					}
				}
				{
					std::lock_guard<std::mutex> guard(state->lock);
					state->phase = why.IsEmpty() ? kReady : kFound;
					state->problem = why;
					if (!why.IsEmpty()) {
						state->Drop();
						return;
					}
				}
				(new UpdatePassword(state, user, false))->Show();
			}).detach();
			window->Reload();
			return B_OK;
		};

	add_phase_button(tab, state, B_TRANSLATE("Updates"),
		B_TRANSLATE("Restart now"
		B_UTF8_ELLIPSIS), kRestart, kRestart, 0).press
		= [](SettingsWindow*) -> status_t {
			BMessage restart(kDeskbarRestart);
			restart.AddBool("confirm", true);
			return BMessenger(kDeskbar).SendMessage(&restart);
		};

	tab.Note(B_TRANSLATE("Updates never install by themselves."));

	Setting& back = tab.Add(kButton, B_TRANSLATE("Previous version"), kAdmin);
	back.action = B_TRANSLATE("Go back" B_UTF8_ELLIPSIS);
	back.visible = [state]() {
		std::lock_guard<std::mutex> guard(state->lock);
		return state->canGoBack && (state->phase == kIdle
			|| state->phase == kCurrent || state->phase == kFound
			|| state->phase == kReady);
	};
	back.press = [state, user](SettingsWindow*) -> status_t {
		(new UpdatePassword(state, user, true))->Show();
		return B_OK;
	};
	return page;
}
