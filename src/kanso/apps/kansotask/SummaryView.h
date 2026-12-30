/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#ifndef KANSO_TASK_SUMMARY_VIEW_H
#define KANSO_TASK_SUMMARY_VIEW_H

#include "Telemetry.h"
#include "Theme.h"
#include "Widgets.h"

#include <StringView.h>
#include <View.h>

#include <vector>

class TopProcessesTableView;

class SummaryView : public BView {
public:
	SummaryView();

	void SetPalette(const ThemePalette* palette);
	void UpdateSnapshot(const SystemSnapshot& snap);
	void Draw(BRect updateRect) override;

private:
	const ThemePalette* fPalette = nullptr;

	// Top row
	CardFrameView* fMetersCard = nullptr;
	LedMeterView* fCpuLed = nullptr;
	LedMeterView* fFreqLed = nullptr;
	LedMeterView* fTempLed = nullptr;
	LedMeterView* fMemLedMini = nullptr;

	CardFrameView* fCpuCard = nullptr;
	GraphView* fCpuGraph = nullptr;
	BStringView* fCpuSubLeft = nullptr;
	BStringView* fCpuSubRight = nullptr;

	CardFrameView* fTopProcsCard = nullptr;
	TopProcessesTableView* fTopProcsTable = nullptr;

	// Middle row
	CardFrameView* fMemCard = nullptr;
	LedMeterView* fMemVertLed = nullptr;
	GraphView* fMemGraph = nullptr;
	BStringView* fMemAvailLabel = nullptr;
	BStringView* fMemCachedLabel = nullptr;
	BStringView* fMemSwapLabel = nullptr;

	// Bottom 2x3 mini-cards
	CardFrameView* fDisksCard = nullptr;
	BStringView* fDisksSub = nullptr;
	LedMeterView* fDisksLed = nullptr;

	CardFrameView* fNetCard = nullptr;
	BStringView* fNetSub = nullptr;
	LedMeterView* fNetLed = nullptr;

	CardFrameView* fEnergyCard = nullptr;
	BStringView* fEnergySub = nullptr;
	LedMeterView* fEnergyLed = nullptr;

	CardFrameView* fSwapCard = nullptr;
	BStringView* fSwapSub = nullptr;
	LedMeterView* fSwapLed = nullptr;

	CardFrameView* fLoadCard = nullptr;
	BStringView* fLoadSub = nullptr;
	LedMeterView* fLoadLed = nullptr;

	CardFrameView* fThermalsCard = nullptr;
	BStringView* fThermalsSub = nullptr;
	LedMeterView* fThermalsLed = nullptr;

	std::vector<BStringView*> fLabels;
};

#endif // KANSO_TASK_SUMMARY_VIEW_H
