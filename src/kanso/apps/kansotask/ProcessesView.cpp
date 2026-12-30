/*
 * Copyright 2026 Kanso OS Contributors
 * Distributed under the terms of the MIT License.
 */
#include "ProcessesView.h"
#include "FormatUtils.h"

#include <Alert.h>
#include <ColumnTypes.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <Message.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <map>
#include <signal.h>
#include <sstream>
#include <sys/syscall.h>
#include <unistd.h>

static const uint32 MSG_FILTER_CHANGED = 'pFLT';
static const uint32 MSG_PROC_SELECTED = 'pSEL';
static const uint32 MSG_END_TASK = 'pEND';
static const uint32 MSG_KILL_TASK = 'pKIL';

namespace {

class NumericField : public BStringField {
public:
	NumericField(const char* text, double val)
		:
		BStringField(text),
		fValue(val)
	{
	}
	double Value() const { return fValue; }
private:
	double fValue;
};

class NumericColumn : public BStringColumn {
public:
	NumericColumn(const char* title, float width, float minWidth, float maxWidth,
		alignment align = B_ALIGN_RIGHT)
		:
		BStringColumn(title, width, minWidth, maxWidth, B_TRUNCATE_END, align)
	{
	}

	int CompareFields(BField* field1, BField* field2) override
	{
		double v1 = static_cast<NumericField*>(field1)->Value();
		double v2 = static_cast<NumericField*>(field2)->Value();
		if (v1 < v2) return -1;
		if (v1 > v2) return 1;
		return 0;
	}
};

class ProcessRow : public BRow {
public:
	ProcessRow(int32_t pid, uint64_t startTicks)
		:
		BRow(),
		fPid(pid),
		fStartTicks(startTicks)
	{
	}
	int32_t Pid() const { return fPid; }
	uint64_t StartTicks() const { return fStartTicks; }

	// Both return true when the shown value changed.
	bool SetText(const std::string& text, int32 index)
	{
		auto* old = static_cast<BStringField*>(GetField(index));
		if (old != nullptr && text == old->String())
			return false;
		SetField(new BStringField(text.c_str()), index);
		return true;
	}
	bool SetNumber(const std::string& text, double value, int32 index)
	{
		auto* old = static_cast<NumericField*>(GetField(index));
		if (old != nullptr && old->Value() == value && text == old->String())
			return false;
		SetField(new NumericField(text.c_str(), value), index);
		return true;
	}

private:
	int32_t fPid;
	uint64_t fStartTicks;
};

std::string FormatPercent(double value)
{
	char buf[16];
	std::snprintf(buf, sizeof(buf), "%.1f%%", value);
	return buf;
}

// The start time in /proc/<pid>/stat, or 0. With the PID it names one process.
uint64_t ReadStartTicks(pid_t pid)
{
	std::ifstream file("/proc/" + std::to_string(pid) + "/stat");
	std::string line;
	std::getline(file, line);
	size_t end = line.rfind(')');
	if (end == std::string::npos)
		return 0;
	std::istringstream fields(line.substr(end + 1));
	std::string field;
	const int kStartTimeField = 20;
	for (int i = 0; i < kStartTimeField; ++i) {
		if (!(fields >> field))
			return 0;
	}
	return std::strtoull(field.c_str(), nullptr, 10);
}

bool ContainsCaseInsensitive(const std::string& haystack, const char* needle)
{
	if (!needle || !*needle)
		return true;
	std::string n(needle);
	auto it = std::search(
		haystack.begin(), haystack.end(),
		n.begin(), n.end(),
		[](char a, char b) {
			return std::tolower(static_cast<unsigned char>(a))
				== std::tolower(static_cast<unsigned char>(b));
		});
	return it != haystack.end();
}

void ShowSignalError(int error)
{
	const char* text = strerror(error);
	if (error == ESRCH)
		text = "The process has already exited.";
	else if (error == EPERM)
		text = "This process belongs to another user or to the system. "
			"You are not allowed to end it.";
	auto* alert = new BAlert("Signal Failed", text, "OK", nullptr, nullptr,
		B_WIDTH_AS_USUAL, B_STOP_ALERT);
	alert->Go();
}

BStringView* MakeInspLabel(const char* name, const char* text, float size, bool bold,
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

ProcessesView::ProcessesView()
	:
	BView("processes_view", B_WILL_DRAW)
{
	SetViewColor(B_TRANSPARENT_COLOR);

	fFilterControl = new BTextControl("filter", nullptr, "", new BMessage(MSG_FILTER_CHANGED));
	// A separate view: a control's own label ignores the theme's text color.
	fFilterLabel = new BStringView("filter_label", "Filter:");
	fFilterControl->SetModificationMessage(new BMessage(MSG_FILTER_CHANGED));
	fFilterControl->SetToolTip("Filter processes by name, user, or PID");

	fEndTaskBtn = new BButton("end_task", "End Task", new BMessage(MSG_END_TASK));
	fEndTaskBtn->SetToolTip("Send SIGTERM to the selected process");
	fEndTaskBtn->SetEnabled(false);

	fKillTaskBtn = new BButton("kill_task", "Force Kill", new BMessage(MSG_KILL_TASK));
	fKillTaskBtn->SetToolTip("Send SIGKILL to immediately terminate the selected process");
	fKillTaskBtn->SetEnabled(false);

	fListView = new BColumnListView("proc_list", 0, B_FANCY_BORDER, true);
	fListView->SetSelectionMode(B_SINGLE_SELECTION_LIST);
	fListView->SetSelectionMessage(new BMessage(MSG_PROC_SELECTED));

	fListView->AddColumn(new BStringColumn("Name", 180, 90, 400, B_TRUNCATE_END), 0);
	fListView->AddColumn(new NumericColumn("PID", 68, 50, 110, B_ALIGN_RIGHT), 1);
	fListView->AddColumn(new BStringColumn("Status", 86, 60, 140, B_TRUNCATE_END), 2);
	fListView->AddColumn(new BStringColumn("User", 96, 60, 180, B_TRUNCATE_END), 3);
	fListView->AddColumn(new NumericColumn("CPU %", 78, 55, 120, B_ALIGN_RIGHT), 4);
	fListView->AddColumn(new NumericColumn("Memory", 96, 70, 160, B_ALIGN_RIGHT), 5);
	fListView->AddColumn(new NumericColumn("Threads", 68, 50, 100, B_ALIGN_RIGHT), 6);

	fListView->SetSortColumn(fListView->ColumnAt(4), false, false);

	// Bottom inspector card
	fInspectorCard = new CardFrameView("proc_inspector", "Process Inspector");
	fInspTitle = MakeInspLabel("insp_title", "Select a process", 12.5f, true, fThemedLabels);
	fInspCmdline = MakeInspLabel("insp_cmd", "", 10.5f, false, fThemedLabels);
	fInspIdentity = MakeInspLabel("insp_id", "Identity: --", 11.0f, false, fThemedLabels);
	fInspProcessor = MakeInspLabel("insp_cpu", "Processor: --", 11.0f, false, fThemedLabels);
	fInspMemory = MakeInspLabel("insp_mem", "Memory: --", 11.0f, false, fThemedLabels);
	fInspDisk = MakeInspLabel("insp_io", "Disk I/O: --", 11.0f, false, fThemedLabels);

	BLayoutBuilder::Group<>(fInspectorCard, B_VERTICAL, 4)
		.SetInsets(10, 28, 10, 8)
		.Add(fInspTitle)
		.Add(fInspCmdline)
		.AddGrid(14.0f, 4.0f)
			.Add(fInspIdentity, 0, 0)
			.Add(fInspProcessor, 1, 0)
			.Add(fInspMemory, 0, 1)
			.Add(fInspDisk, 1, 1)
		.End()
		.End();

	BLayoutBuilder::Group<>(this, B_VERTICAL, 8)
		.SetInsets(10, 8, 10, 8)
		.AddGroup(B_HORIZONTAL, 8)
			.Add(fFilterLabel, 0.0f)
			.Add(fFilterControl, 1.0f)
			.Add(fEndTaskBtn, 0.0f)
			.Add(fKillTaskBtn, 0.0f)
		.End()
		.Add(fListView, 1.0f)
		.Add(fInspectorCard, 0.0f)
		.End();
}

void ProcessesView::AttachedToWindow()
{
	BView::AttachedToWindow();
	fFilterControl->SetTarget(this);
	fEndTaskBtn->SetTarget(this);
	fKillTaskBtn->SetTarget(this);
	fListView->SetTarget(this);
}

void ProcessesView::SetPalette(const ThemePalette* palette)
{
	fPalette = palette;
	if (!palette)
		return;

	fFilterLabel->SetViewColor(palette->windowBg);
	fFilterLabel->SetLowColor(palette->windowBg);
	fFilterLabel->SetHighColor(palette->textPrimary);
	fFilterLabel->Invalidate();

	fInspectorCard->SetPalette(palette);
	fListView->SetColor(B_COLOR_BACKGROUND, palette->cardBg);
	fListView->SetColor(B_COLOR_TEXT, palette->textPrimary);
	fListView->SetColor(B_COLOR_ROW_DIVIDER, palette->gridLine);
	fListView->SetColor(B_COLOR_SELECTION, palette->selectionBg);
	fListView->SetColor(B_COLOR_SELECTION_TEXT, palette->selectionText);
	fListView->Invalidate();

	for (auto* sv : fThemedLabels) {
		sv->SetViewColor(palette->cardBg);
		sv->SetLowColor(palette->cardBg);
		sv->SetHighColor(palette->textPrimary);
		sv->Invalidate();
	}
	Invalidate();
}

void ProcessesView::Draw(BRect /*updateRect*/)
{
	if (!fPalette)
		return;
	SetHighColor(fPalette->windowBg);
	FillRect(Bounds());
}

void ProcessesView::UpdateSnapshot(const SystemSnapshot& snap)
{
	fLastProcesses = snap.processes;
	RebuildRows();
	UpdateInspector();
}

bool ProcessesView::MatchesFilter(const ProcessSample& p) const
{
	const char* filter = fFilterText.String();
	return ContainsCaseInsensitive(p.name, filter)
		|| ContainsCaseInsensitive(p.user, filter)
		|| ContainsCaseInsensitive(p.cmdline, filter)
		|| std::to_string(p.pid).find(filter) != std::string::npos;
}

// Rows are kept and updated in place, so the selection and the scroll
// position survive a refresh.
void ProcessesView::RebuildRows()
{
	std::map<int32_t, const ProcessSample*> wanted;
	for (const auto& p : fLastProcesses) {
		if (MatchesFilter(p))
			wanted[p.pid] = &p;
	}

	// UpdateRow() sorts the list, so take the rows before changing any.
	std::vector<ProcessRow*> rows;
	for (int32 i = 0; i < fListView->CountRows(); ++i)
		rows.push_back(static_cast<ProcessRow*>(fListView->RowAt(i)));

	std::vector<ProcessRow*> changed;
	for (auto* row : rows) {
		auto it = wanted.find(row->Pid());
		if (it != wanted.end() && it->second->startTicks == row->StartTicks()) {
			if (FillRow(row, *it->second))
				changed.push_back(row);
			wanted.erase(it);
			continue;
		}
		if (row->Pid() == fSelectedPid)
			fSelectedPid = -1;
		fListView->RemoveRow(row);
		delete row;
	}

	for (auto* row : changed)
		fListView->UpdateRow(row);

	for (const auto& entry : wanted) {
		auto* row = new ProcessRow(entry.first, entry.second->startTicks);
		FillRow(row, *entry.second);
		fListView->AddRow(row);
	}

	fEndTaskBtn->SetEnabled(fSelectedPid > 0);
	fKillTaskBtn->SetEnabled(fSelectedPid > 0);
}

bool ProcessesView::FillRow(BRow* base, const ProcessSample& p)
{
	auto* row = static_cast<ProcessRow*>(base);
	bool changed = row->SetText(p.name, 0);
	changed |= row->SetNumber(std::to_string(p.pid), p.pid, 1);
	changed |= row->SetText(p.state, 2);
	changed |= row->SetText(p.user, 3);
	// Most processes use no CPU. The PID breaks the tie, so that their rows do
	// not change places at every refresh.
	const double kTieBreak = 1e-9;
	changed |= row->SetNumber(FormatPercent(p.cpuPercent), p.cpuPercent - p.pid * kTieBreak, 4);
	changed |= row->SetNumber(FormatBytes(p.rssBytes), static_cast<double>(p.rssBytes), 5);
	changed |= row->SetNumber(std::to_string(p.threads), p.threads, 6);
	return changed;
}

const ProcessSample* ProcessesView::FindSelectedProcess() const
{
	if (fSelectedPid <= 0)
		return nullptr;
	for (const auto& p : fLastProcesses) {
		if (p.pid == fSelectedPid)
			return &p;
	}
	return nullptr;
}

void ProcessesView::UpdateInspector()
{
	const ProcessSample* p = FindSelectedProcess();
	if (!p) {
		fInspTitle->SetText("Select a process to inspect");
		fInspCmdline->SetText("");
		fInspIdentity->SetText("Identity: --");
		fInspProcessor->SetText("Processor: --");
		fInspMemory->SetText("Memory: --");
		fInspDisk->SetText("Disk I/O: --");
		return;
	}

	char buf[256];
	std::snprintf(buf, sizeof(buf), "%s (PID %d)", p->name.c_str(), p->pid);
	fInspTitle->SetText(buf);

	BString cmd(p->cmdline.empty() ? "(kernel thread or empty cmdline)" : p->cmdline.c_str());
	if (cmd.Length() > 120) {
		cmd.Truncate(117);
		cmd.Append("...");
	}
	fInspCmdline->SetText(cmd.String());

	std::snprintf(buf, sizeof(buf), "Identity: Parent %d  |  User %s  |  State %s",
		p->ppid, p->user.c_str(), p->state.c_str());
	fInspIdentity->SetText(buf);

	std::snprintf(buf, sizeof(buf), "Processor: %.1f%%  |  Threads %d  |  Priority %d",
		p->cpuPercent, p->threads, p->priority);
	fInspProcessor->SetText(buf);

	std::string memStr = "Memory: RSS " + FormatBytes(p->rssBytes)
		+ "  |  Virtual " + FormatBytes(p->vmSizeBytes);
	fInspMemory->SetText(memStr.c_str());

	std::string ioStr = "Disk I/O: Read " + FormatRate(p->readBytesPerSec)
		+ "  |  Write " + FormatRate(p->writeBytesPerSec);
	fInspDisk->SetText(ioStr.c_str());
}

void ProcessesView::SendSignalToSelected(int sig)
{
	const ProcessSample* p = FindSelectedProcess();
	if (!p)
		return;

	if (p->pid == getpid()) {
		auto* alert = new BAlert("KansoTask",
			"Cannot terminate KansoTask from its own process list.",
			"OK", nullptr, nullptr, B_WIDTH_AS_USUAL, B_INFO_ALERT);
		alert->Go();
		return;
	}

	// The pidfd holds on to this process while the question is open, so a
	// new process that gets the same PID is never signalled.
	int pidfd = static_cast<int>(syscall(SYS_pidfd_open, p->pid, 0));
	if (pidfd < 0) {
		ShowSignalError(errno);
		return;
	}
	if (ReadStartTicks(p->pid) != p->startTicks) {
		close(pidfd);
		ShowSignalError(ESRCH);
		return;
	}

	char msg[256];
	const char* action = (sig == SIGKILL) ? "Force Kill (SIGKILL)" : "End Task (SIGTERM)";
	std::snprintf(msg, sizeof(msg),
		"%s process \"%s\" (PID %d)? Unsaved work in that process may be lost.",
		action, p->name.c_str(), p->pid);

	auto* alert = new BAlert("Confirm Process Action", msg,
		"Cancel", action, nullptr, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
	if (alert->Go() != 1) {
		close(pidfd);
		return;
	}

	int result = static_cast<int>(syscall(SYS_pidfd_send_signal, pidfd, sig, nullptr, 0));
	int error = errno;
	close(pidfd);
	if (result != 0)
		ShowSignalError(error);
}

void ProcessesView::MessageReceived(BMessage* msg)
{
	switch (msg->what) {
		case MSG_FILTER_CHANGED:
			fFilterText = fFilterControl->Text();
			RebuildRows();
			UpdateInspector();
			break;

		case MSG_PROC_SELECTED: {
			BRow* sel = fListView->CurrentSelection();
			fSelectedPid = sel ? static_cast<ProcessRow*>(sel)->Pid() : -1;
			bool hasSel = (fSelectedPid > 0);
			fEndTaskBtn->SetEnabled(hasSel);
			fKillTaskBtn->SetEnabled(hasSel);
			UpdateInspector();
			break;
		}

		case MSG_END_TASK:
			SendSignalToSelected(SIGTERM);
			break;

		case MSG_KILL_TASK:
			SendSignalToSelected(SIGKILL);
			break;

		default:
			BView::MessageReceived(msg);
			break;
	}
}
