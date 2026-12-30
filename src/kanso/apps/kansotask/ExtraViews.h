/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_EXTRA_VIEWS_H
#define KANSO_TASK_EXTRA_VIEWS_H

#include "Telemetry.h"
#include "Theme.h"
#include "Widgets.h"

#include <CheckBox.h>
#include <ColumnListView.h>
#include <MenuField.h>
#include <StringView.h>
#include <View.h>

#include <string>
#include <vector>

class SystemInfoView : public BView {
public:
	SystemInfoView();
	void SetPalette(const ThemePalette* palette);
	void UpdateSnapshot(const SystemSnapshot& snap);
	void Draw(BRect updateRect) override;

private:
	const ThemePalette* fPalette = nullptr;
	CardFrameView* fHostCard = nullptr;
	CardFrameView* fCpuCard = nullptr;
	CardFrameView* fNetCard = nullptr;

	BStringView* fHostLine = nullptr;
	BStringView* fKernelLine = nullptr;
	BStringView* fUptimeLine = nullptr;
	BStringView* fCpuModelLine = nullptr;
	BStringView* fCpuCoresLine = nullptr;
	BStringView* fMemLine = nullptr;
	BStringView* fNetSummaryLine = nullptr;
	std::vector<BStringView*> fLabels;
};

class DiskSpaceView : public BView {
public:
	DiskSpaceView();
	void SetPalette(const ThemePalette* palette);
	void UpdateSnapshot(const SystemSnapshot& snap);
	void Draw(BRect updateRect) override;

private:
	const ThemePalette* fPalette = nullptr;
	BColumnListView* fListView = nullptr;
	std::string fShown;
};

class ServicesView : public BView {
public:
	ServicesView();
	void SetPalette(const ThemePalette* palette);
	void UpdateSnapshot(const SystemSnapshot& snap);
	void Draw(BRect updateRect) override;

private:
	const ThemePalette* fPalette = nullptr;
	BColumnListView* fListView = nullptr;
	std::string fShown;
};

class SettingsView : public BView {
public:
	explicit SettingsView(BHandler* target);
	void SetPalette(const ThemePalette* palette);
	void SyncState(ThemeId themeId, bool glow, int32 intervalMs);
	void AttachedToWindow() override;
	void Draw(BRect updateRect) override;

private:
	BHandler* fTarget;
	const ThemePalette* fPalette = nullptr;
	CardFrameView* fAppearanceCard = nullptr;
	CardFrameView* fSamplingCard = nullptr;
	BMenuField* fThemeField = nullptr;
	BCheckBox* fGlowCheck = nullptr;
	BMenuField* fIntervalField = nullptr;
	BStringView* fNoteLabel = nullptr;
	std::vector<BStringView*> fLabels;
};

#endif // KANSO_TASK_EXTRA_VIEWS_H
