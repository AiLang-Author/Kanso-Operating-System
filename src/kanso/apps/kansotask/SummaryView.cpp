/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "SummaryView.h"
#include "FormatUtils.h"

#include <Font.h>
#include <LayoutBuilder.h>

#include <algorithm>
#include <cstdio>

class TopProcessesTableView : public BView {
public:
	TopProcessesTableView()
		:
		BView("top_procs_table", B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
	}

	void SetPalette(const ThemePalette* palette)
	{
		fPalette = palette;
		Invalidate();
	}

	void SetProcesses(const std::vector<ProcessSample>& procs)
	{
		fRows = procs;
		std::sort(fRows.begin(), fRows.end(),
			[](const ProcessSample& a, const ProcessSample& b) {
				if (a.cpuPercent != b.cpuPercent)
					return a.cpuPercent > b.cpuPercent;
				return a.rssBytes > b.rssBytes;
			});
		if (fRows.size() > 10)
			fRows.resize(10);
		Invalidate();
	}

	BSize MinSize() override { return BSize(240, 140); }
	BSize PreferredSize() override { return BSize(300, 175); }

	void Draw(BRect /*updateRect*/) override
	{
		if (!fPalette)
			return;
		BRect b = Bounds();
		SetHighColor(fPalette->cardBg);
		FillRect(b);

		BFont font(be_plain_font);
		font.SetSize(11.0f);
		SetFont(&font);
		font_height fh;
		font.GetHeight(&fh);
		float rowH = std::ceil(fh.ascent + fh.descent + 4.0f);

		float y = fh.ascent + 2.0f;
		float colPid = b.left + 4.0f;
		float colName = b.left + 48.0f;
		float colCpu = b.right - 110.0f;
		float colMem = b.right - 4.0f;

		SetHighColor(fPalette->textSecondary);
		DrawString("PID", BPoint(colPid, y));
		DrawString("Name", BPoint(colName, y));
		DrawString("CPU", BPoint(colCpu, y));
		float memHdrW = StringWidth("Memory");
		DrawString("Memory", BPoint(colMem - memHdrW, y));
		y += rowH;

		for (size_t i = 0; i < fRows.size() && y < b.bottom; ++i) {
			const auto& p = fRows[i];
			if (i % 2 == 0) {
				SetHighColor(fPalette->graphBg);
				FillRect(BRect(b.left, y - fh.ascent - 1.0f, b.right, y + fh.descent + 2.0f));
			}

			char pidBuf[16];
			std::snprintf(pidBuf, sizeof(pidBuf), "%d", p.pid);
			SetHighColor(fPalette->textSecondary);
			DrawString(pidBuf, BPoint(colPid, y));

			BString name(p.name.c_str());
			if (name.Length() > 16) {
				name.Truncate(15);
				name.Append("...");
			}
			SetHighColor(fPalette->textPrimary);
			DrawString(name.String(), BPoint(colName, y));

			char cpuBuf[16];
			std::snprintf(cpuBuf, sizeof(cpuBuf), "%.1f%%", p.cpuPercent);
			SetHighColor(p.cpuPercent > 5.0 ? fPalette->cpuColor : fPalette->textSecondary);
			DrawString(cpuBuf, BPoint(colCpu, y));

			std::string memStr = FormatBytes(p.rssBytes);
			float memW = StringWidth(memStr.c_str());
			SetHighColor(fPalette->textPrimary);
			DrawString(memStr.c_str(), BPoint(colMem - memW, y));

			y += rowH;
		}
	}

private:
	const ThemePalette* fPalette = nullptr;
	std::vector<ProcessSample> fRows;
};

namespace {

BStringView* MakeSubLabel(const char* name, const char* text, std::vector<BStringView*>& list)
{
	auto* sv = new BStringView(name, text);
	BFont f(be_plain_font);
	f.SetSize(10.5f);
	sv->SetFont(&f);
	list.push_back(sv);
	return sv;
}

} // namespace

SummaryView::SummaryView()
	:
	BView("summary_view", B_WILL_DRAW)
{
	SetViewColor(B_TRANSPARENT_COLOR);

	// 1. Vertical LED meters card
	fMetersCard = new CardFrameView("meters_card", "Meters");
	fCpuLed = new LedMeterView("cpu_led", true, 18);
	fFreqLed = new LedMeterView("freq_led", true, 18);
	fTempLed = new LedMeterView("temp_led", true, 18);
	fMemLedMini = new LedMeterView("mem_led_mini", true, 18);
	BLayoutBuilder::Group<>(fMetersCard, B_HORIZONTAL, 4)
		.SetInsets(8, 28, 8, 8)
		.Add(fCpuLed)
		.Add(fFreqLed)
		.Add(fTempLed)
		.Add(fMemLedMini)
		.End();

	// 2. CPU Overview card
	fCpuCard = new CardFrameView("cpu_overview_card", "CPU Overview");
	fCpuGraph = new GraphView("cpu_overview_graph", 130.0f);
	fCpuSubLeft = MakeSubLabel("cpu_sub_left", "0 logical processors", fLabels);
	fCpuSubRight = MakeSubLabel("cpu_sub_right", "Load 0.00", fLabels);
	BLayoutBuilder::Group<>(fCpuCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fCpuGraph, 1.0f)
		.AddGroup(B_HORIZONTAL, 4)
			.Add(fCpuSubLeft)
			.AddGlue()
			.Add(fCpuSubRight)
		.End()
		.End();

	// 3. Top CPU processes card
	fTopProcsCard = new CardFrameView("top_procs_card", "Top CPU Processes");
	fTopProcsTable = new TopProcessesTableView();
	BLayoutBuilder::Group<>(fTopProcsCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fTopProcsTable, 1.0f)
		.End();

	// 4. Memory Utilization card
	fMemCard = new CardFrameView("mem_card", "Memory Utilization");
	fMemVertLed = new LedMeterView("mem_vert_led", true, 16);
	fMemGraph = new GraphView("mem_graph", 105.0f);
	fMemAvailLabel = MakeSubLabel("mem_avail", "Available: --", fLabels);
	fMemCachedLabel = MakeSubLabel("mem_cached", "Cached: --", fLabels);
	fMemSwapLabel = MakeSubLabel("mem_swap", "Swap: --", fLabels);
	BLayoutBuilder::Group<>(fMemCard, B_HORIZONTAL, 8)
		.SetInsets(10, 28, 10, 8)
		.Add(fMemVertLed, 0.0f)
		.AddGroup(B_VERTICAL, 4)
			.Add(fMemGraph, 1.0f)
			.AddGroup(B_HORIZONTAL, 12)
				.Add(fMemAvailLabel)
				.AddGlue()
				.Add(fMemCachedLabel)
				.AddGlue()
				.Add(fMemSwapLabel)
			.End()
		.End()
		.End();

	// 5. Bottom 2x3 mini-cards
	fDisksCard = new CardFrameView("disks_mini_card", "Disks");
	fDisksSub = MakeSubLabel("disks_sub", "R: 0 KB/s  W: 0 KB/s", fLabels);
	fDisksLed = new LedMeterView("disks_led", false, 20);
	BLayoutBuilder::Group<>(fDisksCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fDisksSub)
		.Add(fDisksLed)
		.End();

	fNetCard = new CardFrameView("net_mini_card", "Network");
	fNetSub = MakeSubLabel("net_sub", "RX: 0 KB/s  TX: 0 KB/s", fLabels);
	fNetLed = new LedMeterView("net_led", false, 20);
	BLayoutBuilder::Group<>(fNetCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fNetSub)
		.Add(fNetLed)
		.End();

	fEnergyCard = new CardFrameView("energy_mini_card", "Energy");
	fEnergySub = MakeSubLabel("energy_sub", "AC Power", fLabels);
	fEnergyLed = new LedMeterView("energy_led", false, 20);
	BLayoutBuilder::Group<>(fEnergyCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fEnergySub)
		.Add(fEnergyLed)
		.End();

	fSwapCard = new CardFrameView("swap_mini_card", "Swap");
	fSwapSub = MakeSubLabel("swap_sub", "0 B / 0 B", fLabels);
	fSwapLed = new LedMeterView("swap_led", false, 20);
	BLayoutBuilder::Group<>(fSwapCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fSwapSub)
		.Add(fSwapLed)
		.End();

	fLoadCard = new CardFrameView("load_mini_card", "Load Average");
	fLoadSub = MakeSubLabel("load_sub", "1m / 5m / 15m", fLabels);
	fLoadLed = new LedMeterView("load_led", false, 20);
	BLayoutBuilder::Group<>(fLoadCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fLoadSub)
		.Add(fLoadLed)
		.End();

	fThermalsCard = new CardFrameView("thermals_mini_card", "Thermals");
	fThermalsSub = MakeSubLabel("thermals_sub", "Nominal", fLabels);
	fThermalsLed = new LedMeterView("thermals_led", false, 20);
	BLayoutBuilder::Group<>(fThermalsCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fThermalsSub)
		.Add(fThermalsLed)
		.End();

	BLayoutBuilder::Group<>(this, B_VERTICAL, 8)
		.SetInsets(10, 8, 10, 8)
		.AddGroup(B_HORIZONTAL, 8, 1.2f)
			.Add(fMetersCard, 0.45f)
			.Add(fCpuCard, 1.4f)
			.Add(fTopProcsCard, 1.0f)
		.End()
		.Add(fMemCard, 0.9f)
		.AddGrid(8.0f, 8.0f)
			.Add(fDisksCard, 0, 0)
			.Add(fNetCard, 1, 0)
			.Add(fEnergyCard, 2, 0)
			.Add(fSwapCard, 0, 1)
			.Add(fLoadCard, 1, 1)
			.Add(fThermalsCard, 2, 1)
		.End()
		.End();
}

void SummaryView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	if (!palette)
		return;

	CardFrameView* cards[] = {
		fMetersCard, fCpuCard, fTopProcsCard, fMemCard,
		fDisksCard, fNetCard, fEnergyCard, fSwapCard, fLoadCard, fThermalsCard
	};
	for (auto* c : cards)
		c->SetPalette(palette);

	fCpuLed->SetPalette(palette, palette->cpuColor);
	fFreqLed->SetPalette(palette, palette->kernelColor);
	fTempLed->SetPalette(palette, palette->tempColor);
	fMemLedMini->SetPalette(palette, palette->memColor);
	fMemVertLed->SetPalette(palette, palette->memColor);
	fDisksLed->SetPalette(palette, palette->diskColor);
	fNetLed->SetPalette(palette, palette->netColor);
	fEnergyLed->SetPalette(palette, palette->energyColor);
	fSwapLed->SetPalette(palette, palette->memColor);
	fLoadLed->SetPalette(palette, palette->cpuColor);
	fThermalsLed->SetPalette(palette, palette->tempColor);

	fCpuGraph->SetPalette(palette);
	fMemGraph->SetPalette(palette);
	fTopProcsTable->SetPalette(palette);

	for (auto* sv : fLabels) {
		sv->SetViewColor(palette->cardBg);
		sv->SetLowColor(palette->cardBg);
		sv->SetHighColor(palette->textSecondary);
		sv->Invalidate();
	}
	Invalidate();
}

void SummaryView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;
	SetHighColor(fPalette->windowBg);
	FillRect(Bounds());
}

void SummaryView::UpdateSnapshot(const SystemSnapshot& snap)
{
	if (!fPalette)
		return;

	char buf[64];

	// Vertical meters
	std::snprintf(buf, sizeof(buf), "%.0f%%", snap.cpuPercent);
	fCpuLed->SetValue(static_cast<float>(snap.cpuPercent), buf, "CPU");

	float freqPct = snap.cpuFreqMHz > 0.0
		? std::clamp(static_cast<float>(snap.cpuFreqMHz / 5000.0 * 100.0), 0.0f, 100.0f)
		: 0.0f;
	if (snap.cpuFreqMHz > 0.0)
		std::snprintf(buf, sizeof(buf), "%.1fG", snap.cpuFreqMHz / 1000.0);
	else
		std::snprintf(buf, sizeof(buf), "Auto");
	fFreqLed->SetValue(freqPct, buf, "Clk");

	if (snap.hasThermal)
		std::snprintf(buf, sizeof(buf), "%.0fC", snap.tempCelsius);
	else
		std::snprintf(buf, sizeof(buf), "--");
	fTempLed->SetValue(snap.hasThermal ? static_cast<float>(snap.tempCelsius) : 0.0f, buf, "Temp");

	std::snprintf(buf, sizeof(buf), "%.0f%%", snap.memPercent);
	fMemLedMini->SetValue(static_cast<float>(snap.memPercent), buf, "Mem");

	// CPU Overview
	std::snprintf(buf, sizeof(buf), "%.1f%%", snap.cpuPercent);
	fCpuCard->SetRightValue(buf, fPalette->cpuColor);
	fCpuGraph->SetTraces({
		{snap.cpuHistory, fPalette->cpuColor, true},
		{snap.kernelHistory, fPalette->kernelColor, false},
		{snap.tempHistory, fPalette->tempColor, false}
	});
	fCpuGraph->SetLabels("100%", "0%", snap.hasThermal ? "110C" : "", snap.hasThermal ? "0C" : "");

	std::snprintf(buf, sizeof(buf), "%u logical processors", snap.logicalCores);
	fCpuSubLeft->SetText(buf);
	std::snprintf(buf, sizeof(buf), "Uptime %s", FormatUptime(snap.uptimeSeconds).c_str());
	fCpuSubRight->SetText(buf);

	// Top processes
	std::snprintf(buf, sizeof(buf), "%llu total", static_cast<unsigned long long>(snap.totalProcesses));
	fTopProcsCard->SetRightValue(buf, fPalette->textSecondary);
	fTopProcsTable->SetProcesses(snap.processes);

	// Memory Utilization
	std::string memTitle = FormatBytes(snap.memUsedBytes) + " / " + FormatBytes(snap.memTotalBytes);
	fMemCard->SetRightValue(memTitle.c_str(), fPalette->memColor);
	std::snprintf(buf, sizeof(buf), "%.1f%%", snap.memPercent);
	fMemVertLed->SetValue(static_cast<float>(snap.memPercent), buf, nullptr);
	fMemGraph->SetTraces({{snap.memHistory, fPalette->memColor, true}});
	fMemGraph->SetLabels(FormatBytes(snap.memTotalBytes).c_str(), "0 B");

	fMemAvailLabel->SetText(("Available: " + FormatBytes(snap.memAvailableBytes)).c_str());
	fMemCachedLabel->SetText(("Cached: " + FormatBytes(snap.memCachedBytes)).c_str());
	fMemSwapLabel->SetText(("Swap: " + FormatBytes(snap.swapUsedBytes)).c_str());

	// Bottom 2x3 mini-cards
	std::snprintf(buf, sizeof(buf), "%.1f%%", snap.diskActivityPercent);
	fDisksCard->SetRightValue(buf, fPalette->diskColor);
	fDisksSub->SetText(("R: " + FormatRate(snap.diskReadBytesPerSec)
		+ "  W: " + FormatRate(snap.diskWriteBytesPerSec)).c_str());
	fDisksLed->SetValue(static_cast<float>(snap.diskActivityPercent));

	std::string netRate = FormatRate(snap.netRxBytesPerSec + snap.netTxBytesPerSec);
	fNetCard->SetRightValue(netRate.c_str(), fPalette->netColor);
	fNetSub->SetText(("RX: " + FormatRate(snap.netRxBytesPerSec)
		+ "  TX: " + FormatRate(snap.netTxBytesPerSec)).c_str());
	float netPct = snap.netHistory.empty() ? 0.0f : snap.netHistory.back();
	fNetLed->SetValue(netPct);

	if (snap.hasEnergy)
		std::snprintf(buf, sizeof(buf), "%.1f W", snap.powerWatts);
	else
		std::snprintf(buf, sizeof(buf), "AC");
	fEnergyCard->SetRightValue(buf, fPalette->energyColor);
	fEnergySub->SetText(snap.powerSource.c_str());
	fEnergyLed->SetValue(snap.hasEnergy ? static_cast<float>(snap.powerWatts) : 0.0f);

	double swapPct = snap.swapTotalBytes > 0
		? (100.0 * static_cast<double>(snap.swapUsedBytes) / static_cast<double>(snap.swapTotalBytes))
		: 0.0;
	std::snprintf(buf, sizeof(buf), "%.1f%%", swapPct);
	fSwapCard->SetRightValue(buf, fPalette->memColor);
	fSwapSub->SetText((FormatBytes(snap.swapUsedBytes) + " / " + FormatBytes(snap.swapTotalBytes)).c_str());
	fSwapLed->SetValue(static_cast<float>(swapPct));

	std::snprintf(buf, sizeof(buf), "%.2f", snap.load1);
	fLoadCard->SetRightValue(buf, fPalette->cpuColor);
	std::snprintf(buf, sizeof(buf), "%.2f / %.2f / %.2f", snap.load1, snap.load5, snap.load15);
	fLoadSub->SetText(buf);
	float loadPct = snap.logicalCores > 0
		? std::clamp(static_cast<float>(snap.load1 / snap.logicalCores * 100.0), 0.0f, 100.0f)
		: 0.0f;
	fLoadLed->SetValue(loadPct);

	if (snap.hasThermal)
		std::snprintf(buf, sizeof(buf), "%.1f C", snap.tempCelsius);
	else
		std::snprintf(buf, sizeof(buf), "N/A");
	fThermalsCard->SetRightValue(buf, fPalette->tempColor);
	fThermalsSub->SetText(snap.hasThermal ? (snap.tempCelsius > 80.0 ? "Elevated" : "Nominal") : "No sensor");
	fThermalsLed->SetValue(snap.hasThermal ? static_cast<float>(snap.tempCelsius) : 0.0f);
}
