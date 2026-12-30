/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "PerformanceView.h"
#include "FormatUtils.h"

#include <Font.h>
#include <LayoutBuilder.h>
#include <Message.h>

#include <algorithm>
#include <cmath>
#include <cstdio>

static const uint32 MSG_PERF_SELECT = 'pSEL';

class PerfSelectorView : public BView {
public:
	explicit PerfSelectorView(BHandler* target)
		:
		BView("perf_selector", B_WILL_DRAW | B_FRAME_EVENTS | B_FULL_UPDATE_ON_RESIZE),
		fTarget(target)
	{
		SetViewColor(B_TRANSPARENT_COLOR);
		fItems = {
			{"CPU", "0.0%", {}, {}},
			{"Memory", "0.0%", {}, {}},
			{"Disks", "0.0%", {}, {}},
			{"Network", "0 KB/s", {}, {}},
			{"Energy", "AC", {}, {}},
			{"Thermals", "--", {}, {}}
		};
	}

	void SetPalette(const ThemePalette* palette)
	{
		fPalette = palette;
		if (palette) {
			fItems[0].color = palette->cpuColor;
			fItems[1].color = palette->memColor;
			fItems[2].color = palette->diskColor;
			fItems[3].color = palette->netColor;
			fItems[4].color = palette->energyColor;
			fItems[5].color = palette->tempColor;
		}
		Invalidate();
	}

	void SetSelected(int32 index)
	{
		fSelected = std::clamp<int32>(index, 0, static_cast<int32>(fItems.size()) - 1);
		Invalidate();
	}

	void Update(const SystemSnapshot& snap)
	{
		char buf[64];
		std::snprintf(buf, sizeof(buf), "%.1f%% (%u cores)", snap.cpuPercent, snap.logicalCores);
		fItems[0].sub = buf;
		fItems[0].history = snap.cpuHistory;

		fItems[1].sub = FormatBytes(snap.memUsedBytes) + " / " + FormatBytes(snap.memTotalBytes);
		fItems[1].history = snap.memHistory;

		std::snprintf(buf, sizeof(buf), "%.1f%% (%u disks)", snap.diskActivityPercent, snap.physicalDiskCount);
		fItems[2].sub = buf;
		fItems[2].history = snap.diskHistory;

		fItems[3].sub = "RX " + FormatRate(snap.netRxBytesPerSec) + " TX " + FormatRate(snap.netTxBytesPerSec);
		fItems[3].history = snap.netHistory;

		if (snap.hasEnergy)
			std::snprintf(buf, sizeof(buf), "%.1f W", snap.powerWatts);
		else
			std::snprintf(buf, sizeof(buf), "%s", snap.powerSource.c_str());
		fItems[4].sub = buf;
		fItems[4].history = snap.energyHistory;

		if (snap.hasThermal)
			std::snprintf(buf, sizeof(buf), "%.1f C", snap.tempCelsius);
		else
			std::snprintf(buf, sizeof(buf), "No sensor");
		fItems[5].sub = buf;
		fItems[5].history = snap.tempHistory;

		Invalidate();
	}

	BSize MinSize() override { return BSize(210, 260); }
	BSize PreferredSize() override { return BSize(235, 420); }

	void MouseDown(BPoint where) override
	{
		float rowH = 56.0f;
		int32 idx = static_cast<int32>((where.y - 6.0f) / rowH);
		if (idx >= 0 && idx < static_cast<int32>(fItems.size())) {
			fSelected = idx;
			Invalidate();
			BMessage msg(MSG_PERF_SELECT);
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
		SetHighColor(fPalette->cardBg);
		FillRoundRect(b, 5.0f, 5.0f);
		SetHighColor(fPalette->cardBorder);
		StrokeRoundRect(b, 5.0f, 5.0f);

		BFont titleFont(be_bold_font);
		titleFont.SetSize(12.0f);
		BFont subFont(be_plain_font);
		subFont.SetSize(10.0f);

		float rowH = 56.0f;
		for (size_t i = 0; i < fItems.size(); ++i) {
			BRect row(b.left + 6.0f, b.top + 6.0f + i * rowH, b.right - 6.0f, b.top + 6.0f + (i + 1) * rowH - 4.0f);
			if (static_cast<int32>(i) == fSelected) {
				SetHighColor(fPalette->selectionBg);
				FillRoundRect(row, 4.0f, 4.0f);
				SetHighColor(fItems[i].color);
				StrokeRoundRect(row, 4.0f, 4.0f);
			}

			// Mini sparkline on right
			BRect spark(row.right - 64.0f, row.top + 6.0f, row.right - 6.0f, row.bottom - 6.0f);
			SetHighColor(fPalette->graphBg);
			FillRoundRect(spark, 3.0f, 3.0f);
			SetHighColor(fPalette->cardBorder);
			StrokeRoundRect(spark, 3.0f, 3.0f);

			const auto& hist = fItems[i].history;
			if (hist.size() >= 2) {
				SetHighColor(fItems[i].color);
				float stepX = (spark.Width() - 4.0f) / static_cast<float>(hist.size() - 1);
				for (size_t j = 1; j < hist.size(); ++j) {
					float v0 = std::clamp(hist[j - 1], 0.0f, 100.0f) / 100.0f;
					float v1 = std::clamp(hist[j], 0.0f, 100.0f) / 100.0f;
					StrokeLine(
						BPoint(spark.left + 2.0f + (j - 1) * stepX, spark.bottom - 2.0f - v0 * (spark.Height() - 4.0f)),
						BPoint(spark.left + 2.0f + j * stepX, spark.bottom - 2.0f - v1 * (spark.Height() - 4.0f)));
				}
			}

			bool selected = static_cast<int32>(i) == fSelected;
			SetFont(&titleFont);
			SetHighColor(selected ? fPalette->selectionText : fPalette->textPrimary);
			DrawString(fItems[i].title.c_str(), BPoint(row.left + 8.0f, row.top + 19.0f));

			SetFont(&subFont);
			SetHighColor(selected ? fPalette->selectionText : fPalette->textSecondary);
			BString sub(fItems[i].sub.c_str());
			if (sub.Length() > 22) {
				sub.Truncate(21);
				sub.Append("...");
			}
			DrawString(sub.String(), BPoint(row.left + 8.0f, row.top + 37.0f));
		}
	}

private:
	struct Item {
		std::string title;
		std::string sub;
		std::deque<float> history;
		rgb_color color;
	};
	BHandler* fTarget;
	const ThemePalette* fPalette = nullptr;
	int32 fSelected = 0;
	std::vector<Item> fItems;
};

namespace {

BStringView* MakeLabel(const char* name, const char* text, float size, bool bold,
	std::vector<BStringView*>& list)
{
	auto* sv = new BStringView(name, text);
	BFont f(bold ? be_bold_font : be_plain_font);
	f.SetSize(size);
	sv->SetFont(&f);
	list.push_back(sv);
	return sv;
}

} // namespace

PerformanceView::PerformanceView()
	:
	BView("performance_view", B_WILL_DRAW)
{
	SetViewColor(B_TRANSPARENT_COLOR);

	fSelector = new PerfSelectorView(this);
	fDetailCards = new BCardLayout();
	fDetailContainer = new BView("perf_detail_container", B_WILL_DRAW);
	fDetailContainer->SetLayout(fDetailCards);
	fDetailContainer->SetViewColor(B_TRANSPARENT_COLOR);

	// Page 0: CPU
	fCpuPage = new BView("perf_cpu_page", B_WILL_DRAW);
	fCpuPage->SetViewColor(B_TRANSPARENT_COLOR);
	fCpuHeader = MakeLabel("cpu_hdr", "CPU", 18.0f, true, fThemedLabels);
	fCpuPctLabel = MakeLabel("cpu_pct", "0.0%", 18.0f, true, fThemedLabels);
	fCpuLed = new LedMeterView("perf_cpu_led", false, 32);
	fCoreGridContainer = new BView("core_grid", B_WILL_DRAW);
	fCoreGridContainer->SetViewColor(B_TRANSPARENT_COLOR);
	fCpuStatsLabel = MakeLabel("cpu_stats", "", 11.5f, false, fThemedLabels);

	BLayoutBuilder::Group<>(fCpuPage, B_VERTICAL, 6)
		.SetInsets(8, 6, 8, 6)
		.AddGroup(B_HORIZONTAL, 8)
			.Add(fCpuHeader)
			.AddGlue()
			.Add(fCpuPctLabel)
		.End()
		.Add(fCpuLed)
		.Add(fCoreGridContainer, 1.0f)
		.Add(fCpuStatsLabel)
		.End();
	fDetailCards->AddView(fCpuPage);

	// Pages 1..5: Memory, Disks, Network, Energy, Thermals
	const char* titles[] = {"Memory", "Disks", "Network", "Energy", "Thermals"};
	for (int i = 0; i < 5; ++i) {
		auto& mp = fMetricPages[i];
		mp.page = new BView(titles[i], B_WILL_DRAW);
		mp.page->SetViewColor(B_TRANSPARENT_COLOR);
		mp.title = MakeLabel("mp_title", titles[i], 18.0f, true, fThemedLabels);
		mp.value = MakeLabel("mp_val", "--", 18.0f, true, fThemedLabels);
		mp.led = new LedMeterView("mp_led", false, 32);
		mp.graph = new GraphView("mp_graph", 220.0f);
		mp.stats = MakeLabel("mp_stats", "", 11.5f, false, fThemedLabels);

		BLayoutBuilder::Group<>(mp.page, B_VERTICAL, 8)
			.SetInsets(8, 6, 8, 6)
			.AddGroup(B_HORIZONTAL, 8)
				.Add(mp.title)
				.AddGlue()
				.Add(mp.value)
			.End()
			.Add(mp.led)
			.Add(mp.graph, 1.0f)
			.Add(mp.stats)
			.End();
		fDetailCards->AddView(mp.page);
	}
	fPowerCard = new PowerCard();
	fMetricPages[3].page->GetLayout()->AddView(fPowerCard);

	BLayoutBuilder::Group<>(this, B_HORIZONTAL, 10)
		.SetInsets(10, 8, 10, 8)
		.Add(fSelector, 0.0f)
		.Add(fDetailContainer, 1.0f)
		.End();

	fDetailCards->SetVisibleItem(int32(0));
}

void PerformanceView::RebuildCoreGrid(size_t coreCount)
{
	if (fCoreGraphs.size() == coreCount)
		return;

	while (fCoreGridContainer->CountChildren() > 0) {
		BView* child = fCoreGridContainer->ChildAt(0);
		fCoreGridContainer->RemoveChild(child);
		delete child;
	}
	fCoreGraphs.clear();

	size_t count = std::min<size_t>(coreCount, 32);
	int cols = count <= 4 ? 2 : (count <= 12 ? 4 : 6);
	auto grid = BLayoutBuilder::Grid<>(fCoreGridContainer, 6.0f, 6.0f);
	for (size_t i = 0; i < count; ++i) {
		char name[32];
		std::snprintf(name, sizeof(name), "core_%zu", i);
		auto* gv = new GraphView(name, 65.0f);
		gv->SetCompact(true);
		if (fPalette)
			gv->SetPalette(fPalette);
		fCoreGraphs.push_back(gv);
		grid.Add(gv, static_cast<int32>(i % cols), static_cast<int32>(i / cols));
	}
	grid.End();
}

void PerformanceView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	if (!palette)
		return;

	fSelector->SetPalette(palette);
	fCpuLed->SetPalette(palette, palette->cpuColor);
	for (auto* g : fCoreGraphs)
		g->SetPalette(palette);

	rgb_color accents[] = {
		palette->memColor, palette->diskColor, palette->netColor,
		palette->energyColor, palette->tempColor
	};
	for (int i = 0; i < 5; ++i) {
		fMetricPages[i].led->SetPalette(palette, accents[i]);
		fMetricPages[i].graph->SetPalette(palette);
	}

	fPowerCard->SetPalette(palette);

	// The pages sit on top of each other: without a background the page
	// shown before would stay visible.
	std::vector<BView*> pages = {fDetailContainer, fCpuPage, fCoreGridContainer};
	for (const auto& metric : fMetricPages)
		pages.push_back(metric.page);
	for (auto* page : pages) {
		page->SetViewColor(palette->windowBg);
		page->Invalidate();
	}

	for (auto* sv : fThemedLabels) {
		sv->SetViewColor(palette->windowBg);
		sv->SetLowColor(palette->windowBg);
		sv->SetHighColor(palette->textPrimary);
		sv->Invalidate();
	}
	Invalidate();
}

void PerformanceView::SelectCategory(int32 index)
{
	fSelectedCategory = std::clamp<int32>(index, 0, 5);
	fSelector->SetSelected(fSelectedCategory);
	fDetailCards->SetVisibleItem(fSelectedCategory);
}

void PerformanceView::MessageReceived(BMessage* msg)
{
	if (msg->what == MSG_PERF_SELECT) {
		int32 idx = 0;
		if (msg->FindInt32("index", &idx) == B_OK)
			SelectCategory(idx);
		return;
	}
	BView::MessageReceived(msg);
}

void PerformanceView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;
	SetHighColor(fPalette->windowBg);
	FillRect(Bounds());
}

void PerformanceView::UpdateSnapshot(const SystemSnapshot& snap)
{
	if (!fPalette)
		return;

	fSelector->Update(snap);

	if (fCoreGraphs.size() != std::min<size_t>(snap.corePercents.size(), 32))
		RebuildCoreGrid(snap.corePercents.size());

	char buf[256];
	std::snprintf(buf, sizeof(buf), "%.1f%%", snap.cpuPercent);
	fCpuPctLabel->SetText(buf);
	fCpuPctLabel->SetHighColor(fPalette->cpuColor);
	fCpuLed->SetValue(static_cast<float>(snap.cpuPercent));

	for (size_t i = 0; i < fCoreGraphs.size() && i < snap.coreHistories.size(); ++i) {
		fCoreGraphs[i]->SetTraces({{snap.coreHistories[i], fPalette->cpuColor, true}});
	}

	std::snprintf(buf, sizeof(buf),
		"%s  |  Cores: %u  |  Freq: %.0f MHz  |  Processes: %llu  |  Threads: %llu  |  Uptime: %s",
		snap.cpuModel.c_str(), snap.logicalCores, snap.cpuFreqMHz,
		static_cast<unsigned long long>(snap.totalProcesses),
		static_cast<unsigned long long>(snap.totalThreads),
		FormatUptime(snap.uptimeSeconds).c_str());
	fCpuStatsLabel->SetText(buf);

	// 1: Memory
	std::snprintf(buf, sizeof(buf), "%.1f%%", snap.memPercent);
	fMetricPages[0].value->SetText(buf);
	fMetricPages[0].led->SetValue(static_cast<float>(snap.memPercent));
	fMetricPages[0].graph->SetTraces({{snap.memHistory, fPalette->memColor, true}});
	fMetricPages[0].graph->SetLabels(FormatBytes(snap.memTotalBytes).c_str(), "0 B");
	std::string memStats = "In use: " + FormatBytes(snap.memUsedBytes)
		+ "  |  Available: " + FormatBytes(snap.memAvailableBytes)
		+ "  |  Cached: " + FormatBytes(snap.memCachedBytes)
		+ "  |  Buffers: " + FormatBytes(snap.memBuffersBytes)
		+ "  |  Swap: " + FormatBytes(snap.swapUsedBytes) + " / " + FormatBytes(snap.swapTotalBytes);
	fMetricPages[0].stats->SetText(memStats.c_str());

	// 2: Disks
	std::snprintf(buf, sizeof(buf), "%.1f%%", snap.diskActivityPercent);
	fMetricPages[1].value->SetText(buf);
	fMetricPages[1].led->SetValue(static_cast<float>(snap.diskActivityPercent));
	fMetricPages[1].graph->SetTraces({{snap.diskHistory, fPalette->diskColor, true}});
	fMetricPages[1].graph->SetLabels("100% Active", "0%");
	std::string diskStats = "Read: " + FormatRate(snap.diskReadBytesPerSec)
		+ "  |  Write: " + FormatRate(snap.diskWriteBytesPerSec)
		+ "  |  Total Read: " + FormatBytes(snap.diskTotalReadBytes)
		+ "  |  Total Written: " + FormatBytes(snap.diskTotalWrittenBytes);
	fMetricPages[1].stats->SetText(diskStats.c_str());

	// 3: Network
	std::string netRate = FormatRate(snap.netRxBytesPerSec + snap.netTxBytesPerSec);
	fMetricPages[2].value->SetText(netRate.c_str());
	fMetricPages[2].led->SetValue(snap.netHistory.empty() ? 0.0f : snap.netHistory.back());
	fMetricPages[2].graph->SetTraces({{snap.netHistory, fPalette->netColor, true}});
	fMetricPages[2].graph->SetLabels("10 MB/s scale", "0 KB/s");
	std::string netStats = "Receive: " + FormatRate(snap.netRxBytesPerSec)
		+ "  |  Send: " + FormatRate(snap.netTxBytesPerSec)
		+ "  |  Total RX: " + FormatBytes(snap.netTotalRxBytes)
		+ "  |  Total TX: " + FormatBytes(snap.netTotalTxBytes);
	fMetricPages[2].stats->SetText(netStats.c_str());

	// 4: Energy
	if (snap.hasEnergy)
		std::snprintf(buf, sizeof(buf), "%.1f W", snap.powerWatts);
	else
		std::snprintf(buf, sizeof(buf), "AC");
	fMetricPages[3].value->SetText(buf);
	fMetricPages[3].led->SetValue(snap.hasEnergy ? static_cast<float>(snap.powerWatts) : 0.0f);
	fMetricPages[3].graph->SetTraces({{snap.energyHistory, fPalette->energyColor, true}});
	fMetricPages[3].graph->SetLabels("100 W", "0 W");
	fMetricPages[3].stats->SetText(("Power Source: " + snap.powerSource).c_str());

	fPowerCard->SetState(snap.power, snap.cpuFreqMHz);

	// 5: Thermals
	if (snap.hasThermal)
		std::snprintf(buf, sizeof(buf), "%.1f C", snap.tempCelsius);
	else
		std::snprintf(buf, sizeof(buf), "N/A");
	fMetricPages[4].value->SetText(buf);
	fMetricPages[4].led->SetValue(snap.hasThermal ? static_cast<float>(snap.tempCelsius) : 0.0f);
	fMetricPages[4].graph->SetTraces({{snap.tempHistory, fPalette->tempColor, true}});
	fMetricPages[4].graph->SetLabels("110 C", "0 C");
	fMetricPages[4].stats->SetText(snap.hasThermal
		? (snap.tempCelsius > 80.0 ? "Thermal status: Elevated" : "Thermal status: Nominal")
		: "No thermal zones exposed in /sys/class/thermal");
}
