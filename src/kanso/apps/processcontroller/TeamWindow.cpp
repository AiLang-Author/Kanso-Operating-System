/*
 * Copyright 2026, Kanso. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "TeamWindow.h"

#include "PCWorld.h"
#include "Preferences.h"
#include "ProcessController.h"
#include "Utilities.h"

#include <Button.h>
#include <Catalog.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuBar.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <ScrollView.h>
#include <String.h>
#include <StringItem.h>
#include <StringView.h>

#include <scheduler.h>
#include <syscalls.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "ProcessController"


extern bool gInDeskbar;


enum {
	kMaxTeams = 512,
	kMaxThreads = 1024,
	kHeaderApps = -2,
	kHeaderServers = -3,
	kHeaderKernel = -4,
	kGroupApp = 0,
	kGroupServer = 1,
	kGroupKernel = 2,
	kMsgRefresh = 'rfsh',
	kMsgTeamSelected = 'selT',
	kMsgThreadInvoke = 'invH',
	kMsgQuitTeam = 'QtWn',
	kMsgKillTeam = 'KlWn',
	kMsgKillThread = 'KhWn'
};


struct team_row {
	int32		id;
	int32		group;
	bool		haveCpu;
	float		cpu;
	int64		ramKib;
	char		name[48];
	char		label[96];
};


struct thread_row {
	int32		id;
	bool		main;
	bool		haveCpu;
	float		cpu;
	char		name[32];
	char		state[16];
	char		label[80];
};


class IdItem : public BStringItem {
public:
	IdItem(const char* text, int32 id, const char* name, bool header)
		:
		BStringItem(text),
		fId(id)
	{
		SetName(name);
		if (header)
			SetEnabled(false);
	}

	int32 Id() const
	{
		return fId;
	}

	const char* Name() const
	{
		return fName;
	}

	void SetName(const char* name)
	{
		if (name == NULL)
			name = "";
		snprintf(fName, sizeof(fName), "%s", name);
	}

private:
	int32		fId;
	char		fName[48];
};


static int
compare_teams(const void* a, const void* b)
{
	const team_row* left = static_cast<const team_row*>(a);
	const team_row* right = static_cast<const team_row*>(b);
	if (left->group != right->group)
		return left->group < right->group ? -1 : 1;
	return strcasecmp(left->name, right->name);
}


static int
compare_threads(const void* a, const void* b)
{
	const thread_row* left = static_cast<const thread_row*>(a);
	const thread_row* right = static_cast<const thread_row*>(b);
	if (left->main != right->main)
		return left->main ? -1 : 1;
	return strcasecmp(left->name, right->name);
}


// The list font draws a byte that is not printable ASCII as U+FFFD.
static char
label_char(unsigned char c)
{
	if (c >= 0x20 && c <= 0x7e)
		return (char)c;
	return '?';
}


static void
format_team_name(const team_info& info, char* out, size_t outSize)
{
	const char* src = info.args[0] != '\0' ? info.args : info.name;
	const char* slash = strrchr(src, '/');
	const char* base = slash != NULL ? slash + 1 : src;
	// Keep a postgres role ("postgres: checkpointer"). A plain path stops
	// at the first space so "/usr/bin/FileManager" stays "FileManager".
	size_t limit = outSize - 1;
	size_t i = 0;
	bool role = strchr(base, ':') != NULL;
	while (base[i] != '\0' && i < limit) {
		if (!role && base[i] == ' ')
			break;
		out[i] = label_char((unsigned char)base[i]);
		i++;
	}
	out[i] = '\0';
	if (out[0] == '\0') {
		i = 0;
		while (info.name[i] != '\0' && i < limit) {
			out[i] = label_char((unsigned char)info.name[i]);
			i++;
		}
		out[i] = '\0';
	}
	if (out[0] == '\0')
		snprintf(out, outSize, "team");
}


static void
format_pct(bool have, float pct, char* out, size_t outSize)
{
	if (!have)
		snprintf(out, outSize, "--");
	else
		snprintf(out, outSize, "%.1f%%", pct);
}


static void
format_ram(int64 kib, char* out, size_t outSize)
{
	if (kib < 0)
		snprintf(out, outSize, "--");
	else if (kib >= 10240)
		snprintf(out, outSize, "%lld MiB", (long long)(kib / 1024));
	else
		snprintf(out, outSize, "%lld KiB", (long long)kib);
}


static const char*
thread_state_name(thread_state state)
{
	switch (state) {
		case B_THREAD_RUNNING:
			return "running";
		case B_THREAD_READY:
			return "ready";
		case B_THREAD_RECEIVING:
			return "receiving";
		case B_THREAD_ASLEEP:
			return "asleep";
		case B_THREAD_SUSPENDED:
			return "suspended";
		default:
			return "waiting";
	}
}


static int64
vm_rss_kib(team_id team)
{
	char path[64];
	snprintf(path, sizeof(path), "/proc/%d/status", (int)team);
	FILE* file = fopen(path, "r");
	if (file == NULL)
		return -1;
	char line[256];
	int64 kib = -1;
	while (fgets(line, sizeof(line), file) != NULL) {
		if (strncmp(line, "VmRSS:", 6) == 0) {
			kib = strtoll(line + 6, NULL, 10);
			break;
		}
	}
	fclose(file);
	return kib;
}


static int64
kernel_ram_kib()
{
	FILE* file = fopen("/proc/meminfo", "r");
	if (file == NULL)
		return -1;
	char buf[4096];
	size_t n = fread(buf, 1, sizeof(buf) - 1, file);
	fclose(file);
	buf[n] = '\0';

	static const char* keys[] = {
		"SUnreclaim:", "KernelStack:", "PageTables:",
		"VmallocUsed:", "Percpu:", NULL
	};
	int64 sum = 0;
	bool any = false;
	for (int i = 0; keys[i] != NULL; i++) {
		const char* found = strstr(buf, keys[i]);
		if (found == NULL)
			continue;
		sum += strtoll(found + strlen(keys[i]), NULL, 10);
		any = true;
	}
	return any ? sum : -1;
}


// Visible name column. A duplicate id has to fit inside it; %.20s used to
// hide the suffix on a long postgres role.
static const size_t kTeamNameCols = 20;


static void
fit_duplicate_id(team_row* row)
{
	char suffix[16];
	int written = snprintf(suffix, sizeof(suffix), " #%d", (int)row->id);
	if (written <= 0 || (size_t)written >= sizeof(suffix))
		return;
	size_t suffixLen = (size_t)written;
	size_t keep = kTeamNameCols > suffixLen ? kTeamNameCols - suffixLen : 0;
	if (strlen(row->name) > keep)
		row->name[keep] = '\0';
	size_t used = strlen(row->name);
	if (used + suffixLen < sizeof(row->name))
		memcpy(row->name + used, suffix, suffixLen + 1);
}


static void
format_team_label(team_row* row)
{
	char cpuText[16];
	char ramText[16];
	format_pct(row->haveCpu, row->cpu, cpuText, sizeof(cpuText));
	format_ram(row->ramKib, ramText, sizeof(ramText));
	snprintf(row->label, sizeof(row->label), "%-20.20s %6s %8s",
		row->name, cpuText, ramText);
}


static bool
cpu_since(const int32* ids, const bigtime_t* times, int32 count, int32 id,
	bigtime_t nowCpu, bigtime_t wall, float* pct)
{
	if (wall <= 0)
		return false;
	for (int32 i = 0; i < count; i++) {
		if (ids[i] != id)
			continue;
		if (nowCpu < times[i])
			return false;
		float cores = gCPUcount > 0 ? (float)gCPUcount : 1.0f;
		float value = (float)(nowCpu - times[i]) / (float)wall / cores * 100.0f;
		if (value < 0.0f)
			value = 0.0f;
		if (value > 100.0f)
			value = 100.0f;
		*pct = value;
		return true;
	}
	return false;
}


TeamWindow* TeamWindow::sWindow = NULL;


void
TeamWindow::ShowOrActivate()
{
	if (sWindow != NULL) {
		if (sWindow->Lock()) {
			sWindow->Activate(true);
			sWindow->Unlock();
			return;
		}
		sWindow = NULL;
	}

	BRect work = deskbar_work_area();
	float width = 780.0f;
	float height = 520.0f;
	if (work.Width() > 1.0f && width > work.Width() - 8.0f)
		width = work.Width() - 8.0f;
	if (work.Height() > 1.0f && height > work.Height() - 8.0f)
		height = work.Height() - 8.0f;
	if (width < 320.0f)
		width = work.Width() > 1.0f ? work.Width() : 320.0f;
	if (height < 240.0f)
		height = work.Height() > 1.0f ? work.Height() : 240.0f;

	float right = work.Width() > 1.0f ? work.right : 1279.0f;
	float bottom = work.Height() > 1.0f ? work.bottom : 778.0f;
	float left = right - width;
	float top = bottom - height;
	if (work.Width() > 1.0f && left < work.left)
		left = work.left;
	if (work.Height() > 1.0f && top < work.top)
		top = work.top;

	sWindow = new TeamWindow(BRect(left, top, left + width, top + height));
	sWindow->Show();
}


void
TeamWindow::Close()
{
	TeamWindow* window = sWindow;
	if (window == NULL)
		return;

	thread_id thread = window->Thread();
	window->PostMessage(B_QUIT_REQUESTED);
	if (thread < 0 || thread == find_thread(NULL))
		return;

	status_t status;
	wait_for_thread(thread, &status);
}


TeamWindow::TeamWindow(BRect frame)
	:
	BWindow(frame, B_TRANSLATE("Processes"), B_TITLED_WINDOW,
		B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS),
	fTeams(NULL),
	fThreads(NULL),
	fTeamHeading(NULL),
	fThreadHeading(NULL),
	fMemoryLabel(NULL),
	fPowerItem(NULL),
	fLiveItem(NULL),
	fCpuItems(NULL),
	fRunner(NULL),
	fLocalTeam(-1),
	fThreadsTeam(-1),
	fUpdating(false),
	fLastWall(0),
	fWall(0),
	fTeamCpuCount(0),
	fThreadCpuCount(0)
{
	memset(fTeamCpuId, 0, sizeof(fTeamCpuId));
	memset(fTeamCpuTime, 0, sizeof(fTeamCpuTime));
	memset(fThreadCpuId, 0, sizeof(fThreadCpuId));
	memset(fThreadCpuTime, 0, sizeof(fThreadCpuTime));
	thread_info self;
	if (get_thread_info(find_thread(NULL), &self) == B_OK)
		fLocalTeam = self.team;

	BMenu* appMenu = new BMenu(B_TRANSLATE("Application"));
	BMenuItem* item = new BMenuItem(B_TRANSLATE("New Terminal"),
		new BMessage('Term'));
	if (gPCView != NULL)
		item->SetTarget(gPCView);
	appMenu->AddItem(item);
	item = new BMenuItem(B_TRANSLATE("About ProcessController"),
		new BMessage(B_ABOUT_REQUESTED));
	if (gPCView != NULL)
		item->SetTarget(gPCView);
	appMenu->AddItem(item);
	appMenu->AddSeparatorItem();
	item = new BMenuItem(B_TRANSLATE("Close"),
		new BMessage(B_QUIT_REQUESTED), 'W');
	item->SetTarget(this);
	appMenu->AddItem(item);

	BMenu* cpuMenu = new BMenu(B_TRANSLATE("CPU"));
	if (gCPUcount > 1) {
		fCpuItems = new BMenuItem*[gCPUcount];
		for (uint32 i = 0; i < gCPUcount; i++) {
			BString name;
			name.SetToFormat(B_TRANSLATE("Processor %d"), (int)(i + 1));
			BMessage* message = new BMessage('CPU ');
			message->AddInt32("cpu", (int32)i);
			fCpuItems[i] = new BMenuItem(name.String(), message);
			fCpuItems[i]->SetMarked(_kern_cpu_enabled((int32)i));
			if (gPCView != NULL)
				fCpuItems[i]->SetTarget(gPCView);
			cpuMenu->AddItem(fCpuItems[i]);
		}
		cpuMenu->AddSeparatorItem();
	}
	fPowerItem = new BMenuItem(B_TRANSLATE("Power saving"),
		new BMessage('Schd'));
	fPowerItem->SetTarget(this);
	fPowerItem->SetMarked(get_scheduler_mode() == SCHEDULER_MODE_POWER_SAVING);
	cpuMenu->AddItem(fPowerItem);

	BMenu* deskbarMenu = new BMenu(B_TRANSLATE("Deskbar"));
	fLiveItem = new BMenuItem(B_TRANSLATE("Live in the Deskbar"),
		new BMessage('AlDb'));
	fLiveItem->SetTarget(this);
	fLiveItem->SetMarked(gInDeskbar);
	deskbarMenu->AddItem(fLiveItem);

	BMenuBar* menuBar = new BMenuBar("menu");
	menuBar->AddItem(appMenu);
	menuBar->AddItem(cpuMenu);
	menuBar->AddItem(deskbarMenu);

	fTeamHeading = new BStringView("teamHeading",
		"Name                 CPU      RAM");
	fThreadHeading = new BStringView("threadHeading",
		"Thread               CPU  state");
	fTeamHeading->SetFont(be_fixed_font);
	fThreadHeading->SetFont(be_fixed_font);

	fTeams = new BListView("teams", B_SINGLE_SELECTION_LIST);
	fTeams->SetSelectionMessage(new BMessage(kMsgTeamSelected));
	fTeams->SetFont(be_fixed_font);
	BScrollView* teamScroll = new BScrollView("teamScroll", fTeams, 0, false,
		true);

	fThreads = new BListView("threads", B_SINGLE_SELECTION_LIST);
	fThreads->SetInvocationMessage(new BMessage(kMsgThreadInvoke));
	fThreads->SetFont(be_fixed_font);
	BScrollView* threadScroll = new BScrollView("threadScroll", fThreads, 0,
		false, true);
	teamScroll->SetExplicitMinSize(BSize(280, 180));
	threadScroll->SetExplicitMinSize(BSize(280, 180));

	BButton* quitButton = new BButton("quit", B_TRANSLATE("Quit"),
		new BMessage(kMsgQuitTeam));
	BButton* killTeamButton = new BButton("killTeam", B_TRANSLATE("Kill team"),
		new BMessage(kMsgKillTeam));
	BButton* killThreadButton = new BButton("killThread",
		B_TRANSLATE("Kill thread"), new BMessage(kMsgKillThread));

	fMemoryLabel = new BStringView("memory", B_TRANSLATE("Memory"));

	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.Add(menuBar)
		.AddGroup(B_HORIZONTAL, 8)
			.SetInsets(10, 8, 10, 2)
			.Add(fTeamHeading)
			.Add(fThreadHeading)
		.End()
		.AddGroup(B_HORIZONTAL, 8)
			.SetInsets(10, 0, 10, 0)
			.Add(teamScroll, 1.0f)
			.Add(threadScroll, 1.0f)
		.End()
		.AddGroup(B_HORIZONTAL, 8)
			.SetInsets(10, 8, 10, 4)
			.AddGlue()
			.Add(quitButton)
			.Add(killTeamButton)
			.Add(killThreadButton)
		.End()
		.AddGroup(B_HORIZONTAL, 0)
			.SetInsets(10, 0, 10, 8)
			.Add(fMemoryLabel)
		.End();

	SetSizeLimits(680, 4096, 300, 4096);
	AddShortcut(B_ESCAPE, 0, new BMessage(B_QUIT_REQUESTED));

	BMessage refresh(kMsgRefresh);
	fRunner = new BMessageRunner(BMessenger(this), &refresh, 1000000);
	PostMessage(kMsgRefresh);
}


TeamWindow::~TeamWindow()
{
	delete fRunner;
	fRunner = NULL;
	_Empty(fTeams);
	_Empty(fThreads);
	delete[] fCpuItems;
	if (sWindow == this)
		sWindow = NULL;
}


bool
TeamWindow::QuitRequested()
{
	delete fRunner;
	fRunner = NULL;
	return true;
}


void
TeamWindow::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case kMsgRefresh:
			_Refresh();
			break;

		case kMsgTeamSelected:
			if (fUpdating)
				break;
			if (_SelectedId(fTeams) < 0) {
				fUpdating = true;
				_Reselect(fThreadsTeam);
				fUpdating = false;
				break;
			}
			_RefreshThreads(true);
			break;

		case kMsgQuitTeam:
			_PostView('QtTm', "team", _SelectedId(fTeams));
			break;

		case kMsgKillTeam:
			_PostView('KlTm', "team", _SelectedId(fTeams));
			break;

		case kMsgKillThread:
		case kMsgThreadInvoke:
			_PostView('KlTh', "thread", _SelectedId(fThreads));
			break;

		case 'Schd':
		{
			int32 next = get_scheduler_mode() == SCHEDULER_MODE_POWER_SAVING
				? SCHEDULER_MODE_LOW_LATENCY
				: SCHEDULER_MODE_POWER_SAVING;
			set_scheduler_mode(next);
			Preferences preferences(kPreferencesFileName);
			preferences.SaveInt32(get_scheduler_mode(), "scheduler_mode");
			if (fPowerItem != NULL) {
				fPowerItem->SetMarked(
					get_scheduler_mode() == SCHEDULER_MODE_POWER_SAVING);
			}
			break;
		}

		case 'AlDb':
			if (fLiveItem != NULL)
				fLiveItem->SetMarked(!fLiveItem->IsMarked());
			_PostView('AlDb', NULL, 0);
			break;

		default:
			BWindow::MessageReceived(message);
			break;
	}
}


void
TeamWindow::_Refresh()
{
	if (fUpdating)
		return;
	fUpdating = true;
	bigtime_t now = system_time();
	fWall = fLastWall == 0 ? 0 : now - fLastWall;
	_RefreshTeams();
	_RefreshThreads(false);
	_UpdateStatus();
	_UpdateCpuMarks();
	fLastWall = now;
	fUpdating = false;
}


void
TeamWindow::_RefreshTeams()
{
	int64 kernelRam = kernel_ram_kib();
	team_row* rows = new team_row[kMaxTeams];
	memset(rows, 0, sizeof(team_row) * kMaxTeams);
	int32 nextId[kMaxTeams];
	bigtime_t nextTime[kMaxTeams];
	int32 nextCount = 0;
	int32 count = 0;
	int32 cookie = 0;
	team_info info;
	while (count < kMaxTeams && get_next_team_info(&cookie, &info) == B_OK) {
		team_row* row = &rows[count];
		row->id = info.team;
		if (info.team == B_SYSTEM_TEAM)
			row->group = kGroupKernel;
		else if (team_is_system(info))
			row->group = kGroupServer;
		else
			row->group = kGroupApp;
		format_team_name(info, row->name, sizeof(row->name));

		team_usage_info usage;
		bigtime_t cpu = 0;
		if (get_team_usage_info(info.team, B_TEAM_USAGE_SELF, &usage) == B_OK)
			cpu = usage.user_time + usage.kernel_time;
		row->haveCpu = cpu_since(fTeamCpuId, fTeamCpuTime, fTeamCpuCount,
			info.team, cpu, fWall, &row->cpu);
		if (nextCount < kMaxTeams) {
			nextId[nextCount] = info.team;
			nextTime[nextCount] = cpu;
			nextCount++;
		}

		if (info.team == B_SYSTEM_TEAM)
			row->ramKib = kernelRam;
		else
			row->ramKib = vm_rss_kib(info.team);
		count++;
	}
	memcpy(fTeamCpuId, nextId, sizeof(int32) * nextCount);
	memcpy(fTeamCpuTime, nextTime, sizeof(bigtime_t) * nextCount);
	fTeamCpuCount = nextCount;

	if (count > 1)
		qsort(rows, count, sizeof(team_row), compare_teams);

	// Identical basenames (two "init" teams) each gain a team id.
	bool duplicate[kMaxTeams];
	memset(duplicate, 0, sizeof(duplicate));
	for (int32 i = 0; i < count; i++) {
		for (int32 j = i + 1; j < count; j++) {
			if (strcmp(rows[i].name, rows[j].name) == 0)
				duplicate[i] = duplicate[j] = true;
		}
	}
	// Every row needs a label. Formatting only the duplicates left label[]
	// uninitialized, and the list drew those bytes as replacement glyphs.
	for (int32 i = 0; i < count; i++) {
		if (duplicate[i])
			fit_duplicate_id(&rows[i]);
		format_team_label(&rows[i]);
	}

	int32 ids[kMaxTeams + 3];
	int32 idCount = 0;
	int32 lastGroup = -1;
	for (int32 i = 0; i < count; i++) {
		if (rows[i].group != lastGroup) {
			int32 header = kHeaderApps;
			if (rows[i].group == kGroupServer)
				header = kHeaderServers;
			else if (rows[i].group == kGroupKernel)
				header = kHeaderKernel;
			ids[idCount++] = header;
			lastGroup = rows[i].group;
		}
		ids[idCount++] = rows[i].id;
	}

	if (_IdsMatch(fTeams, ids, idCount)) {
		int32 row = 0;
		for (int32 i = 0; i < idCount; i++) {
			IdItem* item = dynamic_cast<IdItem*>(fTeams->ItemAt(i));
			if (item == NULL || item->Id() < 0)
				continue;
			if (row < count) {
				if (strcmp(item->Name(), rows[row].name) != 0)
					item->SetName(rows[row].name);
				const char* current = item->Text();
				if (current == NULL
					|| strcmp(current, rows[row].label) != 0) {
					item->SetText(rows[row].label);
					fTeams->InvalidateItem(i);
				}
			}
			row++;
		}
		delete[] rows;
		_UpdateThreadHeading();
		return;
	}

	int32 selected = _SelectedId(fTeams);
	_Empty(fTeams);
	int32 row = 0;
	int32 selectIndex = -1;
	int32 firstApp = -1;
	for (int32 i = 0; i < idCount; i++) {
		if (ids[i] < 0) {
			const char* title = "Running applications";
			if (ids[i] == kHeaderServers)
				title = "Servers";
			else if (ids[i] == kHeaderKernel)
				title = "Kernel";
			fTeams->AddItem(new IdItem(title, ids[i], "", true));
			continue;
		}
		fTeams->AddItem(new IdItem(rows[row].label, rows[row].id,
			rows[row].name, false));
		if (firstApp < 0 && rows[row].group == kGroupApp)
			firstApp = fTeams->CountItems() - 1;
		if (rows[row].id == selected)
			selectIndex = fTeams->CountItems() - 1;
		row++;
	}
	delete[] rows;

	if (selectIndex < 0)
		selectIndex = firstApp;
	if (selectIndex < 0) {
		for (int32 i = 0; i < fTeams->CountItems(); i++) {
			IdItem* item = dynamic_cast<IdItem*>(fTeams->ItemAt(i));
			if (item != NULL && item->Id() >= 0) {
				selectIndex = i;
				break;
			}
		}
	}
	if (selectIndex >= 0)
		fTeams->Select(selectIndex);
	_UpdateThreadHeading();
}


void
TeamWindow::_RefreshThreads(bool allowLocal)
{
	int32 team = _SelectedId(fTeams);
	if (team < 0) {
		if (fThreads->CountItems() > 0)
			_Empty(fThreads);
		fThreadsTeam = -1;
		_UpdateThreadHeading();
		return;
	}

	// Enumerating this team's threads adopts every port listener. Do that
	// when the user selects Deskbar, not on the one-second refresh.
	if (!allowLocal && team == fLocalTeam && fThreadsTeam == team)
		return;

	if (fThreadsTeam != team)
		fThreadCpuCount = 0;

	team_info teamInfo;
	if (get_team_info(team, &teamInfo) != B_OK) {
		_Empty(fThreads);
		fThreadsTeam = -1;
		_UpdateThreadHeading();
		return;
	}

	const bool kernel = team == B_SYSTEM_TEAM;
	thread_row* rows = new thread_row[kMaxThreads];
	int32 nextId[kMaxThreads];
	bigtime_t nextTime[kMaxThreads];
	int32 nextCount = 0;
	int32 count = 0;
	int32 cookie = 0;
	thread_info info;
	while (count < kMaxThreads
		&& get_next_thread_info(team, &cookie, &info) == B_OK) {
		thread_row* row = &rows[count];
		row->id = info.thread;
		row->main = !kernel && info.thread == team;
		if (row->main) {
			snprintf(row->name, sizeof(row->name), "main");
		} else if (!kernel && info.name[0] != '\0'
			&& strcmp(info.name, teamInfo.name) == 0) {
			// comm is the process name. Repeating it hides the thread.
			snprintf(row->name, sizeof(row->name), "thread %d",
				(int)info.thread);
		} else if (info.name[0] == '\0') {
			snprintf(row->name, sizeof(row->name), "thread %d",
				(int)info.thread);
		} else {
			snprintf(row->name, sizeof(row->name), "%s", info.name);
		}
		snprintf(row->state, sizeof(row->state), "%s",
			thread_state_name(info.state));

		bigtime_t cpu = info.user_time + info.kernel_time;
		row->haveCpu = cpu_since(fThreadCpuId, fThreadCpuTime, fThreadCpuCount,
			info.thread, cpu, fWall, &row->cpu);
		if (nextCount < kMaxThreads) {
			nextId[nextCount] = info.thread;
			nextTime[nextCount] = cpu;
			nextCount++;
		}
		count++;
	}
	memcpy(fThreadCpuId, nextId, sizeof(int32) * nextCount);
	memcpy(fThreadCpuTime, nextTime, sizeof(bigtime_t) * nextCount);
	fThreadCpuCount = nextCount;

	if (count > 1)
		qsort(rows, count, sizeof(thread_row), compare_threads);
	for (int32 i = 0; i < count; i++) {
		char cpuText[16];
		format_pct(rows[i].haveCpu, rows[i].cpu, cpuText, sizeof(cpuText));
		snprintf(rows[i].label, sizeof(rows[i].label), "%-20.20s %6s  %s",
			rows[i].name, cpuText, rows[i].state);
	}

	int32 ids[kMaxThreads];
	for (int32 i = 0; i < count; i++)
		ids[i] = rows[i].id;

	fThreadsTeam = team;
	_UpdateThreadHeading();
	if (_IdsMatch(fThreads, ids, count)) {
		for (int32 i = 0; i < count; i++) {
			IdItem* item = dynamic_cast<IdItem*>(fThreads->ItemAt(i));
			if (item != NULL && strcmp(item->Text(), rows[i].label) != 0) {
				item->SetText(rows[i].label);
				fThreads->InvalidateItem(i);
			}
		}
		delete[] rows;
		return;
	}

	int32 selected = _SelectedId(fThreads);
	_Empty(fThreads);
	int32 selectIndex = -1;
	for (int32 i = 0; i < count; i++) {
		fThreads->AddItem(new IdItem(rows[i].label, rows[i].id, rows[i].name,
			false));
		if (rows[i].id == selected)
			selectIndex = i;
	}
	delete[] rows;
	if (selectIndex >= 0)
		fThreads->Select(selectIndex);
}


void
TeamWindow::_UpdateStatus()
{
	if (fMemoryLabel == NULL)
		return;

	system_info info;
	if (get_system_info(&info) != B_OK)
		return;

	unsigned long long used = (unsigned long long)info.used_pages
		* (B_PAGE_SIZE / 1024) / 1024;
	unsigned long long total = (unsigned long long)info.max_pages
		* (B_PAGE_SIZE / 1024) / 1024;
	BString text;
	text.SetToFormat(B_TRANSLATE("Memory: %llu / %llu MiB"), used, total);
	fMemoryLabel->SetText(text.String());
}


void
TeamWindow::_UpdateCpuMarks()
{
	if (fCpuItems != NULL) {
		for (uint32 i = 0; i < gCPUcount; i++)
			fCpuItems[i]->SetMarked(_kern_cpu_enabled((int32)i));
	}
	if (fPowerItem != NULL) {
		fPowerItem->SetMarked(
			get_scheduler_mode() == SCHEDULER_MODE_POWER_SAVING);
	}
}


int32
TeamWindow::_SelectedId(BListView* list) const
{
	if (list == NULL)
		return -1;
	int32 index = list->CurrentSelection();
	if (index < 0)
		return -1;
	IdItem* item = dynamic_cast<IdItem*>(list->ItemAt(index));
	if (item == NULL || item->Id() < 0)
		return -1;
	return item->Id();
}


void
TeamWindow::_Reselect(int32 id)
{
	if (fTeams == NULL || id < 0)
		return;
	for (int32 i = 0; i < fTeams->CountItems(); i++) {
		IdItem* item = dynamic_cast<IdItem*>(fTeams->ItemAt(i));
		if (item != NULL && item->Id() == id) {
			fTeams->Select(i);
			return;
		}
	}
}


void
TeamWindow::_UpdateThreadHeading()
{
	if (fThreadHeading == NULL)
		return;
	const char* name = "Threads";
	int32 index = fTeams != NULL ? fTeams->CurrentSelection() : -1;
	if (index >= 0) {
		IdItem* item = dynamic_cast<IdItem*>(fTeams->ItemAt(index));
		if (item != NULL && item->Name()[0] != '\0')
			name = item->Name();
	}
	char text[80];
	snprintf(text, sizeof(text), "%-20.20s %6s  %s", name, "CPU", "state");
	fThreadHeading->SetText(text);
}


void
TeamWindow::_Empty(BListView* list)
{
	if (list == NULL)
		return;
	while (BListItem* item = list->RemoveItem((int32)0))
		delete item;
}


void
TeamWindow::_PostView(uint32 what, const char* field, int32 value)
{
	if (what != 'AlDb' && value < 0)
		return;
	if (gPCView == NULL || gPCView->Looper() == NULL)
		return;

	BMessage message(what);
	if (field != NULL)
		message.AddInt32(field, value);
	gPCView->Looper()->PostMessage(&message, gPCView);
}


bool
TeamWindow::_IdsMatch(BListView* list, const int32* ids, int32 count) const
{
	if (list == NULL || list->CountItems() != count)
		return false;
	for (int32 i = 0; i < count; i++) {
		IdItem* item = dynamic_cast<IdItem*>(list->ItemAt(i));
		if (item == NULL || item->Id() != ids[i])
			return false;
	}
	return true;
}
