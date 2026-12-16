// Media preferences. Lists the outputs the policy published (HDMI/DP only
// where a display is attached), shows whether the choice is automatic, and
// writes an override the policy keeps. Master is the system mix. Each output
// has its own hardware level.
#include "AudioRoute.h"

#include <Application.h>
#include <Button.h>
#include <ListView.h>
#include <MediaRoster.h>
#include <Message.h>
#include <Messenger.h>
#include <ParameterWeb.h>
#include <ScrollView.h>
#include <Slider.h>
#include <StringItem.h>
#include <StringView.h>
#include <View.h>
#include <Window.h>

#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>


namespace {

constexpr uint32 kUseThis = 'use ';
constexpr uint32 kAutomatic = 'auto';
constexpr uint32 kVolume = 'volc';
constexpr uint32 kOutVolume = 'outv';
constexpr uint32 kReload = 'rld ';
constexpr uint32 kSelection = 'sel ';

void
write_file(const char* path, const char* text)
{
	char tmp[512];
	snprintf(tmp, sizeof(tmp), "%s.kanso-new", path);
	FILE* file = fopen(tmp, "w");
	if (file == NULL)
		return;
	fputs(text, file);
	if (fclose(file) != 0 || rename(tmp, path) != 0)
		unlink(tmp);
}

void
read_whole(const char* path, char* out, size_t size)
{
	out[0] = '\0';
	if (size == 0)
		return;
	FILE* file = fopen(path, "r");
	if (file == NULL)
		return;
	size_t n = fread(out, 1, size - 1, file);
	out[n] = '\0';
	fclose(file);
}

void
push_mixer(int percent)
{
	BMediaRoster* roster = BMediaRoster::CurrentRoster();
	if (roster == NULL)
		return;
	media_node mixer;
	if (roster->GetAudioMixer(&mixer) != B_OK)
		return;
	BParameterWeb* web = NULL;
	if (roster->GetParameterWebFor(mixer, &web) == B_OK && web != NULL) {
		float gain = (float)percent / 100.0f;
		for (int32 i = 0; i < web->CountParameters(); i++) {
			BParameter* param = web->ParameterAt(i);
			if (param != NULL && strcmp(param->Kind(), B_MASTER_GAIN) == 0)
				param->SetValue(&gain, sizeof(gain), system_time());
		}
		delete web;
	}
	roster->ReleaseNode(mixer);
}

void
append_text(char* dest, size_t size, const char* extra)
{
	size_t len = strlen(dest);
	if (extra == NULL || len + 1 >= size)
		return;
	snprintf(dest + len, size - len, "%s", extra);
}

int
percent_for(const kanso::media::RouteVolume* items, int count, const char* id)
{
	for (int i = 0; i < count; i++) {
		if (strcmp(items[i].id, id) == 0)
			return items[i].percent;
	}
	return 80;
}

class MediaWindow : public BWindow {
public:
	MediaWindow()
		:
		BWindow(BRect(80, 60, 580, 560), "Media", B_TITLED_WINDOW,
			B_QUIT_ON_WINDOW_CLOSE | B_NOT_RESIZABLE),
		fVolume(NULL),
		fCount(0),
		fShownMaster(80),
		fLoading(false)
	{
		memset(fOut, 0, sizeof(fOut));
		memset(fShown, 0, sizeof(fShown));
		memset(fCatalogIndex, 0, sizeof(fCatalogIndex));
		fStatus = new BStringView(BRect(12, 8, 540, 26), "status",
			"No outputs yet");
		AddChild(fStatus);
		fInput = new BStringView(BRect(12, 28, 540, 46), "input",
			"Input: none");
		AddChild(fInput);
		fPorts = new BStringView(BRect(12, 48, 540, 66), "ports", "");
		AddChild(fPorts);
		fList = new BListView(BRect(0, 0, 456, 124), "outputs");
		fList->SetSelectionMessage(new BMessage(kSelection));
		BScrollView* listScroll = new BScrollView("outputscroll", fList,
			B_FOLLOW_LEFT_TOP, 0, false, true, B_FANCY_BORDER);
		listScroll->MoveTo(12, 72);
		AddChild(listScroll);
		AddChild(new BButton(BRect(12, 208, 180, 236), "use",
			"Use this output", new BMessage(kUseThis)));
		AddChild(new BButton(BRect(192, 208, 360, 236), "auto",
			"Use automatic", new BMessage(kAutomatic)));
		fMix = new BView(BRect(0, 0, 420, 80), "mix", B_FOLLOW_NONE, 0);
		fScroll = new BScrollView("mixscroll", fMix, B_FOLLOW_LEFT_TOP, 0,
			false, true, B_FANCY_BORDER);
		fScroll->MoveTo(12, 248);
		fScroll->ResizeTo(528, 250);
		AddChild(fScroll);
		Reload();
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kUseThis:
				UseSelection();
				return;
			case kAutomatic:
				write_file("/var/kanso/audio/override", "-\n");
				Reload();
				return;
			case kVolume:
				if (!fLoading && fVolume != NULL)
					WriteMaster(fVolume->Value());
				return;
			case kOutVolume:
				WriteOutput(message);
				return;
			case kSelection:
				ShowPorts();
				return;
			case kReload:
				Reload();
				return;
			default:
				BWindow::MessageReceived(message);
		}
	}

	bool QuitRequested() override
	{
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

private:
	void WriteMaster(int percent)
	{
		char text[16];
		snprintf(text, sizeof(text), "%d\n", percent);
		write_file("/var/kanso/audio/volume", text);
		push_mixer(percent);
		fShownMaster = percent;
	}

	void WriteOutput(BMessage* message)
	{
		if (fLoading)
			return;
		const char* id = NULL;
		if (message->FindString("id", &id) != B_OK || id == NULL)
			return;
		for (int32 i = 0; i < fCount; i++) {
			if (strcmp(fIds[i], id) != 0 || fOut[i] == NULL)
				continue;
			int percent = fOut[i]->Value();
			char existing[16384];
			read_whole("/var/kanso/audio/volumes", existing, sizeof(existing));
			char next[16384];
			if (kanso::media::route_upsert_volume(existing, id, percent, next,
				sizeof(next)) < 0)
				return;
			write_file("/var/kanso/audio/volumes", next);
			fShown[i] = percent;
			return;
		}
	}

	void FitMix(float contentHeight)
	{
		if (contentHeight < 40)
			contentHeight = 40;
		fMix->ResizeTo(500, contentHeight);
		BScrollBar* bar = fScroll->ScrollBar(B_VERTICAL);
		if (bar == NULL)
			return;
		float visible = fScroll->Bounds().Height();
		if (visible < 40)
			visible = 200;
		float range = contentHeight - visible;
		if (range < 0)
			range = 0;
		bar->SetRange(0, range);
		bar->SetProportion(contentHeight > 0 ? visible / contentHeight : 1);
	}

	void RebuildMix(const kanso::media::RouteCatalog& catalog,
		const kanso::media::RouteVolume* items, int itemCount)
	{
		while (fMix->CountChildren() > 0) {
			BView* child = fMix->ChildAt(0);
			fMix->RemoveChild(child);
			delete child;
		}
		fVolume = NULL;
		memset(fOut, 0, sizeof(fOut));
		float y = 4;
		fLoading = true;
		fVolume = new BSlider(BRect(4, y, 490, y + 48), "master", "Master",
			new BMessage(kVolume), 0, 100);
		fVolume->SetValue(catalog.volume);
		fShownMaster = catalog.volume;
		fMix->AddChild(fVolume);
		y += 56;
		for (int32 i = 0; i < fCount; i++) {
			BMessage* msg = new BMessage(kOutVolume);
			msg->AddString("id", fIds[i]);
			const kanso::media::RouteOutput* output
				= &catalog.outputs[fCatalogIndex[i]];
			const char* label = output->name[0] != '\0'
				? output->name : fIds[i];
			fOut[i] = new BSlider(BRect(4, y, 490, y + 48), "out", label,
				msg, 0, 100);
			int percent = percent_for(items, itemCount, fIds[i]);
			fOut[i]->SetValue(percent);
			fShown[i] = percent;
			fMix->AddChild(fOut[i]);
			y += 56;
		}
		fLoading = false;
		FitMix(y + 8);
	}

	void SyncMix(const kanso::media::RouteCatalog& catalog,
		const kanso::media::RouteVolume* items, int itemCount)
	{
		fLoading = true;
		if (fVolume != NULL && fVolume->Value() == fShownMaster
			&& fShownMaster != catalog.volume) {
			fVolume->SetValue(catalog.volume);
			fShownMaster = catalog.volume;
		}
		for (int32 i = 0; i < fCount; i++) {
			if (fOut[i] == NULL)
				continue;
			int percent = percent_for(items, itemCount, fIds[i]);
			if (fOut[i]->Value() == fShown[i] && fShown[i] != percent) {
				fOut[i]->SetValue(percent);
				fShown[i] = percent;
			}
		}
		fLoading = false;
	}

	void ShowInputs(const char* text)
	{
		char joined[220];
		joined[0] = '\0';
		const char* cursor = text;
		while (cursor != NULL && *cursor != '\0') {
			char line[256];
			size_t n = 0;
			while (cursor[n] != '\0' && cursor[n] != '\n'
				&& n + 1 < sizeof(line))
				n++;
			memcpy(line, cursor, n);
			line[n] = '\0';
			cursor += n;
			if (*cursor == '\n')
				cursor++;
			if (strncmp(line, "input\t", 6) != 0)
				continue;
			char name[96];
			name[0] = '\0';
			int card = 0;
			int device = 0;
			int channels = 0;
			char id[96];
			if (sscanf(line + 6, "%95[^\t]\t%d\t%d\t%d\t%95[^\n]", id, &card,
				&device, &channels, name) < 5)
				continue;
			char piece[80];
			snprintf(piece, sizeof(piece), "%s (%d)", name, channels);
			if (joined[0] != '\0'
				&& strlen(joined) + strlen(piece) + 2 < sizeof(joined)) {
				append_text(joined, sizeof(joined), ", ");
				append_text(joined, sizeof(joined), piece);
			} else if (joined[0] == '\0') {
				snprintf(joined, sizeof(joined), "%s", piece);
			}
		}
		if (joined[0] == '\0') {
			fInput->SetText("Input: none (capture is not a roster node)");
			return;
		}
		char shown[300];
		snprintf(shown, sizeof(shown), "Inputs: %s (not a roster node)",
			joined);
		fInput->SetText(shown);
	}

	void ShowPorts()
	{
		int32 index = fList->CurrentSelection();
		if (index < 0 || index >= fCount) {
			fPorts->SetText("");
			return;
		}
		char text[65536];
		read_whole("/var/kanso/audio/outputs", text, sizeof(text));
		char joined[240];
		joined[0] = '\0';
		const char* cursor = text;
		while (*cursor != '\0') {
			char line[256];
			size_t n = 0;
			while (cursor[n] != '\0' && cursor[n] != '\n'
				&& n + 1 < sizeof(line))
				n++;
			memcpy(line, cursor, n);
			line[n] = '\0';
			cursor += n;
			if (*cursor == '\n')
				cursor++;
			if (strncmp(line, "port\t", 5) != 0)
				continue;
			char id[96];
			char name[32];
			int portIndex = 0;
			if (sscanf(line + 5, "%95[^\t]\t%d\t%31[^\n]", id, &portIndex,
				name) < 3)
				continue;
			if (strcmp(id, fIds[index]) != 0)
				continue;
			if (joined[0] != '\0'
				&& strlen(joined) + strlen(name) + 2 < sizeof(joined)) {
				append_text(joined, sizeof(joined), " ");
				append_text(joined, sizeof(joined), name);
			} else if (joined[0] == '\0') {
				snprintf(joined, sizeof(joined), "%s", name);
			} else if (strstr(joined, "...") == NULL
				&& strlen(joined) + 4 < sizeof(joined)) {
				append_text(joined, sizeof(joined), " ...");
			}
		}
		char shown[280];
		if (joined[0] == '\0')
			snprintf(shown, sizeof(shown), "Ports: stereo");
		else
			snprintf(shown, sizeof(shown), "Ports: %s", joined);
		fPorts->SetText(shown);
	}

	void UseSelection()
	{
		int32 index = fList->CurrentSelection();
		if (index < 0 || index >= fCount)
			return;
		char text[160];
		snprintf(text, sizeof(text), "%s\n", fIds[index]);
		write_file("/var/kanso/audio/override", text);
		Reload();
	}

	// A graphics card exposes one HDMI/DP audio output per connector it could
	// drive, six on an R9 290X. Only the ones with a display attached are
	// outputs a person can use. An empty one stays listed while it is the
	// choice or the saved override, so the state on screen matches the policy.
	static bool Listed(const kanso::media::RouteOutput* output,
		const kanso::media::RouteCatalog& catalog)
	{
		if (output->hdmiSlot < 0 || output->connected)
			return true;
		return strcmp(output->id, catalog.choice.id) == 0
			|| strcmp(output->id, catalog.choice.overrideId) == 0;
	}

	void Reload()
	{
		char text[65536];
		read_whole("/var/kanso/audio/outputs", text, sizeof(text));
		kanso::media::RouteCatalog catalog;
		if (kanso::media::route_read_catalog(text, &catalog) < 0)
			memset(&catalog, 0, sizeof(catalog));
		char volumes[16384];
		read_whole("/var/kanso/audio/volumes", volumes, sizeof(volumes));
		kanso::media::RouteVolume items[64];
		int itemCount = kanso::media::route_read_volumes(volumes, items, 64);
		if (itemCount < 0)
			itemCount = 0;

		char nextIds[64][96];
		char nextLabels[64][180];
		int nextIndex[64];
		int32 nextCount = 0;
		int32 select = -1;
		for (int i = 0; i < catalog.count && nextCount < 64; i++) {
			const kanso::media::RouteOutput* output = &catalog.outputs[i];
			if (!Listed(output, catalog))
				continue;
			snprintf(nextLabels[nextCount], sizeof(nextLabels[nextCount]),
				"%s%s%s", output->name,
				output->connected ? "" : " (unplugged)",
				output->takesAudio ? "" : ", no audio");
			snprintf(nextIds[nextCount], sizeof(nextIds[nextCount]), "%s",
				output->id);
			nextIndex[nextCount] = i;
			if (strcmp(output->id, catalog.choice.id) == 0)
				select = nextCount;
			nextCount++;
		}

		bool same = nextCount == fCount;
		for (int32 i = 0; same && i < nextCount; i++) {
			if (strcmp(nextIds[i], fIds[i]) != 0)
				same = false;
		}
		bool sameText = same && nextCount == fList->CountItems();
		for (int32 i = 0; sameText && i < nextCount; i++) {
			BStringItem* item = static_cast<BStringItem*>(fList->ItemAt(i));
			if (item == NULL || strcmp(item->Text(), nextLabels[i]) != 0)
				sameText = false;
		}
		// The list is rebuilt only when its rows change, so a row the user
		// selected stays selected until they press a button.
		if (!sameText) {
			while (fList->CountItems() > 0)
				delete fList->RemoveItem((int32)0);
			for (int32 i = 0; i < nextCount; i++)
				fList->AddItem(new BStringItem(nextLabels[i]));
			if (select >= 0)
				fList->Select(select);
		}
		fCount = nextCount;
		for (int32 i = 0; i < fCount; i++) {
			snprintf(fIds[i], sizeof(fIds[i]), "%s", nextIds[i]);
			fCatalogIndex[i] = nextIndex[i];
		}

		if (catalog.count == 0) {
			fStatus->SetText("No outputs yet");
		} else if (catalog.choice.automatic) {
			char line[256];
			snprintf(line, sizeof(line), "Automatic: %s (%s)",
				catalog.choice.name[0] != '\0' ? catalog.choice.name
					: catalog.choice.id,
				catalog.choice.why);
			fStatus->SetText(line);
		} else {
			char line[256];
			const char* name = catalog.choice.name[0] != '\0'
				? catalog.choice.name : catalog.choice.id;
			if (catalog.choice.fellBack)
				snprintf(line, sizeof(line),
					"Manual override is away. Using %s", name);
			else
				snprintf(line, sizeof(line), "Manual: %s", name);
			fStatus->SetText(line);
		}
		ShowInputs(text);
		if (!same || fVolume == NULL)
			RebuildMix(catalog, items, itemCount);
		else
			SyncMix(catalog, items, itemCount);
		ShowPorts();
	}

	BStringView*	fStatus;
	BStringView*	fInput;
	BStringView*	fPorts;
	BListView*		fList;
	BView*			fMix;
	BScrollView*	fScroll;
	BSlider*		fVolume;
	BSlider*		fOut[64];
	char			fIds[64][96];
	int				fCatalogIndex[64];
	int				fShown[64];
	int32			fCount;
	int				fShownMaster;
	bool			fLoading;
};

void*
reload_thread(void* arg)
{
	BMessenger* messenger = static_cast<BMessenger*>(arg);
	for (;;) {
		snooze(1000000);
		if (messenger->SendMessage(kReload) != B_OK)
			break;
	}
	delete messenger;
	return NULL;
}

class MediaApp : public BApplication {
public:
	MediaApp()
		:
		BApplication("application/x-vnd.Kanso-Media")
	{
	}

	void ReadyToRun() override
	{
		MediaWindow* window = new MediaWindow();
		window->Show();
		pthread_t thread;
		pthread_create(&thread, NULL, reload_thread,
			new BMessenger(window));
		pthread_detach(thread);
	}
};

}  // namespace


int
main()
{
	MediaApp app;
	app.Run();
	return 0;
}
