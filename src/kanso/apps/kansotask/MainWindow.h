/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_MAIN_WINDOW_H
#define KANSO_TASK_MAIN_WINDOW_H

#include "ExtraViews.h"
#include "PerformanceView.h"
#include "ProcessesView.h"
#include "SummaryView.h"
#include "Telemetry.h"
#include "Theme.h"

#include <CardLayout.h>
#include <GroupView.h>
#include <MenuBar.h>
#include <StringView.h>
#include <Window.h>

#include <mutex>
#include <string>

class SidebarNavView;

class MainWindow : public BWindow {
public:
	MainWindow(BRect frame, ThemeId themeId, bool glow, int32 intervalMs);
	~MainWindow() override;

	bool QuitRequested() override;
	void MessageReceived(BMessage* msg) override;

	ThemeId CurrentTheme() const { return fThemeId; }
	bool GlowEnabled() const { return fGlow; }
	int32 IntervalMs() const { return fIntervalMs; }

private:
	static int32 CollectorThreadEntry(void* data);
	void CollectorLoop();

	void SelectSection(int32 index);
	void ApplyTheme(ThemeId id, bool glow);
	void UpdateThemeMenuMarks();
	void SaveSettings();

	ThemeId fThemeId = kThemeDark;
	bool fGlow = true;
	int32 fIntervalMs = 1000;
	const ThemePalette* fPalette = nullptr;
	int32 fSelectedSection = 0;

	BMenuBar* fMenuBar = nullptr;
	BMenu* fThemeMenu = nullptr;
	SidebarNavView* fSidebar = nullptr;
	BStringView* fHeaderTitle = nullptr;
	BCardLayout* fCards = nullptr;
	BGroupView* fContent = nullptr;
	BView* fCardContainer = nullptr;
	BStringView* fStatusLabel = nullptr;

	SummaryView* fSummaryView = nullptr;
	PerformanceView* fPerformanceView = nullptr;
	ProcessesView* fProcessesView = nullptr;
	SystemInfoView* fSystemInfoView = nullptr;
	DiskSpaceView* fDiskSpaceView = nullptr;
	ServicesView* fServicesView = nullptr;
	SettingsView* fSettingsView = nullptr;

	thread_id fCollectorThread = -1;
	sem_id fWakeSem = -1;
	volatile bool fStopping = false;
	TelemetryCollector fCollector;
	std::mutex fPowerLock;
	std::string fPowerRequest;	// a change the collector still has to send
};

#endif // KANSO_TASK_MAIN_WINDOW_H
