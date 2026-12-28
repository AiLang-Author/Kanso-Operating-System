/*
 * Copyright 2004-2020, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Jérôme Duval
 *		Axel Doerfler, axeld@pinc-software.de
 *		Pawan Yerramilli, me@pawanyerramilli.com
 */

#include "TeamMonitorWindow.h"
#include "InputServerTypes.h"
#include "InitControl.h"

#include <errno.h>
#include <new>
#include <stddef.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>

#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <CardLayout.h>
#include <ControlLook.h>
#include <GroupLayoutBuilder.h>
#include <IconView.h>
#include <LayoutBuilder.h>
#include <LocaleRoster.h>
#include <MessageFilter.h>
#include <MessageRunner.h>
#include <OutlineListView.h>
#include <ScrollView.h>
#include <Screen.h>
#include <StringView.h>

#include <tracker_private.h>


static const char* kTerminalSignature = "application/x-vnd.Kanso-Terminal";

static const uint32 kMsgUpdate = 'TMup';
static const uint32 kMsgLaunchTerminal = 'TMlt';
static const uint32 kMsgQuitFailed = 'TMqf';
static const uint32 kMsgDesktopQuit = 'TMdq';
static const uint32 kMsgDesktopLaunch = 'TMdl';
static const uint32 kMsgCrashCheck = 'TMck';
static const uint32 kMsgDeselectAll = 'TMds';

static const uint32 TM_CANCEL = 'TMca';
static const uint32 TM_KILL_APPLICATION = 'TMka';
static const uint32 TM_QUIT_APPLICATION = 'TMqa';
static const uint32 TM_RESTART_DESKTOP = 'TMrd';
static const uint32 TM_RESTART = 'TMrs';
static const uint32 TM_SHUT_DOWN = 'TMsd';
static const uint32 TM_SELECTED_TEAM = 'TMst';

static const bigtime_t kCrashWait = 5000000;

TeamMonitorWindow* gTeamMonitorWindow = NULL;


struct TeamQuitter {
	team_id team;
	thread_id thread;
	BLooper* window;
};


static status_t
quit_team_thread(void* data)
{
	TeamQuitter* teamQuitter = reinterpret_cast<TeamQuitter*>(data);
	if (teamQuitter == NULL)
		return B_ERROR;

	status_t status;
	BMessenger messenger(NULL, teamQuitter->team, &status);
	if (status != B_OK)
		return status;

	BMessage request(B_QUIT_REQUESTED);
	BMessage reply;
	messenger.SendMessage(&request, &reply, 3000000, 3000000);

	bool result = false;
	if (reply.what != B_REPLY
		|| reply.FindBool("result", &result) != B_OK
		|| result == false) {
		BMessage failed(kMsgQuitFailed);
		failed.AddPointer("TeamQuitter", teamQuitter);
		failed.AddInt32("error", reply.what);
		if (teamQuitter->window != NULL)
			teamQuitter->window->PostMessage(&failed);
		return reply.what;
	}
	return B_OK;
}


static filter_result
filter_locale_changed(BMessage* message, BHandler** /*target*/,
	BMessageFilter* /*filter*/)
{
	if (message->what == B_LOCALE_CHANGED && gTeamMonitorWindow != NULL)
		gTeamMonitorWindow->PostMessage(B_LOCALE_CHANGED);
	return B_DISPATCH_MESSAGE;
}


static filter_result
filter_key_down(BMessage* message, BHandler** /*target*/,
	BMessageFilter* /*filter*/)
{
	if (message->what == B_KEY_DOWN && gTeamMonitorWindow != NULL) {
		if (gTeamMonitorWindow->HandleKeyDown(message))
			return B_SKIP_MESSAGE;
	}
	return B_DISPATCH_MESSAGE;
}


// The session kanso-svc listens on @kanso/init/svcctl/<uid>. RESTART is
// the only verb this window sends. A loose be_roster Launch is what left
// the mule with an unmanaged Deskbar.
static bool
send_restart(const char* name)
{
	if (name == NULL || name[0] == '\0')
		return false;

	char body[64];
	int bodyLen = snprintf(body, sizeof(body), "kanso/init/svcctl/%u",
		(unsigned)getuid());
	if (bodyLen <= 0 || bodyLen >= (int)sizeof(body))
		return false;

	struct sockaddr_un address;
	memset(&address, 0, sizeof(address));
	address.sun_family = AF_UNIX;
	address.sun_path[0] = '\0';
	memcpy(address.sun_path + 1, body, (size_t)bodyLen);
	socklen_t length = (socklen_t)(offsetof(struct sockaddr_un, sun_path)
		+ 1 + bodyLen);

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0)
		return false;
	if (connect(fd, (struct sockaddr*)&address, length) < 0) {
		close(fd);
		fprintf(stderr, "team monitor: RESTART %s: connect failed\n", name);
		return false;
	}

	char line[64];
	int lineLen = snprintf(line, sizeof(line), "RESTART %s\n", name);
	if (lineLen <= 0 || lineLen >= (int)sizeof(line)) {
		close(fd);
		return false;
	}

	size_t sent = 0;
	while (sent < (size_t)lineLen) {
		ssize_t wrote = send(fd, line + sent, (size_t)lineLen - sent,
			MSG_NOSIGNAL);
		if (wrote < 0) {
			if (errno == EINTR)
				continue;
			close(fd);
			return false;
		}
		if (wrote == 0) {
			close(fd);
			return false;
		}
		sent += (size_t)wrote;
	}

	char reply[64];
	size_t used = 0;
	bool gotLine = false;
	while (used + 1 < sizeof(reply)) {
		struct pollfd pfd;
		pfd.fd = fd;
		pfd.events = POLLIN;
		int ready = poll(&pfd, 1, 3000);
		if (ready <= 0)
			break;
		char byte;
		ssize_t n = read(fd, &byte, 1);
		if (n <= 0)
			break;
		if (byte == '\n') {
			reply[used] = '\0';
			gotLine = true;
			break;
		}
		if (byte != '\r')
			reply[used++] = byte;
	}
	close(fd);
	if (!gotLine) {
		fprintf(stderr, "team monitor: RESTART %s: no reply\n", name);
		return false;
	}
	if (strcmp(reply, "OK") != 0) {
		fprintf(stderr, "team monitor: RESTART %s: %s\n", name, reply);
		return false;
	}
	return true;
}


class TeamDescriptionView : public BView {
public:
							TeamDescriptionView();
	virtual					~TeamDescriptionView();

			void			SetItem(TeamListItem* item);
			TeamListItem*	Item() { return fItem; }

private:
			TeamListItem*	fItem;
			IconView*		fIconView;
			BCardLayout*	fLayout;
			BStringView*	fInfoTextView;
			BStringView*	fTeamName;
			BStringView*	fSysComponent;
			BStringView*	fQuitOverdue;
};


TeamDescriptionView::TeamDescriptionView()
	:
	BView("description view", B_WILL_DRAW),
	fItem(NULL)
{
	fTeamName = new BStringView("team name", "");
	fTeamName->SetTruncation(B_TRUNCATE_BEGINNING);
	fTeamName->SetExplicitSize(BSize(StringWidth("x") * 60, B_SIZE_UNSET));
	fSysComponent = new BStringView("system component",
		"(This team is a system component)");
	fQuitOverdue = new BStringView("quit overdue",
		"If the application will not quit you may have to kill it.");
	fQuitOverdue->SetFont(be_bold_font);

	fInfoTextView = new BStringView("info text", "");
	fInfoTextView->SetLowUIColor(B_PANEL_BACKGROUND_COLOR);
	fInfoTextView->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

	fIconView = new IconView();

	BView* teamProperties = new BView("team properties", B_WILL_DRAW);
	teamProperties->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
	BGridLayout* grid = new BGridLayout();
	teamProperties->SetLayout(grid);
	BLayoutBuilder::Grid<>(grid)
		.SetInsets(0)
		.SetSpacing(B_USE_ITEM_SPACING, 0)
		.AddGlue(0, 0)
		.Add(fIconView, 0, 1, 1, 3)
		.AddGlue(1, 0)
		.Add(fTeamName, 1, 2)
		.Add(fSysComponent, 1, 3)
		.Add(fQuitOverdue, 1, 4)
		.AddGlue(0, 5)
		.AddGlue(2, 1);

	fLayout = new BCardLayout();
	SetLayout(fLayout);
	fLayout->AddView(fInfoTextView);
	fLayout->AddView(teamProperties);
	SetItem(NULL);
}


TeamDescriptionView::~TeamDescriptionView()
{
}


void
TeamDescriptionView::SetItem(TeamListItem* item)
{
	fItem = item;
	if (item == NULL) {
		fInfoTextView->SetText("");
		if (fLayout != NULL)
			fLayout->SetVisibleItem((int32)0);
		Invalidate();
		return;
	}

	fTeamName->SetText(item->Path()->Path());
	if (item->IsSystemServer()) {
		if (fSysComponent->IsHidden(fSysComponent))
			fSysComponent->Show();
	} else if (!fSysComponent->IsHidden(fSysComponent)) {
		fSysComponent->Hide();
	}

	if (item->IsRefusingToQuit()) {
		if (fQuitOverdue->IsHidden(fQuitOverdue))
			fQuitOverdue->Show();
	} else if (!fQuitOverdue->IsHidden(fQuitOverdue)) {
		fQuitOverdue->Hide();
	}

	if (item->LargeIcon()->Bits() != NULL)
		fIconView->SetIcon(item->LargeIcon());
	else
		fIconView->SetIcon((const BBitmap*)NULL);

	if (fLayout != NULL)
		fLayout->SetVisibleItem((int32)1);
	Invalidate();
}


TeamMonitorWindow::TeamMonitorWindow()
	:
	BWindow(BRect(0, 0, 420, 100), "Team monitor",
		B_TITLED_WINDOW_LOOK, B_MODAL_ALL_WINDOW_FEEL,
		B_NOT_MINIMIZABLE | B_NOT_ZOOMABLE | B_ASYNCHRONOUS_CONTROLS
			| B_CLOSE_ON_ESCAPE | B_AUTO_UPDATE_SIZE_LIMITS,
		B_ALL_WORKSPACES),
	fQuitting(false),
	fAnnouncedDeskbar(false),
	fAnnouncedTracker(false),
	fDeskbarQuitAt(0),
	fTrackerQuitAt(0),
	fUpdateRunner(NULL),
	fCrashRunner(NULL),
	fListView(NULL),
	fCancelButton(NULL),
	fKillButton(NULL),
	fQuitButton(NULL),
	fRestartDesktopButton(NULL),
	fNotice(NULL),
	fDescriptionView(NULL)
{
	gTeamMonitorWindow = this;

	BGroupLayout* layout = new BGroupLayout(B_VERTICAL);
	float inset = 10;
	layout->SetInsets(inset, inset, inset, inset);
	layout->SetSpacing(inset);
	SetLayout(layout);
	layout->View()->SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

	fNotice = new BStringView("crash notice", "");
	fNotice->SetFont(be_bold_font);

	fListView = new BOutlineListView("teams");
	fListView->SetSelectionMessage(new BMessage(TM_SELECTED_TEAM));
	BScrollView* scrollView = new BScrollView("scroll_teams", fListView,
		0, B_SUPPORTS_LAYOUT, false, true, B_FANCY_BORDER);
	scrollView->SetExplicitMinSize(BSize(B_SIZE_UNSET, 150));

	fKillButton = new BButton("kill", "Kill application",
		new BMessage(TM_KILL_APPLICATION));
	fKillButton->SetEnabled(false);
	fQuitButton = new BButton("quit", "Quit application",
		new BMessage(TM_QUIT_APPLICATION));
	fQuitButton->SetEnabled(false);

	fDescriptionView = new TeamDescriptionView;

	BButton* restartButton = new BButton("restart system", "Restart",
		new BMessage(TM_RESTART));
	BButton* shutDownButton = new BButton("shut down", "Shut down",
		new BMessage(TM_SHUT_DOWN));
	fRestartDesktopButton = new BButton("restart", "Restart the desktop",
		new BMessage(TM_RESTART_DESKTOP));
	BButton* openTerminal = new BButton("terminal", "Open Terminal",
		new BMessage(kMsgLaunchTerminal));
	fCancelButton = new BButton("cancel", "Cancel", new BMessage(TM_CANCEL));
	SetDefaultButton(fCancelButton);

	BGroupLayoutBuilder(layout)
		.Add(fNotice)
		.Add(scrollView, 10)
		.AddGroup(B_HORIZONTAL)
			.SetInsets(0, 0, 0, 0)
			.Add(fKillButton)
			.Add(fQuitButton)
			.AddGlue()
			.End()
		.Add(fDescriptionView)
		.AddGroup(B_HORIZONTAL)
			.SetInsets(0, 0, 0, 0)
			.Add(restartButton)
			.Add(shutDownButton)
			.AddGlue()
			.Add(fRestartDesktopButton)
			.AddGlue(inset)
			.Add(openTerminal)
			.Add(fCancelButton);

	CenterOnScreen();
	fRestartDesktopButton->Hide();
	fNotice->Hide();

	AddShortcut('T', B_COMMAND_KEY | B_OPTION_KEY,
		new BMessage(kMsgLaunchTerminal));
	AddShortcut('W', B_COMMAND_KEY, new BMessage(B_QUIT_REQUESTED));

	gLocalizedNamePreferred
		= BLocaleRoster::Default()->IsFilesystemTranslationPreferred();

	AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY, B_ANY_SOURCE,
		B_KEY_DOWN, filter_key_down));
	if (be_app->Lock()) {
		be_app->AddCommonFilter(new BMessageFilter(B_ANY_DELIVERY,
			B_ANY_SOURCE, B_LOCALE_CHANGED, filter_locale_changed));
		be_app->Unlock();
	}

	// The window stays hidden while its message loop runs. Callers post
	// kMsgCtrlAltDelPressed or a crash check, and those messages wait in
	// the queue until the loop runs. _ShowNow() shows the window.
	Run();
}


TeamMonitorWindow::~TeamMonitorWindow()
{
	delete fUpdateRunner;
	delete fCrashRunner;
	while (fTeamQuitterList.ItemAt(0) != NULL) {
		TeamQuitter* teamQuitter = reinterpret_cast<TeamQuitter*>(
			fTeamQuitterList.RemoveItem((int32)0));
		if (teamQuitter != NULL) {
			status_t status;
			wait_for_thread(teamQuitter->thread, &status);
			delete teamQuitter;
		}
	}
	if (gTeamMonitorWindow == this)
		gTeamMonitorWindow = NULL;
}


void
TeamMonitorWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case SYSTEM_SHUTTING_DOWN:
			fQuitting = true;
			break;

		case kMsgCtrlAltDelPressed:
			_ShowNow();
			break;

		case kMsgUpdate:
			_UpdateList();
			break;

		case kMsgDesktopQuit:
		{
			const char* which = NULL;
			if (message->FindString("which", &which) == B_OK)
				_NoteQuit(which);
			break;
		}

		case kMsgDesktopLaunch:
		{
			const char* which = NULL;
			if (message->FindString("which", &which) == B_OK)
				_NoteLaunch(which);
			break;
		}

		case kMsgCrashCheck:
			_CheckCrash();
			break;

		case B_LOCALE_CHANGED:
			BLocaleRoster::Default()->Refresh();
			gLocalizedNamePreferred
				= BLocaleRoster::Default()->IsFilesystemTranslationPreferred();
			for (int32 i = 0; i < fListView->FullListCountItems(); i++) {
				TeamListItem* item = dynamic_cast<TeamListItem*>(
					fListView->FullListItemAt(i));
				if (item != NULL)
					item->CacheLocalizedName();
			}
			fListView->Invalidate();
			break;

		case kMsgDeselectAll:
			fListView->DeselectAll();
			break;

		case kMsgLaunchTerminal:
			be_roster->Launch(kTerminalSignature);
			PostMessage(B_QUIT_REQUESTED);
			break;

		case TM_RESTART:
			_ShutDown(true);
			break;

		case TM_SHUT_DOWN:
			_ShutDown(false);
			break;

		case TM_KILL_APPLICATION:
		{
			TeamListItem* item = dynamic_cast<TeamListItem*>(
				fListView->FullListItemAt(fListView->FullListCurrentSelection()));
			if (item != NULL) {
				kill_team(item->Team());
				_UpdateList();
			}
			break;
		}

		case TM_QUIT_APPLICATION:
		{
			TeamListItem* item = dynamic_cast<TeamListItem*>(
				fListView->FullListItemAt(fListView->FullListCurrentSelection()));
			if (item != NULL)
				_QuitTeam(item);
			break;
		}

		case kMsgQuitFailed:
			_MarkUnquittable(message);
			break;

		case TM_RESTART_DESKTOP:
			_RestartDesktop();
			break;

		case TM_SELECTED_TEAM:
		{
			int32 selected = fListView->FullListCurrentSelection();
			fKillButton->SetEnabled(selected >= 0);
			TeamListItem* item = dynamic_cast<TeamListItem*>(
				fListView->FullListItemAt(selected));
			fDescriptionView->SetItem(item);
			fQuitButton->SetEnabled(item != NULL && item->IsApplication());
			break;
		}

		case TM_CANCEL:
			PostMessage(B_QUIT_REQUESTED);
			break;

		default:
			BWindow::MessageReceived(message);
			break;
	}
}


void
TeamMonitorWindow::Show()
{
	fListView->MakeFocus();
	BWindow::Show();
}


bool
TeamMonitorWindow::QuitRequested()
{
	if (!fQuitting) {
		_HideNow();
		return false;
	}
	return true;
}


void
TeamMonitorWindow::NoteQuit(const char* which)
{
	if (which == NULL)
		return;
	BMessage message(kMsgDesktopQuit);
	message.AddString("which", which);
	PostMessage(&message);
}


void
TeamMonitorWindow::NoteLaunch(const char* which)
{
	if (which == NULL)
		return;
	BMessage message(kMsgDesktopLaunch);
	message.AddString("which", which);
	PostMessage(&message);
}


void
TeamMonitorWindow::AllowQuit()
{
	fQuitting = true;
}


void
TeamMonitorWindow::_ShowNow()
{
	if (fQuitting)
		return;
	if (IsHidden()) {
		if (fUpdateRunner == NULL) {
			BMessage message(kMsgUpdate);
			fUpdateRunner = new BMessageRunner(BMessenger(this), &message,
				1000000);
		}
		_UpdateList();
		Show();
	}
	Activate(true);
	if (fListView != NULL)
		fListView->MakeFocus();
	InvalidateLayout();
}


void
TeamMonitorWindow::_HideNow()
{
	delete fUpdateRunner;
	fUpdateRunner = NULL;
	if (!IsHidden())
		Hide();
	if (fListView == NULL)
		return;
	fListView->DeselectAll();
	for (int32 i = 0; i < fListView->FullListCountItems(); i++) {
		TeamListItem* item = dynamic_cast<TeamListItem*>(
			fListView->FullListItemAt(i));
		if (item != NULL)
			item->SetRefusingToQuit(false);
	}
}


void
TeamMonitorWindow::_SetNotice(const char* text)
{
	if (fNotice == NULL)
		return;
	if (text == NULL || text[0] == '\0') {
		fNotice->SetText("");
		if (!fNotice->IsHidden())
			fNotice->Hide();
		return;
	}
	fNotice->SetText(text);
	if (fNotice->IsHidden())
		fNotice->Show();
}


void
TeamMonitorWindow::_NoteQuit(const char* which)
{
	if (which == NULL)
		return;
	bigtime_t now = system_time();
	if (strcmp(which, "Deskbar") == 0) {
		if (fDeskbarQuitAt == 0)
			fDeskbarQuitAt = now;
	} else if (strcmp(which, "FileManager") == 0) {
		if (fTrackerQuitAt == 0)
			fTrackerQuitAt = now;
	}
	_ScheduleCrash();
}


void
TeamMonitorWindow::_NoteLaunch(const char* which)
{
	if (which == NULL)
		return;
	if (strcmp(which, "Deskbar") == 0)
		fDeskbarQuitAt = 0;
	else if (strcmp(which, "FileManager") == 0)
		fTrackerQuitAt = 0;
	_RefreshNotice();
	_ScheduleCrash();
}


void
TeamMonitorWindow::_ScheduleCrash()
{
	delete fCrashRunner;
	fCrashRunner = NULL;

	bigtime_t now = system_time();
	bigtime_t due = 0;
	if (fDeskbarQuitAt != 0) {
		bigtime_t at = fDeskbarQuitAt + kCrashWait;
		due = at;
	}
	if (fTrackerQuitAt != 0) {
		bigtime_t at = fTrackerQuitAt + kCrashWait;
		if (due == 0 || at < due)
			due = at;
	}
	if (due == 0)
		return;

	bigtime_t delay = 100000;
	if (due > now)
		delay = due - now;
	BMessage message(kMsgCrashCheck);
	fCrashRunner = new BMessageRunner(BMessenger(this), &message, delay, 1);
}


void
TeamMonitorWindow::_CheckCrash()
{
	delete fCrashRunner;
	fCrashRunner = NULL;
	bigtime_t now = system_time();
	bool deskbar = false;
	bool tracker = false;

	if (fDeskbarQuitAt != 0) {
		if (be_roster->IsRunning(kDeskbarSignature))
			fDeskbarQuitAt = 0;
		else if (now - fDeskbarQuitAt >= kCrashWait)
			deskbar = true;
	}
	if (fTrackerQuitAt != 0) {
		if (be_roster->IsRunning(kTrackerSignature))
			fTrackerQuitAt = 0;
		else if (now - fTrackerQuitAt >= kCrashWait)
			tracker = true;
	}

	if (deskbar || tracker) {
		BString text;
		if (deskbar) {
			text = "Deskbar quit unexpectedly.";
			fAnnouncedDeskbar = true;
			fDeskbarQuitAt = 0;
		}
		if (tracker) {
			if (text.Length() > 0)
				text += " ";
			text += "File Manager quit unexpectedly.";
			fAnnouncedTracker = true;
			fTrackerQuitAt = 0;
		}
		_SetNotice(text.String());
		_ShowNow();
	}
	_ScheduleCrash();
}


void
TeamMonitorWindow::_RefreshNotice()
{
	bool deskbar = fAnnouncedDeskbar
		&& !be_roster->IsRunning(kDeskbarSignature);
	bool tracker = fAnnouncedTracker
		&& !be_roster->IsRunning(kTrackerSignature);
	if (!deskbar)
		fAnnouncedDeskbar = false;
	if (!tracker)
		fAnnouncedTracker = false;
	if (!deskbar && !tracker) {
		_SetNotice(NULL);
		return;
	}

	BString text;
	if (deskbar)
		text = "Deskbar quit unexpectedly.";
	if (tracker) {
		if (text.Length() > 0)
			text += " ";
		text += "File Manager quit unexpectedly.";
	}
	_SetNotice(text.String());
}


void
TeamMonitorWindow::_RestartDesktop()
{
	send_restart("FileManager");
	send_restart("Deskbar");
	_UpdateList();
}


void
TeamMonitorWindow::_ShutDown(bool reboot)
{
	// Ask pid 1 directly, as Deskbar does. The registrar's shutdown walk
	// waits on every program to quit, and this window waits on its reply.
	char error[160];
	error[0] = '\0';
	status_t status = kanso_ask_init(reboot, error, sizeof(error));
	if (status == B_OK)
		return;

	char text[256];
	snprintf(text, sizeof(text), "Could not %s: %s",
		reboot ? "restart" : "power off",
		error[0] != '\0' ? error : strerror(status));
	BAlert* alert = new BAlert("power", text, "OK", NULL, NULL,
		B_WIDTH_AS_USUAL, B_STOP_ALERT);
	alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
	alert->Go(NULL);
}


void
TeamMonitorWindow::_QuitTeam(TeamListItem* item)
{
	if (item == NULL)
		return;

	TeamQuitter* teamQuitter = new TeamQuitter;
	teamQuitter->team = item->Team();
	teamQuitter->window = this;
	teamQuitter->thread = spawn_thread(quit_team_thread, "team quitter",
		B_DISPLAY_PRIORITY, teamQuitter);
	if (teamQuitter->thread < 0) {
		delete teamQuitter;
		return;
	}
	fTeamQuitterList.AddItem(teamQuitter);
	if (resume_thread(teamQuitter->thread) != B_OK) {
		fTeamQuitterList.RemoveItem(teamQuitter);
		delete teamQuitter;
	}
}


void
TeamMonitorWindow::_MarkUnquittable(BMessage* message)
{
	if (message == NULL)
		return;

	int32 reply;
	if (message->FindInt32("error", &reply) != B_OK)
		return;

	TeamQuitter* teamQuitter = NULL;
	if (message->FindPointer("TeamQuitter",
			reinterpret_cast<void**>(&teamQuitter)) != B_OK)
		return;

	for (int32 i = 0; i < fListView->FullListCountItems(); i++) {
		TeamListItem* item = dynamic_cast<TeamListItem*>(
			fListView->FullListItemAt(i));
		if (item != NULL && item->Team() == teamQuitter->team) {
			item->SetRefusingToQuit(true);
			fListView->Select(i);
			fListView->InvalidateItem(i);
			fDescriptionView->SetItem(item);
			break;
		}
	}
	fTeamQuitterList.RemoveItem(teamQuitter);
	delete teamQuitter;
}


bool
TeamMonitorWindow::HandleKeyDown(BMessage* message)
{
	int32 rawChar = 0;
	int32 modifier = 0;
	message->FindInt32("raw_char", &rawChar);
	message->FindInt32("modifiers", &modifier);

	if ((modifier & (B_CONTROL_KEY | B_COMMAND_KEY))
			== (B_CONTROL_KEY | B_COMMAND_KEY))
		return false;

	bool quit = false;
	bool kill = false;
	switch (rawChar) {
		case B_DELETE:
			if ((modifier & B_SHIFT_KEY) != 0)
				kill = true;
			else
				quit = true;
			break;
		case 'q':
		case 'Q':
			quit = true;
			break;
		case 'k':
		case 'K':
			kill = true;
			break;
		default:
			break;
	}

	if (quit) {
		PostMessage(TM_QUIT_APPLICATION);
		return true;
	}
	if (kill) {
		PostMessage(TM_KILL_APPLICATION);
		return true;
	}
	return false;
}


void
TeamMonitorWindow::_UpdateList()
{
	if (fListView == NULL || fDescriptionView == NULL)
		return;

	for (int32 i = 0; i < fListView->FullListCountItems(); i++) {
		TeamListItem* item = dynamic_cast<TeamListItem*>(
			fListView->FullListItemAt(i));
		if (item != NULL)
			item->SetFound(false);
	}

	bool changed = false;
	BList teams;
	be_roster->GetAppList(&teams);
	for (int32 i = 0; i < teams.CountItems(); i++) {
		team_id team = (team_id)(addr_t)teams.ItemAt(i);
		app_info info;
		if (be_roster->GetRunningAppInfo(team, &info) != B_OK)
			continue;

		TeamListItem* item = fItemMap.Get(team);
		if (item != NULL) {
			item->SetFound(true);
			continue;
		}

		item = new TeamListItem(info);
		item->SetFound(true);
		int32 index = item->IsSystemServer()
			? fListView->FullListCountItems() : 0;
		fListView->AddItem(item, index);
		fItemMap.Put(team, item);
		changed = true;
	}

	for (int32 i = fListView->FullListCountItems() - 1; i >= 0; i--) {
		TeamListItem* item = dynamic_cast<TeamListItem*>(
			fListView->FullListItemAt(i));
		if (item == NULL || item->Found())
			continue;
		if (item == fDescriptionView->Item()) {
			fDescriptionView->SetItem(NULL);
			fKillButton->SetEnabled(false);
			fQuitButton->SetEnabled(false);
		}
		fItemMap.Remove(item->Team());
		delete fListView->RemoveItem(i);
		changed = true;
	}

	if (changed)
		fListView->Invalidate();

	bool desktopRunning = be_roster->IsRunning(kTrackerSignature)
		&& be_roster->IsRunning(kDeskbarSignature);
	if (!desktopRunning && fRestartDesktopButton->IsHidden()) {
		fRestartDesktopButton->Show();
		SetDefaultButton(fRestartDesktopButton);
		if (fRestartDesktopButton->Parent() != NULL)
			fRestartDesktopButton->Parent()->Layout(true);
	}
	if (desktopRunning && !fRestartDesktopButton->IsHidden()) {
		fRestartDesktopButton->Hide();
		SetDefaultButton(fCancelButton);
	}
	fRestartDesktopButton->SetEnabled(!desktopRunning);
	_RefreshNotice();
}


void
TeamMonitorNoteRoster(uint32 what, const char* signature)
{
	if (signature == NULL)
		return;

	const char* which = NULL;
	if (strcmp(signature, kDeskbarSignature) == 0)
		which = "Deskbar";
	else if (strcmp(signature, kTrackerSignature) == 0)
		which = "FileManager";
	if (which == NULL)
		return;

	if (gTeamMonitorWindow == NULL)
		new(std::nothrow) TeamMonitorWindow();
	if (gTeamMonitorWindow == NULL)
		return;

	if (what == B_SOME_APP_QUIT)
		gTeamMonitorWindow->NoteQuit(which);
	else if (what == B_SOME_APP_LAUNCHED)
		gTeamMonitorWindow->NoteLaunch(which);
}
