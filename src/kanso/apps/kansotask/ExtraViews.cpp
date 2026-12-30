/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "ExtraViews.h"
#include "FormatUtils.h"

#include <ColumnTypes.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <MenuItem.h>
#include <PopUpMenu.h>

#include <cstdio>

static const uint32 MSG_SET_THEME = 'sTHM';
static const uint32 MSG_TOGGLE_GLOW = 'sGLW';
static const uint32 MSG_SET_INTERVAL = 'sINT';

namespace {

BStringView* MakeInfoLabel(const char* name, const char* text, std::vector<BStringView*>& list)
{
	auto* sv = new BStringView(name, text);
	BFont f(be_plain_font);
	f.SetSize(12.0f);
	sv->SetFont(&f);
	list.push_back(sv);
	return sv;
}

} // namespace

// ====== SystemInfoView ======

SystemInfoView::SystemInfoView()
	:
	BView("sysinfo_view", B_WILL_DRAW)
{
	SetViewColor(B_TRANSPARENT_COLOR);

	fHostCard = new CardFrameView("host_card", "System & Kernel");
	fHostLine = MakeInfoLabel("host", "Hostname: --", fLabels);
	fKernelLine = MakeInfoLabel("kernel", "Kernel: --", fLabels);
	fUptimeLine = MakeInfoLabel("uptime", "Uptime: --", fLabels);
	BLayoutBuilder::Group<>(fHostCard, B_VERTICAL, 6)
		.SetInsets(12, 30, 12, 10)
		.Add(fHostLine)
		.Add(fKernelLine)
		.Add(fUptimeLine)
		.End();

	fCpuCard = new CardFrameView("hw_card", "Processor & Memory");
	fCpuModelLine = MakeInfoLabel("cpu_model", "CPU: --", fLabels);
	fCpuCoresLine = MakeInfoLabel("cpu_cores", "Cores / Freq: --", fLabels);
	fMemLine = MakeInfoLabel("mem_info", "Memory: --", fLabels);
	BLayoutBuilder::Group<>(fCpuCard, B_VERTICAL, 6)
		.SetInsets(12, 30, 12, 10)
		.Add(fCpuModelLine)
		.Add(fCpuCoresLine)
		.Add(fMemLine)
		.End();

	fNetCard = new CardFrameView("net_info_card", "Network Interfaces");
	fNetSummaryLine = MakeInfoLabel("net_sum", "Interfaces: --", fLabels);
	BLayoutBuilder::Group<>(fNetCard, B_VERTICAL, 6)
		.SetInsets(12, 30, 12, 10)
		.Add(fNetSummaryLine)
		.End();

	BLayoutBuilder::Group<>(this, B_VERTICAL, 10)
		.SetInsets(10, 8, 10, 8)
		.Add(fHostCard)
		.Add(fCpuCard)
		.Add(fNetCard)
		.AddGlue()
		.End();
}

void SystemInfoView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	if (!palette)
		return;
	fHostCard->SetPalette(palette);
	fCpuCard->SetPalette(palette);
	fNetCard->SetPalette(palette);
	for (auto* sv : fLabels) {
		sv->SetViewColor(palette->cardBg);
		sv->SetLowColor(palette->cardBg);
		sv->SetHighColor(palette->textPrimary);
		sv->Invalidate();
	}
	Invalidate();
}

void SystemInfoView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;
	SetHighColor(fPalette->windowBg);
	FillRect(Bounds());
}

void SystemInfoView::UpdateSnapshot(const SystemSnapshot& snap)
{
	fHostLine->SetText(("Hostname: " + snap.hostname + "  (" + snap.arch + ")").c_str());
	fKernelLine->SetText(("Kernel: " + snap.kernelVersion).c_str());

	char buf[256];
	std::snprintf(buf, sizeof(buf), "Uptime: %s  |  Load: %.2f / %.2f / %.2f",
		FormatUptime(snap.uptimeSeconds).c_str(), snap.load1, snap.load5, snap.load15);
	fUptimeLine->SetText(buf);

	fCpuModelLine->SetText(("Processor: " + snap.cpuModel).c_str());
	std::snprintf(buf, sizeof(buf), "Logical Processors: %u  |  Current Speed: %.0f MHz",
		snap.logicalCores, snap.cpuFreqMHz);
	fCpuCoresLine->SetText(buf);

	std::string mem = "RAM: " + FormatBytes(snap.memUsedBytes) + " used / "
		+ FormatBytes(snap.memTotalBytes) + " total  |  Swap: "
		+ FormatBytes(snap.swapUsedBytes) + " / " + FormatBytes(snap.swapTotalBytes);
	fMemLine->SetText(mem.c_str());

	std::string ifs;
	for (size_t i = 0; i < snap.netInterfaces.size(); ++i) {
		if (i > 0)
			ifs += ", ";
		ifs += snap.netInterfaces[i].name;
	}
	if (ifs.empty())
		ifs = "none";
	fNetSummaryLine->SetText(("Active Interfaces: " + ifs).c_str());
}

// ====== DiskSpaceView ======

DiskSpaceView::DiskSpaceView()
	:
	BView("disk_space_view", B_WILL_DRAW)
{
	SetViewColor(B_TRANSPARENT_COLOR);
	fListView = new BColumnListView("mounts_list", 0, B_FANCY_BORDER, true);
	fListView->AddColumn(new BStringColumn("Mount Point", 160, 80, 320, B_TRUNCATE_END), 0);
	fListView->AddColumn(new BStringColumn("Device", 150, 80, 300, B_TRUNCATE_END), 1);
	fListView->AddColumn(new BStringColumn("FS", 70, 50, 120, B_TRUNCATE_END), 2);
	fListView->AddColumn(new BStringColumn("Total", 90, 60, 140, B_TRUNCATE_END, B_ALIGN_RIGHT), 3);
	fListView->AddColumn(new BStringColumn("Used", 90, 60, 140, B_TRUNCATE_END, B_ALIGN_RIGHT), 4);
	fListView->AddColumn(new BStringColumn("Available", 90, 60, 140, B_TRUNCATE_END, B_ALIGN_RIGHT), 5);
	fListView->AddColumn(new BStringColumn("Used %", 70, 50, 110, B_TRUNCATE_END, B_ALIGN_RIGHT), 6);

	BLayoutBuilder::Group<>(this, B_VERTICAL, 8)
		.SetInsets(10, 8, 10, 8)
		.Add(fListView, 1.0f)
		.End();
}

void DiskSpaceView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	if (!palette)
		return;
	fListView->SetColor(B_COLOR_BACKGROUND, palette->cardBg);
	fListView->SetColor(B_COLOR_TEXT, palette->textPrimary);
	fListView->SetColor(B_COLOR_ROW_DIVIDER, palette->gridLine);
	fListView->SetColor(B_COLOR_SELECTION, palette->selectionBg);
	fListView->SetColor(B_COLOR_SELECTION_TEXT, palette->selectionText);
	fListView->Invalidate();
	Invalidate();
}

void DiskSpaceView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;
	SetHighColor(fPalette->windowBg);
	FillRect(Bounds());
}

void DiskSpaceView::UpdateSnapshot(const SystemSnapshot& snap)
{
	std::string shown;
	for (const auto& m : snap.mounts) {
		shown += m.mountPoint + '\n' + m.device + '\n' + FormatBytes(m.totalBytes) + '\n'
			+ FormatBytes(m.usedBytes) + '\n' + FormatBytes(m.availBytes) + '\n';
	}
	if (shown == fShown)
		return;
	fShown = shown;

	fListView->Clear();
	for (const auto& m : snap.mounts) {
		auto* row = new BRow();
		row->SetField(new BStringField(m.mountPoint.c_str()), 0);
		row->SetField(new BStringField(m.device.c_str()), 1);
		row->SetField(new BStringField(m.fsType.c_str()), 2);
		row->SetField(new BStringField(FormatBytes(m.totalBytes).c_str()), 3);
		row->SetField(new BStringField(FormatBytes(m.usedBytes).c_str()), 4);
		row->SetField(new BStringField(FormatBytes(m.availBytes).c_str()), 5);
		char pct[16];
		std::snprintf(pct, sizeof(pct), "%.1f%%", m.usedPercent);
		row->SetField(new BStringField(pct), 6);
		fListView->AddRow(row);
	}
}

// ====== ServicesView ======

ServicesView::ServicesView()
	:
	BView("services_view", B_WILL_DRAW)
{
	SetViewColor(B_TRANSPARENT_COLOR);
	fListView = new BColumnListView("services_list", 0, B_FANCY_BORDER, true);
	fListView->AddColumn(new BStringColumn("Service", 200, 100, 350, B_TRUNCATE_END), 0);
	fListView->AddColumn(new BStringColumn("Status", 100, 70, 160, B_TRUNCATE_END), 1);
	fListView->AddColumn(new BStringColumn("Detail", 220, 100, 400, B_TRUNCATE_END), 2);

	BLayoutBuilder::Group<>(this, B_VERTICAL, 8)
		.SetInsets(10, 8, 10, 8)
		.Add(fListView, 1.0f)
		.End();
}

void ServicesView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	if (!palette)
		return;
	fListView->SetColor(B_COLOR_BACKGROUND, palette->cardBg);
	fListView->SetColor(B_COLOR_TEXT, palette->textPrimary);
	fListView->SetColor(B_COLOR_ROW_DIVIDER, palette->gridLine);
	fListView->SetColor(B_COLOR_SELECTION, palette->selectionBg);
	fListView->SetColor(B_COLOR_SELECTION_TEXT, palette->selectionText);
	fListView->Invalidate();
	Invalidate();
}

void ServicesView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;
	SetHighColor(fPalette->windowBg);
	FillRect(Bounds());
}

void ServicesView::UpdateSnapshot(const SystemSnapshot& snap)
{
	std::string shown;
	for (const auto& s : snap.services)
		shown += s.name + '\n' + s.detail + (s.running ? "\n1\n" : "\n0\n");
	if (shown == fShown)
		return;
	fShown = shown;

	fListView->Clear();
	for (const auto& s : snap.services) {
		auto* row = new BRow();
		row->SetField(new BStringField(s.name.c_str()), 0);
		row->SetField(new BStringField(s.running ? "running" : "exited"), 1);
		row->SetField(new BStringField(s.detail.c_str()), 2);
		fListView->AddRow(row);
	}
}

// ====== SettingsView ======

SettingsView::SettingsView(BHandler* target)
	:
	BView("settings_view", B_WILL_DRAW),
	fTarget(target)
{
	SetViewColor(B_TRANSPARENT_COLOR);

	fAppearanceCard = new CardFrameView("appearance_card", "Appearance & Theme");
	auto* themeMenu = new BPopUpMenu("Theme");
	for (int i = 0; i < kThemeCount; ++i) {
		auto* msg = new BMessage(MSG_SET_THEME);
		msg->AddInt32("theme", i);
		themeMenu->AddItem(new BMenuItem(ThemeName(static_cast<ThemeId>(i)), msg));
	}
	fThemeField = new BMenuField("theme_field", nullptr, themeMenu);
	fGlowCheck = new BCheckBox("glow_check", nullptr,
		new BMessage(MSG_TOGGLE_GLOW));

	BLayoutBuilder::Group<>(fAppearanceCard, B_VERTICAL, 8)
		.SetInsets(12, 30, 12, 12)
		.AddGroup(B_HORIZONTAL, 8)
			.Add(MakeInfoLabel("theme_label", "Color Theme:", fLabels), 0.0f)
			.Add(fThemeField, 1.0f)
		.End()
		.AddGroup(B_HORIZONTAL, 4)
			.Add(fGlowCheck, 0.0f)
			.Add(MakeInfoLabel("glow_label", "Phosphor glow on meters and graphs", fLabels), 0.0f)
			.AddGlue()
		.End()
		.End();

	fSamplingCard = new CardFrameView("sampling_card", "Telemetry Sampling");
	auto* intMenu = new BPopUpMenu("Interval");
	const int32 intervals[] = {500, 1000, 2000};
	const char* labels[] = {"Fast (500 ms)", "Normal (1000 ms)", "Low Overhead (2000 ms)"};
	for (int i = 0; i < 3; ++i) {
		auto* msg = new BMessage(MSG_SET_INTERVAL);
		msg->AddInt32("interval", intervals[i]);
		intMenu->AddItem(new BMenuItem(labels[i], msg));
	}
	fIntervalField = new BMenuField("interval_field", nullptr, intMenu);
	fNoteLabel = new BStringView("settings_note",
		"Settings are saved automatically to your Kanso user settings directory.");

	BLayoutBuilder::Group<>(fSamplingCard, B_VERTICAL, 8)
		.SetInsets(12, 30, 12, 12)
		.AddGroup(B_HORIZONTAL, 8)
			.Add(MakeInfoLabel("interval_label", "Refresh Interval:", fLabels), 0.0f)
			.Add(fIntervalField, 1.0f)
		.End()
		.Add(fNoteLabel)
		.End();

	BLayoutBuilder::Group<>(this, B_VERTICAL, 10)
		.SetInsets(10, 8, 10, 8)
		.Add(fAppearanceCard)
		.Add(fSamplingCard)
		.AddGlue()
		.End();
}

void SettingsView::AttachedToWindow()
{
	BView::AttachedToWindow();
	fThemeField->Menu()->SetTargetForItems(fTarget);
	fGlowCheck->SetTarget(fTarget);
	fIntervalField->Menu()->SetTargetForItems(fTarget);
}

void SettingsView::SyncState(ThemeId themeId, bool glow, int32 intervalMs)
{
	if (auto* item = fThemeField->Menu()->ItemAt(static_cast<int32>(themeId)))
		item->SetMarked(true);
	fGlowCheck->SetValue(glow ? B_CONTROL_ON : B_CONTROL_OFF);
	int32 idx = (intervalMs <= 500) ? 0 : ((intervalMs >= 2000) ? 2 : 1);
	if (auto* item = fIntervalField->Menu()->ItemAt(idx))
		item->SetMarked(true);
}

void SettingsView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	if (!palette)
		return;
	fAppearanceCard->SetPalette(palette);
	fSamplingCard->SetPalette(palette);
	// Control labels are always drawn in the system's panel text color, so
	// the texts are separate views that follow the theme.
	for (auto* label : fLabels) {
		label->SetViewColor(palette->cardBg);
		label->SetLowColor(palette->cardBg);
		label->SetHighColor(palette->textPrimary);
		label->Invalidate();
	}
	BMenuField* fields[] = {fThemeField, fIntervalField};
	for (auto* field : fields) {
		field->SetViewColor(palette->cardBg);
		field->SetLowColor(palette->cardBg);
		field->Invalidate();
	}
	fNoteLabel->SetViewColor(palette->cardBg);
	fNoteLabel->SetLowColor(palette->cardBg);
	fNoteLabel->SetHighColor(palette->textSecondary);
	fGlowCheck->SetViewColor(palette->cardBg);
	fGlowCheck->SetLowColor(palette->cardBg);
	fGlowCheck->SetHighColor(palette->textPrimary);
	Invalidate();
}

void SettingsView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;
	SetHighColor(fPalette->windowBg);
	FillRect(Bounds());
}
