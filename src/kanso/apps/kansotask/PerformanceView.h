/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_PERFORMANCE_VIEW_H
#define KANSO_TASK_PERFORMANCE_VIEW_H

#include "PowerCard.h"
#include "Telemetry.h"
#include "Theme.h"
#include "Widgets.h"

#include <CardLayout.h>
#include <StringView.h>
#include <View.h>

#include <vector>

class PerfSelectorView;

class PerformanceView : public BView {
public:
	PerformanceView();

	void SetPalette(const ThemePalette* palette);
	void UpdateSnapshot(const SystemSnapshot& snap);
	void SelectCategory(int32 index);

	void Draw(BRect updateRect) override;
	void MessageReceived(BMessage* msg) override;

private:
	void RebuildCoreGrid(size_t coreCount);

	const ThemePalette* fPalette = nullptr;
	int32 fSelectedCategory = 0;

	PerfSelectorView* fSelector = nullptr;
	BCardLayout* fDetailCards = nullptr;
	BView* fDetailContainer = nullptr;

	// CPU page
	BView* fCpuPage = nullptr;
	BStringView* fCpuHeader = nullptr;
	BStringView* fCpuPctLabel = nullptr;
	LedMeterView* fCpuLed = nullptr;
	BView* fCoreGridContainer = nullptr;
	std::vector<GraphView*> fCoreGraphs;
	BStringView* fCpuStatsLabel = nullptr;

	// Generic single-graph pages: Memory(1), Disks(2), Network(3), Energy(4), Thermals(5)
	struct MetricPage {
		BView* page = nullptr;
		BStringView* title = nullptr;
		BStringView* value = nullptr;
		LedMeterView* led = nullptr;
		GraphView* graph = nullptr;
		BStringView* stats = nullptr;
	};
	MetricPage fMetricPages[5];
	PowerCard* fPowerCard = nullptr;

	std::vector<BStringView*> fThemedLabels;
};

#endif // KANSO_TASK_PERFORMANCE_VIEW_H
