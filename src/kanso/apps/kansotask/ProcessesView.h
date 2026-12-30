/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_PROCESSES_VIEW_H
#define KANSO_TASK_PROCESSES_VIEW_H

#include "Telemetry.h"
#include "Theme.h"
#include "Widgets.h"

#include <Button.h>
#include <ColumnListView.h>
#include <StringView.h>
#include <TextControl.h>
#include <View.h>

#include <vector>

class ProcessesView : public BView {
public:
	ProcessesView();

	void SetPalette(const ThemePalette* palette);
	void UpdateSnapshot(const SystemSnapshot& snap);
	void SendSignalToSelected(int sig);

	void AttachedToWindow() override;
	void Draw(BRect updateRect) override;
	void MessageReceived(BMessage* msg) override;

private:
	void RebuildRows();
	bool MatchesFilter(const ProcessSample& p) const;
	static bool FillRow(BRow* row, const ProcessSample& p);
	void UpdateInspector();
	const ProcessSample* FindSelectedProcess() const;

	const ThemePalette* fPalette = nullptr;
	std::vector<ProcessSample> fLastProcesses;
	int32_t fSelectedPid = -1;
	BString fFilterText;

	BStringView* fFilterLabel = nullptr;
	BTextControl* fFilterControl = nullptr;
	BButton* fEndTaskBtn = nullptr;
	BButton* fKillTaskBtn = nullptr;
	BColumnListView* fListView = nullptr;

	CardFrameView* fInspectorCard = nullptr;
	BStringView* fInspTitle = nullptr;
	BStringView* fInspCmdline = nullptr;
	BStringView* fInspIdentity = nullptr;
	BStringView* fInspProcessor = nullptr;
	BStringView* fInspMemory = nullptr;
	BStringView* fInspDisk = nullptr;
	std::vector<BStringView*> fThemedLabels;
};

#endif // KANSO_TASK_PROCESSES_VIEW_H
