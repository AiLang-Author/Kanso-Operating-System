/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <errno.h>
#include <map>
#include <math.h>
#include <mutex>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <Catalog.h>
#include <InterfaceDefs.h>
#include <Deskbar.h>
#include <Directory.h>
#include <Entry.h>
#include <FindDirectory.h>
#include <KansoSessionPaths.h>
#include <MediaSounds.h>
#include <Path.h>

#include "MixerControl.h"
#include "OpenProgram.h"
#include "PwDeviceList.h"
#include "Setting.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SoundPage"


static const char* const kAutomatic = "(automatic)";
static const char* const kNoSound = "(none)";


struct SoundState {
	std::mutex			lock;
	std::vector<Choice>	outputs;
	std::vector<Choice>	inputs;
	BString				output;
	BString				input;
	BString				volume;
};


typedef std::shared_ptr<SoundState> SoundRef;
typedef void (*FindNodes)(BObjectList<dormant_node_info, true>&);


static std::vector<Choice>
find_nodes(FindNodes find)
{
	BObjectList<dormant_node_info, true> nodes(8);
	find(nodes);
	std::vector<Choice> list;
	for (int32 i = 0; i < nodes.CountItems(); i++) {
		const char* name = PwDeviceList::NodeNameFromInfo(nodes.ItemAt(i));
		if (name == NULL)
			continue;
		Choice choice;
		choice.value = name;
		choice.label = nodes.ItemAt(i)->name;
		list.push_back(choice);
	}
	return list;
}


static void
read_sound(SoundState& state)
{
	std::vector<Choice> outputs = find_nodes(PwDeviceList::FindAudioSinks);
	std::vector<Choice> inputs = find_nodes(PwDeviceList::FindAudioSources);
	Choice automatic;
	automatic.value = kAutomatic;
	automatic.label = B_TRANSLATE("Automatic");
	outputs.insert(outputs.begin(), automatic);
	if (!inputs.empty())
		inputs.insert(inputs.begin(), automatic);

	BString output = PwDeviceList::HasChosenSink()
		? PwDeviceList::GetDefaultSink().c_str() : kAutomatic;
	BString input = PwDeviceList::GetDefaultSource().c_str();
	if (input.IsEmpty() && !inputs.empty())
		input = kAutomatic;
	BString volume;
	float value = 0;
	MixerControl mixer;
	if (mixer.Connect(&value))
		volume = number((int64)roundf(value * 100));

	std::lock_guard<std::mutex> guard(state.lock);
	state.outputs = outputs;
	state.inputs = inputs;
	state.output = output;
	state.input = input;
	state.volume = volume;
}


// The events file media_server reads: one "name=path" a line.
static std::map<std::string, std::string>
read_events()
{
	std::map<std::string, std::string> events;
	FILE* file = fopen(kanso_session::AudioFile("sounds").c_str(), "r");
	if (file == NULL)
		return events;
	char line[1200];
	while (fgets(line, sizeof(line), file) != NULL) {
		line[strcspn(line, "\r\n")] = '\0';
		char* split = strchr(line, '=');
		if (split != NULL && split != line)
			events[std::string(line, split - line)] = split + 1;
	}
	fclose(file);
	return events;
}


static status_t
write_event(const std::string& name, const std::string& path)
{
	std::map<std::string, std::string> events = read_events();
	if (path.empty())
		events.erase(name);
	else
		events[name] = path;

	mkdir(kanso_session::AudioDir().c_str(), 0700);
	std::string target = kanso_session::AudioFile("sounds");
	std::string fresh = kanso_session::AudioFile("sounds.kanso-new");
	FILE* file = fopen(fresh.c_str(), "w");
	if (file == NULL)
		return B_FROM_POSIX_ERROR(errno);
	for (const auto& event : events)
		fprintf(file, "%s=%s\n", event.first.c_str(), event.second.c_str());
	if (fclose(file) != 0 || rename(fresh.c_str(), target.c_str()) != 0) {
		status_t status = B_FROM_POSIX_ERROR(errno);
		unlink(fresh.c_str());
		return status;
	}
	return B_OK;
}


static BString
file_label(const std::string& path)
{
	size_t slash = path.rfind('/');
	return (slash == std::string::npos ? path : path.substr(slash + 1))
		.c_str();
}


/*!	No sound, the files in the sound folders, and the one in use. */
static std::vector<Choice>
sound_choices(const std::string& event)
{
	std::vector<Choice> list = choices_of({kNoSound, B_TRANSLATE("None")});
	std::string now = read_events()[event];
	bool known = now.empty();
	const directory_which kFolders[] = {
		B_SYSTEM_SOUNDS_DIRECTORY, B_USER_SOUNDS_DIRECTORY
	};
	for (directory_which folder : kFolders) {
		BPath path;
		if (find_directory(folder, &path) != B_OK)
			continue;
		BDirectory directory(path.Path());
		BEntry entry;
		while (directory.GetNextEntry(&entry, true) == B_OK) {
			if (!entry.IsFile() || entry.GetPath(&path) != B_OK)
				continue;
			Choice choice;
			choice.value = path.Path();
			choice.label = file_label(path.Path());
			known = known || now == path.Path();
			list.push_back(choice);
		}
	}
	if (!known) {
		Choice choice;
		choice.value = now.c_str();
		choice.label = file_label(now);
		list.push_back(choice);
	}
	return list;
}


Page
make_sound_page()
{
	Page page;
	page.id = "sound";
	page.name = B_TRANSLATE("Sound & Video");

	{
		Tab& tab = page.Add("sound", B_TRANSLATE("Sound"));
		SoundRef state = std::make_shared<SoundState>();
		tab.refresh = 4000000;
		tab.load = [state]() -> std::function<void()> {
			read_sound(*state);
			return std::function<void()>();
		};

		Setting& output = tab.Add(kPick, B_TRANSLATE("Audio output"), kSlow);
		output.choices = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return state->outputs;
		};
		output.get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return BString(state->output);
		};
		output.set = [state](const BString& value) -> status_t {
			PwDeviceList::SetChosenSink(
				value == kAutomatic ? NULL : value.String());
			std::lock_guard<std::mutex> guard(state->lock);
			state->output = value;
			return B_OK;
		};

		Setting& volume = tab.Add(kRange, B_TRANSLATE("Output volume"),
			kSlow);
		volume.minLabel = B_TRANSLATE("Quiet");
		volume.maxLabel = B_TRANSLATE("Loud");
		volume.get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return BString(state->volume);
		};
		volume.set = [state](const BString& value) -> status_t {
			MixerControl mixer;
			if (!mixer.Connect())
				return B_DEV_NOT_READY;
			mixer.SetVolume(atoi(value.String()) / 100.0f);
			std::lock_guard<std::mutex> guard(state->lock);
			state->volume = value;
			return B_OK;
		};

		Setting& input = tab.Add(kPick, B_TRANSLATE("Audio input"), kSlow);
		input.choices = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return state->inputs;
		};
		input.get = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return BString(state->input);
		};
		input.set = [state](const BString& value) -> status_t {
			// An empty name is no choice.
			PwDeviceList::SetDefaultSource(
				value == kAutomatic ? "" : value.String());
			std::lock_guard<std::mutex> guard(state->lock);
			state->input = value;
			return B_OK;
		};
		input.blocked = [state]() {
			std::lock_guard<std::mutex> guard(state->lock);
			return BString(state->inputs.empty()
				? B_TRANSLATE("No microphone found") : "");
		};

		Setting& tray = tab.Add(kCheck,
			B_TRANSLATE("Show volume control on Deskbar"));
		tray.get = []() {
			return on_off(BDeskbar().HasItem("MediaReplicant"));
		};
		tray.set = [](const BString& value) -> status_t {
			if (value != "on")
				return BDeskbar().RemoveItem("MediaReplicant");
			entry_ref ref;
			status_t status = BEntry("/bin/desklink", true).GetRef(&ref);
			int32 id;
			return status == B_OK ? BDeskbar().AddItem(&ref, &id) : status;
		};

		add_program_button(tab, B_TRANSLATE("Video, MIDI and media services"),
			B_TRANSLATE("Open" B_UTF8_ELLIPSIS),
			"application/x-vnd.Kanso-Media", kAdvanced);
	}

	{
		Tab& tab = page.Add("events", B_TRANSLATE("System sounds"));
		struct Event {
			const char*	name;
			const char*	label;
		};
		const Event kEvents[] = {
			{MEDIA_SOUNDS_STARTUP, B_TRANSLATE("Startup")},
			{MEDIA_SOUNDS_BEEP, B_TRANSLATE("Beep")},
			{MEDIA_SOUNDS_INFORMATION_ALERT, B_TRANSLATE("Notification")},
			{MEDIA_SOUNDS_IMPORTANT_ALERT,
				B_TRANSLATE("Important notification")},
			{MEDIA_SOUNDS_ERROR_ALERT, B_TRANSLATE("Error")}
		};
		for (const Event& event : kEvents) {
			std::string name = event.name;
			Setting& sound = tab.Add(kPick, event.label);
			sound.choices = [name]() { return sound_choices(name); };
			sound.get = [name]() {
				std::string path = read_events()[name];
				return BString(path.empty() ? kNoSound : path.c_str());
			};
			sound.set = [name](const BString& value) {
				return write_event(name,
					value == kNoSound ? "" : value.String());
			};
		}
		add_program_button(tab, B_TRANSLATE("More sounds"),
			B_TRANSLATE("Choose sounds" B_UTF8_ELLIPSIS),
			"application/x-vnd.Kanso-Sounds");
	}
	return page;
}
