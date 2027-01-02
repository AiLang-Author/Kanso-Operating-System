/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include "OverviewView.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/sysinfo.h>
#include <sys/utsname.h>

#include <algorithm>
#include <fstream>
#include <string>

#include <Alert.h>
#include <Button.h>
#include <Catalog.h>
#include <ControlLook.h>
#include <DurationFormat.h>
#include <LayoutBuilder.h>
#include <Message.h>
#include <Roster.h>
#include <String.h>
#include <StringForSize.h>
#include <StringView.h>

#include "SysfsDevices.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "OverviewView"


static const uint32 kMsgDevices = 'abDv';
static const uint32 kMsgLoad = 'abLd';
static const uint32 kMsgUpdates = 'abUp';


// A bar from empty to full, with the number in words next to it.
class MeterView : public BView {
public:
	MeterView(const char* name)
		:
		BView(name, B_WILL_DRAW | B_FULL_UPDATE_ON_RESIZE),
		fPart(0)
	{
		SetViewUIColor(B_PANEL_BACKGROUND_COLOR);
		float height = ceilf(be_plain_font->Size() * 1.2f);
		SetExplicitMinSize(BSize(be_plain_font->Size() * 14, height));
		SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, height));
		fText = new BStringView(name, "");
		fText->SetExplicitMinSize(BSize(
			be_plain_font->StringWidth("0000.00 GiB of 0000.00 GiB used"),
			B_SIZE_UNSET));
	}

	BStringView* Text() const { return fText; }

	void Set(double part, const char* text)
	{
		fPart = std::min(std::max(part, 0.0), 1.0);
		if (strcmp(text, fText->Text()) != 0)
			fText->SetText(text);
		Invalidate();
	}

	virtual void Draw(BRect update)
	{
		BRect rect = Bounds();
		be_control_look->DrawStatusBar(this, rect, update,
			ui_color(B_PANEL_BACKGROUND_COLOR), ui_color(B_STATUS_BAR_COLOR),
			rect.left + rect.Width() * fPart);
	}

private:
	double			fPart;
	BStringView*	fText;
};


/*!	The value of a `key: value` or `key=value` line, "" without one. */
static std::string
file_value(const char* path, const char* key, char separator)
{
	std::ifstream file(path);
	std::string line;
	size_t length = strlen(key);
	while (std::getline(file, line)) {
		if (line.compare(0, length, key) != 0)
			continue;
		size_t start = line.find(separator);
		if (start == std::string::npos
			|| line.find_first_not_of(" \t", length) != start) {
			continue;
		}
		line.erase(0, start + 1);
		line.erase(0, line.find_first_not_of(" \t\""));
		line.erase(line.find_last_not_of(" \t\"\r") + 1);
		return line;
	}
	return "";
}


static uint64
memory_value(const char* key)
{
	return strtoull(file_value("/proc/meminfo", key, ':').c_str(), NULL, 10)
		* 1024;
}


static BString
size_text(uint64 bytes)
{
	char text[64];
	return string_for_size(bytes, text, sizeof(text));
}


static BString
used_text(uint64 used, uint64 all)
{
	BString text(B_TRANSLATE_COMMENT("%used% of %all% used",
		"1.2 GiB of 8 GiB used"));
	text.ReplaceFirst("%used%", size_text(used));
	text.ReplaceFirst("%all%", size_text(all));
	return text;
}


static BString
version_text()
{
	BString text(file_value("/etc/os-release", "PRETTY_NAME", '=').c_str());
	if (text.IsEmpty())
		text = "Kanso OS";
	std::string build = file_value("/etc/os-release", "BUILD_ID", '=');
	if (!build.empty()) {
		BString part(B_TRANSLATE_COMMENT(" (build %build%)",
			"after the version"));
		part.ReplaceFirst("%build%", build.c_str());
		text << part;
	}
	return text;
}


static BString
kernel_text()
{
	struct utsname info;
	BString text;
	if (uname(&info) == 0)
		text << info.sysname << " " << info.release;
	return text;
}


static BString
processor_text()
{
	BString text(file_value("/proc/cpuinfo", "model name", ':').c_str());
	if (text.IsEmpty())
		text = B_TRANSLATE("Unknown");
	int threads = get_nprocs();
	if (threads > 1) {
		BString part(B_TRANSLATE_COMMENT(", %count% threads",
			"after the processor's name"));
		BString count;
		count << threads;
		part.ReplaceFirst("%count%", count);
		text << part;
	}
	return text;
}


static BString
graphics_text()
{
	BString text;
	for (const SysfsDevice& device : parse_sysfs_devices("/sys",
			"/usr/share/pci.ids.gz", "")) {
		if (device.category != kSysfsCatDisplay
			|| device.bus != kSysfsBusPci) {
			continue;
		}
		if (!text.IsEmpty())
			text << ", ";
		if (!device.manufacturer.empty()
			&& device.name.find(device.manufacturer) == std::string::npos) {
			text << device.manufacturer.c_str() << " ";
		}
		text << device.name.c_str();
	}
	return text.IsEmpty() ? BString(B_TRANSLATE("Unknown")) : text;
}


OverviewView::OverviewView()
	:
	BView(B_TRANSLATE("Overview"), B_WILL_DRAW | B_PULSE_NEEDED),
	fBusyTicks(0),
	fAllTicks(0),
	fNextDisk(0)
{
	SetViewUIColor(B_PANEL_BACKGROUND_COLOR);

	fUptime = new BStringView("uptime", "");
	fCpu = new MeterView("cpu");
	fMemory = new MeterView("memory use");
	fDisk = new MeterView("disk");

	const struct {
		const char*	label;
		BString		value;
	} kFacts[] = {
		{B_TRANSLATE("Version"), version_text()},
		{B_TRANSLATE("Kernel"), kernel_text()},
		{B_TRANSLATE("Processor"), processor_text()},
		{B_TRANSLATE("Graphics"), graphics_text()},
		{B_TRANSLATE("Memory"), size_text(memory_value("MemTotal"))}
	};

	BGridView* facts = new BGridView(B_USE_DEFAULT_SPACING,
		B_USE_SMALL_SPACING);
	BGridLayout* grid = facts->GridLayout();
	int32 row = 0;
	auto label = [&](const char* text) {
		BStringView* view = new BStringView(text, text);
		view->SetFont(be_bold_font);
		grid->AddView(view, 0, row);
	};
	for (const auto& fact : kFacts) {
		label(fact.label);
		BStringView* value = new BStringView(fact.label, fact.value);
		value->SetTruncation(B_TRUNCATE_END);
		value->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		value->SetToolTip(fact.value);
		grid->AddView(value, 1, row++, 2);
	}
	label(B_TRANSLATE("Time running"));
	fUptime->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
	grid->AddView(fUptime, 1, row++, 2);

	const struct {
		const char*	label;
		MeterView*	meter;
	} kMeters[] = {
		{B_TRANSLATE("Processor use"), fCpu},
		{B_TRANSLATE("Memory use"), fMemory},
		{B_TRANSLATE("System disk"), fDisk}
	};
	for (const auto& meter : kMeters) {
		label(meter.label);
		grid->AddView(meter.meter, 1, row);
		grid->AddView(meter.meter->Text(), 2, row++);
	}
	grid->SetColumnWeight(1, 1);
	grid->SetColumnWeight(2, 0);

	BLayoutBuilder::Group<>(this, B_VERTICAL)
		.SetInsets(B_USE_DEFAULT_SPACING)
		.Add(facts)
		.AddGlue()
		.AddGroup(B_HORIZONTAL)
			.Add(new BButton("devices", B_TRANSLATE("All devices"
				B_UTF8_ELLIPSIS), new BMessage(kMsgDevices)))
			.Add(new BButton("load", B_TRANSLATE("Open KansoTask"),
				new BMessage(kMsgLoad)))
			.Add(new BButton("updates", B_TRANSLATE("Check for updates"
				B_UTF8_ELLIPSIS), new BMessage(kMsgUpdates)))
			.AddGlue()
			.End();
}


void
OverviewView::AttachedToWindow()
{
	BView::AttachedToWindow();
	static_cast<BButton*>(FindView("devices"))->SetTarget(this);
	static_cast<BButton*>(FindView("load"))->SetTarget(this);
	static_cast<BButton*>(FindView("updates"))->SetTarget(this);
	Pulse();
}


void
OverviewView::MessageReceived(BMessage* message)
{
	status_t status = B_OK;
	switch (message->what) {
		case kMsgDevices:
		case kMsgUpdates:
		{
			// An argument opens the tab in a new window, the message in the
			// one that is open.
			const char* argument = message->what == kMsgUpdates
				? "update/system" : "devices/all";
			const char* kSettings = "application/x-vnd.Kanso-Settings";
			if (be_roster->IsRunning(kSettings)) {
				BMessage open('opTb');
				open.AddString("tab", argument);
				status = BMessenger(kSettings).SendMessage(&open);
			} else
				status = be_roster->Launch(kSettings, 1, &argument);
			break;
		}
		case kMsgLoad:
			status = be_roster->Launch("application/x-vnd.Kanso-KansoTask");
			if (status == B_ALREADY_RUNNING) {
				app_info info;
				status = be_roster->GetAppInfo(
					"application/x-vnd.Kanso-KansoTask", &info);
				if (status == B_OK)
					status = be_roster->ActivateApp(info.team);
			}
			break;
		default:
			BView::MessageReceived(message);
			return;
	}
	if (status != B_OK) {
		BString text(B_TRANSLATE("The program could not be opened: "));
		text << strerror(status);
		BAlert* alert = new BAlert("about", text, B_TRANSLATE("OK"), NULL,
			NULL, B_WIDTH_AS_USUAL, B_WARNING_ALERT);
		alert->SetFlags(alert->Flags() | B_CLOSE_ON_ESCAPE);
		alert->Go(NULL);
	}
}


void
OverviewView::Pulse()
{
	_ReadUptime();
	_ReadCpu();
	_ReadMemory();
	if (system_time() >= fNextDisk) {
		_ReadDisk();
		fNextDisk = system_time() + 10000000;
	}
}


void
OverviewView::_ReadCpu()
{
	// user nice system idle iowait irq softirq steal
	unsigned long long ticks[8] = {};
	FILE* file = fopen("/proc/stat", "re");
	if (file == NULL)
		return;
	int count = fscanf(file, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
		&ticks[0], &ticks[1], &ticks[2], &ticks[3], &ticks[4], &ticks[5],
		&ticks[6], &ticks[7]);
	fclose(file);
	if (count < 4)
		return;
	uint64 all = 0;
	for (unsigned long long one : ticks)
		all += one;
	uint64 busy = all - ticks[3] - ticks[4];
	// The first reading only says how it was since the start.
	if (fAllTicks != 0 && all > fAllTicks && busy >= fBusyTicks) {
		double part = double(busy - fBusyTicks) / (all - fAllTicks);
		BString text;
		text.SetToFormat("%d %%", int(part * 100 + 0.5));
		fCpu->Set(part, text);
	}
	fBusyTicks = busy;
	fAllTicks = all;
}


void
OverviewView::_ReadMemory()
{
	uint64 all = memory_value("MemTotal");
	uint64 available = memory_value("MemAvailable");
	if (all == 0 || available > all)
		return;
	fMemory->Set(double(all - available) / all,
		used_text(all - available, all));
}


void
OverviewView::_ReadDisk()
{
	struct statvfs info;
	if (statvfs("/data", &info) != 0 && statvfs("/", &info) != 0)
		return;
	uint64 all = (uint64)info.f_blocks * info.f_frsize;
	uint64 used = all - (uint64)info.f_bfree * info.f_frsize;
	if (all > 0)
		fDisk->Set(double(used) / all, used_text(used, all));
}


void
OverviewView::_ReadUptime()
{
	struct sysinfo info;
	if (sysinfo(&info) != 0)
		return;
	BString text;
	bigtime_t now = (bigtime_t)time(NULL) * 1000000;
	BDurationFormat().Format(text, now - (bigtime_t)info.uptime * 1000000,
		now);
	if (text != fUptime->Text())
		fUptime->SetText(text);
}
