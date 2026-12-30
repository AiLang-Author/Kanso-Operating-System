/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "MainWindow.h"
#include "FormatUtils.h"

#include <Alert.h>
#include <Application.h>
#include <Directory.h>
#include <File.h>
#include <FindDirectory.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <MenuItem.h>
#include <Messenger.h>
#include <Path.h>

#include <algorithm>
#include <cstdio>

static const uint32 MSG_NAV_SELECT = 'mNAV';
static const uint32 MSG_REFRESH_NOW = 'mREF';
static const uint32 MSG_SNAPSHOT_READY = 'mSNP';
static const uint32 MSG_MENU_THEME = 'sTHM';
static const uint32 MSG_MENU_GLOW = 'sGLW';
static const uint32 MSG_MENU_INTERVAL = 'sINT';
static const uint32 MSG_ABOUT = 'mABT';

namespace {

const char* kSectionNames[] = {
	"Summary",
	"Performance",
	"Processes",
	"System Info",
	"Disk Space",
	"Services",
	"Settings"
};
const int32 kSectionCount = 7;
// Another program can change the power profile too.
const bigtime_t kPowerCheckInterval = 5000000;

} // namespace

class SidebarNavView : public BView {
public:
	explicit SidebarNavView(BHandler* target)
		:
		BView("sidebar_nav", B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE),
		fTarget(target)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void SetPalette(const ThemePalette* palette)
	{
		fPalette = palette;
		Invalidate();
	}

	void SetSelected(int32 idx)
	{
		fSelected = std::clamp<int32>(idx, 0, kSectionCount - 1);
		Invalidate();
	}

	BSize MinSize() override { return BSize(155, 300); }
	BSize PreferredSize() override { return BSize(175, 500); }

	void MouseDown(BPoint where) override
	{
		float yStart = 12.0f;
		float rowH = 34.0f;
		int32 idx = static_cast<int32>((where.y - yStart) / rowH);
		if (idx >= 0 && idx < kSectionCount) {
			fSelected = idx;
			Invalidate();
			BMessage msg(MSG_NAV_SELECT);
			msg.AddInt32("index", idx);
			if (fTarget && fTarget->Looper())
				fTarget->Looper()->PostMessage(&msg, fTarget);
		}
	}

	void Draw(BRect /*updateRect*/) override
	{
		if (!fPalette)
			return;
		BRect b = Bounds();
		SetHighColor(fPalette->sidebarBg);
		FillRect(b);

		SetHighColor(fPalette->cardBorder);
		StrokeLine(BPoint(b.right, b.top), BPoint(b.right, b.bottom));

		BFont font(be_plain_font);
		font.SetSize(12.5f);
		BFont bold(be_bold_font);
		bold.SetSize(12.5f);

		float yStart = 12.0f;
		float rowH = 34.0f;
		for (int32 i = 0; i < kSectionCount; ++i) {
			BRect row(b.left + 8.0f, yStart + i * rowH, b.right - 8.0f, yStart + (i + 1) * rowH - 4.0f);
			if (i == fSelected) {
				SetHighColor(fPalette->selectionBg);
				FillRoundRect(row, 4.0f, 4.0f);
				SetHighColor(fPalette->cpuColor);
				FillRect(BRect(row.left, row.top + 4.0f, row.left + 3.0f, row.bottom - 4.0f));
				SetFont(&bold);
				SetHighColor(fPalette->selectionText);
			} else {
				SetFont(&font);
				SetHighColor(fPalette->textPrimary);
			}
			DrawString(kSectionNames[i], BPoint(row.left + 12.0f, row.top + 20.0f));
		}

		// Bottom wordmark
		BFont brand(be_bold_font);
		brand.SetSize(14.0f);
		SetFont(&brand);
		SetHighColor(fPalette->cpuColor);
		DrawString("KansoTask", BPoint(b.left + 16.0f, b.bottom - 14.0f));
	}

private:
	BHandler* fTarget;
	const ThemePalette* fPalette = nullptr;
	int32 fSelected = 0;
};

MainWindow::MainWindow(BRect frame, ThemeId themeId, bool glow, int32 intervalMs)
	:
	BWindow(frame, "KansoTask", B_TITLED_WINDOW, B_ASYNCHRONOUS_CONTROLS | B_AUTO_UPDATE_SIZE_LIMITS),
	fThemeId(themeId),
	fGlow(glow),
	fIntervalMs(intervalMs)
{
	SetSizeLimits(780, 4096, 520, 4096);

	fMenuBar = new BMenuBar("menu_bar");
	auto* fileMenu = new BMenu("File");
	fileMenu->AddItem(new BMenuItem("Refresh Now", new BMessage(MSG_REFRESH_NOW), 'R'));
	fileMenu->AddSeparatorItem();
	fileMenu->AddItem(new BMenuItem("Close Window", new BMessage(B_QUIT_REQUESTED), 'W'));
	fileMenu->AddItem(new BMenuItem("Quit", new BMessage(B_QUIT_REQUESTED), 'Q'));
	fMenuBar->AddItem(fileMenu);

	auto* viewMenu = new BMenu("View");
	for (int32 i = 0; i < kSectionCount; ++i) {
		auto* msg = new BMessage(MSG_NAV_SELECT);
		msg->AddInt32("index", i);
		viewMenu->AddItem(new BMenuItem(kSectionNames[i], msg, '1' + i));
	}
	fMenuBar->AddItem(viewMenu);

	fThemeMenu = new BMenu("Theme");
	for (int i = 0; i < kThemeCount; ++i) {
		auto* msg = new BMessage(MSG_MENU_THEME);
		msg->AddInt32("theme", i);
		fThemeMenu->AddItem(new BMenuItem(ThemeName(static_cast<ThemeId>(i)), msg));
	}
	fThemeMenu->AddSeparatorItem();
	fThemeMenu->AddItem(new BMenuItem("Phosphor Glow", new BMessage(MSG_MENU_GLOW)));
	fMenuBar->AddItem(fThemeMenu);

	auto* helpMenu = new BMenu("Help");
	helpMenu->AddItem(new BMenuItem("About KansoTask...", new BMessage(MSG_ABOUT)));
	fMenuBar->AddItem(helpMenu);

	fSidebar = new SidebarNavView(this);

	fHeaderTitle = new BStringView("header_title", "Summary");
	BFont hdrFont(be_bold_font);
	hdrFont.SetSize(18.0f);
	fHeaderTitle->SetFont(&hdrFont);

	fCards = new BCardLayout();
	fCardContainer = new BView("card_container", B_WILL_DRAW);
	fCardContainer->SetLayout(fCards);
	fCardContainer->SetViewColor(B_TRANSPARENT_COLOR);

	fSummaryView = new SummaryView();
	fPerformanceView = new PerformanceView();
	fProcessesView = new ProcessesView();
	fSystemInfoView = new SystemInfoView();
	fDiskSpaceView = new DiskSpaceView();
	fServicesView = new ServicesView();
	fSettingsView = new SettingsView(this);

	fCards->AddView(fSummaryView);
	fCards->AddView(fPerformanceView);
	fCards->AddView(fProcessesView);
	fCards->AddView(fSystemInfoView);
	fCards->AddView(fDiskSpaceView);
	fCards->AddView(fServicesView);
	fCards->AddView(fSettingsView);

	fStatusLabel = new BStringView("status_label", "Starting telemetry collector...");
	BFont stFont(be_plain_font);
	stFont.SetSize(10.5f);
	fStatusLabel->SetFont(&stFont);

	fContent = new BGroupView(B_VERTICAL, 0);
	BLayoutBuilder::Group<>(this, B_VERTICAL, 0)
		.Add(fMenuBar)
		.AddGroup(B_HORIZONTAL, 0, 1.0f)
			.Add(fSidebar, 0.0f)
			.AddGroup(fContent, 1.0f)
				.AddGroup(B_HORIZONTAL, 8)
					.SetInsets(12, 8, 12, 2)
					.Add(fHeaderTitle)
					.AddGlue()
				.End()
				.Add(fCardContainer, 1.0f)
				.AddGroup(B_HORIZONTAL, 8)
					.SetInsets(12, 3, 12, 5)
					.Add(fStatusLabel)
					.AddGlue()
				.End()
			.End()
		.End()
		.End();

	ApplyTheme(fThemeId, fGlow);
	SelectSection(0);

	fWakeSem = create_sem(0, "kansotask_wake");
	fCollectorThread = spawn_thread(CollectorThreadEntry, "kansotask_collector",
		B_NORMAL_PRIORITY, this);
	if (fCollectorThread >= 0)
		resume_thread(fCollectorThread);
}

MainWindow::~MainWindow()
{
	fStopping = true;
	if (fWakeSem >= 0)
		delete_sem(fWakeSem);
	if (fCollectorThread >= 0) {
		status_t exitCode = 0;
		wait_for_thread(fCollectorThread, &exitCode);
	}
}

bool MainWindow::QuitRequested()
{
	SaveSettings();
	be_app->PostMessage(B_QUIT_REQUESTED);
	return true;
}

void MainWindow::SaveSettings()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path) != B_OK)
		return;
	create_directory(path.Path(), 0755);
	path.Append("KansoTask_settings");

	BMessage msg;
	msg.AddRect("frame", Frame());
	msg.AddInt32("theme", static_cast<int32>(fThemeId));
	msg.AddBool("glow", fGlow);
	msg.AddInt32("interval_ms", fIntervalMs);

	BFile file(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (file.InitCheck() == B_OK)
		msg.Flatten(&file);
}

int32 MainWindow::CollectorThreadEntry(void* data)
{
	static_cast<MainWindow*>(data)->CollectorLoop();
	return 0;
}

void MainWindow::CollectorLoop()
{
	BMessenger target(this);
	PowerState power;
	bigtime_t nextPowerCheck = 0;
	while (!fStopping) {
		std::string request;
		{
			std::lock_guard<std::mutex> guard(fPowerLock);
			request.swap(fPowerRequest);
		}
		if (!request.empty() || system_time() >= nextPowerCheck) {
			power = AskPowerService(request.empty() ? "get" : request);
			nextPowerCheck = system_time() + kPowerCheckInterval;
		}

		auto* snap = new SystemSnapshot(fCollector.Collect());
		snap->power = power;
		BMessage msg(MSG_SNAPSHOT_READY);
		msg.AddPointer("snapshot", snap);
		if (target.SendMessage(&msg) != B_OK) {
			delete snap;
		}
		bigtime_t timeoutUs = static_cast<bigtime_t>(fIntervalMs) * 1000LL;
		acquire_sem_etc(fWakeSem, 1, B_RELATIVE_TIMEOUT, timeoutUs);
	}
}

void MainWindow::SelectSection(int32 index)
{
	fSelectedSection = std::clamp<int32>(index, 0, kSectionCount - 1);
	fSidebar->SetSelected(fSelectedSection);
	fHeaderTitle->SetText(kSectionNames[fSelectedSection]);
	fCards->SetVisibleItem(fSelectedSection);
}

void MainWindow::UpdateThemeMenuMarks()
{
	for (int32 i = 0; i < kThemeCount; ++i) {
		if (auto* item = fThemeMenu->ItemAt(i))
			item->SetMarked(i == static_cast<int32>(fThemeId));
	}
	if (auto* glowItem = fThemeMenu->ItemAt(kThemeCount + 1))
		glowItem->SetMarked(fGlow);
}

void MainWindow::ApplyTheme(ThemeId id, bool glow)
{
	fThemeId = id;
	fGlow = glow;
	fPalette = &GetThemePalette(fThemeId, fGlow);

	fSidebar->SetPalette(fPalette);
	fSummaryView->SetPalette(fPalette);
	fPerformanceView->SetPalette(fPalette);
	fProcessesView->SetPalette(fPalette);
	fSystemInfoView->SetPalette(fPalette);
	fDiskSpaceView->SetPalette(fPalette);
	fServicesView->SetPalette(fPalette);
	fSettingsView->SetPalette(fPalette);
	fSettingsView->SyncState(fThemeId, fGlow, fIntervalMs);

	fContent->SetViewColor(fPalette->windowBg);
	fContent->Invalidate();
	fCardContainer->SetViewColor(fPalette->windowBg);
	fCardContainer->Invalidate();
	fHeaderTitle->SetViewColor(fPalette->windowBg);
	fHeaderTitle->SetLowColor(fPalette->windowBg);
	fHeaderTitle->SetHighColor(fPalette->textPrimary);
	fHeaderTitle->Invalidate();

	fStatusLabel->SetViewColor(fPalette->windowBg);
	fStatusLabel->SetLowColor(fPalette->windowBg);
	fStatusLabel->SetHighColor(fPalette->textSecondary);
	fStatusLabel->Invalidate();

	UpdateThemeMenuMarks();
}

void MainWindow::MessageReceived(BMessage* msg)
{
	switch (msg->what) {
		case MSG_NAV_SELECT: {
			int32 idx = 0;
			if (msg->FindInt32("index", &idx) == B_OK)
				SelectSection(idx);
			break;
		}

		case MSG_REFRESH_NOW:
			if (fWakeSem >= 0)
				release_sem(fWakeSem);
			break;

		case MSG_SNAPSHOT_READY: {
			void* ptr = nullptr;
			if (msg->FindPointer("snapshot", &ptr) == B_OK && ptr != nullptr) {
				SystemSnapshot* snap = static_cast<SystemSnapshot*>(ptr);
				fSummaryView->UpdateSnapshot(*snap);
				fPerformanceView->UpdateSnapshot(*snap);
				fProcessesView->UpdateSnapshot(*snap);
				fSystemInfoView->UpdateSnapshot(*snap);
				fDiskSpaceView->UpdateSnapshot(*snap);
				fServicesView->UpdateSnapshot(*snap);

				char st[160];
				std::snprintf(st, sizeof(st),
					"%s  •  %llu processes  •  %llu threads  •  Tick #%llu  •  Theme: %s",
					snap->healthy ? "Telemetry healthy" : "Telemetry degraded",
					static_cast<unsigned long long>(snap->totalProcesses),
					static_cast<unsigned long long>(snap->totalThreads),
					static_cast<unsigned long long>(snap->generation),
					ThemeName(fThemeId));
				fStatusLabel->SetText(st);
				delete snap;
			}
			break;
		}

		case MSG_SET_POWER: {
			const char* request = nullptr;
			if (msg->FindString("request", &request) == B_OK) {
				{
					std::lock_guard<std::mutex> guard(fPowerLock);
					fPowerRequest = request;
				}
				if (fWakeSem >= 0)
					release_sem(fWakeSem);
			}
			break;
		}

		case MSG_MENU_THEME: {
			int32 theme = 0;
			if (msg->FindInt32("theme", &theme) == B_OK
				&& theme >= 0 && theme < kThemeCount) {
				ApplyTheme(static_cast<ThemeId>(theme), fGlow);
			}
			break;
		}

		case MSG_MENU_GLOW:
			ApplyTheme(fThemeId, !fGlow);
			break;

		case MSG_MENU_INTERVAL: {
			int32 interval = 1000;
			if (msg->FindInt32("interval", &interval) == B_OK) {
				fIntervalMs = std::clamp<int32>(interval, 250, 5000);
				fSettingsView->SyncState(fThemeId, fGlow, fIntervalMs);
				if (fWakeSem >= 0)
					release_sem(fWakeSem);
			}
			break;
		}

		case MSG_ABOUT: {
			auto* alert = new BAlert("About KansoTask",
				"KansoTask 1.0\n\n"
				"Native BeAPI system monitor for Kanso OS, inspired by Task Manager OG.\n"
				"Reads Linux /proc and /sys telemetry on a non-blocking collector thread.",
				"OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_INFO_ALERT);
			alert->Go();
			break;
		}

		default:
			BWindow::MessageReceived(msg);
			break;
	}
}
