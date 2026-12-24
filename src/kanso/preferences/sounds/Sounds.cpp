// Sounds preference. The window matches the Haiku preflet: an event
// list, a sound-file menu, and play and stop. Assignments are the
// lines in /var/kanso/audio/<uid>/sounds. media_server reads that file and
// plays a wav path or a tone: frequency. A missing file plays a tone.
#include <KansoSessionPaths.h>
#include <Application.h>
#include <Button.h>
#include <ColumnListView.h>
#include <ColumnTypes.h>
#include <ControlLook.h>
#include <Directory.h>
#include <Entry.h>
#include <FilePanel.h>
#include <FindDirectory.h>
#include <Font.h>
#include <LayoutBuilder.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <Path.h>
#include <String.h>
#include <Window.h>

#include <MediaMisc.h>
#include <MediaSounds.h>

#include "port/Port.h"

#include <OS.h>

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>


namespace {

const char* kPlayLabel = "\xE2\x96\xB6";
const char* kStopLabel = "\xE2\x96\xA0";
const int32 kBeepPlay = 0x40;
const int32 kBeepStop = 0x41;

const uint32 kPlay = 'MPLM';
const uint32 kStop = 'MSTO';
const uint32 kItem = 'MITE';
const uint32 kOther = 'MOTH';
const uint32 kNone = 'MNON';
const uint32 kEventChanged = 'SCAG';

const char* kEvents[] = {
	MEDIA_SOUNDS_BEEP,
	MEDIA_SOUNDS_STARTUP,
	MEDIA_SOUNDS_INFORMATION_ALERT,
	MEDIA_SOUNDS_IMPORTANT_ALERT,
	MEDIA_SOUNDS_ERROR_ALERT,
	MEDIA_SOUNDS_KEY_DOWN,
	MEDIA_SOUNDS_KEY_REPEAT,
	MEDIA_SOUNDS_KEY_UP,
	MEDIA_SOUNDS_MOUSE_DOWN,
	MEDIA_SOUNDS_MOUSE_UP,
	MEDIA_SOUNDS_WINDOW_ACTIVATED,
	MEDIA_SOUNDS_WINDOW_CLOSE,
	MEDIA_SOUNDS_WINDOW_MINIMIZED,
	MEDIA_SOUNDS_WINDOW_OPEN,
	MEDIA_SOUNDS_WINDOW_RESTORED,
	MEDIA_SOUNDS_WINDOW_ZOOMED,
};

const directory_which kSoundDirs[] = {
	B_SYSTEM_SOUNDS_DIRECTORY,
	B_SYSTEM_NONPACKAGED_SOUNDS_DIRECTORY,
	B_USER_SOUNDS_DIRECTORY,
	B_USER_NONPACKAGED_SOUNDS_DIRECTORY,
};


struct BeepCommand {
	char	path[256];
};


status_t
send_beep(int32 code, const char* path)
{
	port_id port = find_port(MEDIA_SERVER_PORT_NAME);
	if (port < 0)
		return port;
	port_info info;
	if (get_port_info(port, &info) != B_OK)
		return B_BAD_PORT_ID;
	BeepCommand command;
	memset(&command, 0, sizeof(command));
	if (path != NULL)
		snprintf(command.path, sizeof(command.path), "%s", path);
	return kanso::ipc::SendToPort(info.team, port, code, &command,
		sizeof(command), B_RELATIVE_TIMEOUT, 1000000, NULL, 0);
}


const char*
sound_label(const char* path)
{
	if (path == NULL || path[0] == '\0')
		return "<none>";
	if (strncmp(path, "tone:", 5) == 0)
		return path;
	const char* slash = strrchr(path, '/');
	if (slash != NULL && slash[1] != '\0')
		return slash + 1;
	return path;
}


class EventRow : public BRow {
public:
	EventRow(const char* name, const char* path)
		:
		fName(name)
	{
		SetField(new BStringField(name), 0);
		SetPath(path);
	}

	const char* Name() const
	{
		return fName.String();
	}

	const char* Path() const
	{
		return fPath.String();
	}

	void SetPath(const char* path)
	{
		fPath = path != NULL ? path : "";
		SetField(new BStringField(sound_label(fPath.String())), 1);
	}

private:
	BString		fName;
	BString		fPath;
};


class SoundsWindow : public BWindow {
public:
	SoundsWindow()
		:
		BWindow(BRect(48, 48, 520, 560), "Sounds", B_TITLED_WINDOW,
			B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fPanel(NULL)
	{
		fList = new BColumnListView("events", B_NAVIGABLE, B_PLAIN_BORDER,
			true);
		fList->SetSelectionMode(B_SINGLE_SELECTION_LIST);
		fList->SetSortingEnabled(false);
		fList->SetSelectionMessage(new BMessage(kEventChanged));
		fList->SetTarget(this);
		fList->AddColumn(new BStringColumn("Event", 180, 50, 500,
			B_TRUNCATE_MIDDLE), 0);
		fList->AddColumn(new BStringColumn("Sound", 160, 50, 500,
			B_TRUNCATE_END), 1);
		fList->SetExplicitMinSize(BSize(be_plain_font->Size() * 28,
			be_plain_font->Size() * 16));

		fMenu = new BMenu("file");
		fMenu->SetRadioMode(true);
		fMenu->SetLabelFromMarked(true);
		fMenuField = new BMenuField("filemenu", "Sound file:", fMenu);
		fMenuField->SetDivider(fMenuField->StringWidth("Sound file:") + 10);
		fMenuField->SetEnabled(false);

		BSize buttonSize(be_plain_font->Size() * 2.5,
			be_plain_font->Size() * 2.5);
		fStop = new BButton("stop", kStopLabel, new BMessage(kStop));
		fStop->SetEnabled(false);
		fStop->SetExplicitSize(buttonSize);
		fPlay = new BButton("play", kPlayLabel, new BMessage(kPlay));
		fPlay->SetEnabled(false);
		fPlay->SetExplicitSize(buttonSize);

		BLayoutBuilder::Group<>(this, B_VERTICAL)
			.SetInsets(B_USE_WINDOW_SPACING)
			.Add(fList)
			.AddGroup(B_HORIZONTAL)
				.Add(fMenuField)
				.AddGroup(B_HORIZONTAL, 0)
					.Add(fPlay)
					.Add(fStop)
				.End()
			.End();

		Load();
		BuildMenu();
		BMenuItem* none = fMenu->FindItem("<none>");
		if (none != NULL)
			none->SetMarked(true);

		BMessenger target(this);
		entry_ref start;
		if (FirstSoundDir(&start)) {
			fPanel = new BFilePanel(B_OPEN_PANEL, &target, &start,
				B_FILE_NODE, false);
		} else {
			fPanel = new BFilePanel(B_OPEN_PANEL, &target, NULL,
				B_FILE_NODE, false);
		}
	}

	~SoundsWindow()
	{
		delete fPanel;
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kOther:
				if (fPanel != NULL)
					fPanel->Show();
				return;
			case B_CANCEL:
				return;
			case B_SIMPLE_DATA:
			case B_REFS_RECEIVED:
				TakeRef(message);
				return;
			case kPlay:
				PlaySelected();
				return;
			case kStop:
				send_beep(kBeepStop, "stop");
				fStop->SetEnabled(false);
				return;
			case kEventChanged:
				ShowSelection();
				return;
			case kItem:
			{
				const char* path = NULL;
				if (message->FindString("path", &path) == B_OK)
					SetSelectedPath(path);
				return;
			}
			case kNone:
				SetSelectedPath("");
				return;
			default:
				BWindow::MessageReceived(message);
				return;
		}
	}

	bool QuitRequested() override
	{
		be_app->PostMessage(B_QUIT_REQUESTED);
		return true;
	}

private:
	EventRow* Selected() const
	{
		return dynamic_cast<EventRow*>(fList->CurrentSelection());
	}

	void Load()
	{
		for (uint32 i = 0; i < sizeof(kEvents) / sizeof(kEvents[0]); i++)
			fList->AddRow(new EventRow(kEvents[i], ""));

		FILE* file = fopen(kanso_session::AudioFile("sounds").c_str(), "r");
		if (file == NULL)
			return;
		char line[640];
		while (fgets(line, sizeof(line), file) != NULL) {
			char* split = strchr(line, '=');
			if (split == NULL || split == line)
				continue;
			*split = '\0';
			char* value = split + 1;
			value[strcspn(value, "\r\n")] = '\0';
			EventRow* row = FindRow(line);
			if (row == NULL) {
				row = new EventRow(line, value);
				fList->AddRow(row);
			} else {
				row->SetPath(value);
				fList->UpdateRow(row);
			}
		}
		fclose(file);
	}

	EventRow* FindRow(const char* name) const
	{
		for (int32 i = 0; ; i++) {
			EventRow* row = dynamic_cast<EventRow*>(fList->RowAt(i));
			if (row == NULL)
				return NULL;
			if (strcmp(row->Name(), name) == 0)
				return row;
		}
	}

	void Save()
	{
		mkdir(kanso_session::AudioDir().c_str(), 0700);
		std::string tmpPath = kanso_session::AudioFile("sounds.kanso-new");
		const char* tmp = tmpPath.c_str();
		FILE* file = fopen(tmp, "w");
		if (file == NULL)
			return;
		for (int32 i = 0; ; i++) {
			EventRow* row = dynamic_cast<EventRow*>(fList->RowAt(i));
			if (row == NULL)
				break;
			if (row->Path()[0] == '\0')
				continue;
			fprintf(file, "%s=%s\n", row->Name(), row->Path());
		}
		if (fclose(file) != 0 || rename(tmp, kanso_session::AudioFile("sounds").c_str()) != 0)
			unlink(tmp);
	}

	void AddFileItem(const char* path)
	{
		if (path == NULL || path[0] == '\0')
			return;
		const char* label = sound_label(path);
		if (fMenu->FindItem(label) != NULL)
			return;
		BMessage* message = new BMessage(kItem);
		message->AddString("path", path);
		fMenu->AddItem(new BMenuItem(label, message), 0);
	}

	void BuildMenu()
	{
		for (uint32 i = 0; i < sizeof(kSoundDirs) / sizeof(kSoundDirs[0]);
			i++) {
			BPath path;
			if (find_directory(kSoundDirs[i], &path) != B_OK)
				continue;
			BDirectory dir(path.Path());
			BEntry entry;
			while (dir.GetNextEntry(&entry, true) == B_OK) {
				if (!entry.IsFile())
					continue;
				BPath item;
				if (entry.GetPath(&item) != B_OK)
					continue;
				AddFileItem(item.Path());
			}
		}
		for (int32 i = 0; ; i++) {
			EventRow* row = dynamic_cast<EventRow*>(fList->RowAt(i));
			if (row == NULL)
				break;
			AddFileItem(row->Path());
		}
		fMenu->AddSeparatorItem();
		fMenu->AddItem(new BMenuItem("<none>", new BMessage(kNone)));
		fMenu->AddItem(new BMenuItem("Other" B_UTF8_ELLIPSIS,
			new BMessage(kOther)));
	}

	bool FirstSoundDir(entry_ref* ref)
	{
		for (uint32 i = 0; i < sizeof(kSoundDirs) / sizeof(kSoundDirs[0]);
			i++) {
			BPath path;
			if (find_directory(kSoundDirs[i], &path) != B_OK)
				continue;
			BEntry entry(path.Path());
			if (!entry.Exists())
				continue;
			if (entry.GetRef(ref) == B_OK)
				return true;
		}
		return false;
	}

	void ShowSelection()
	{
		EventRow* row = Selected();
		fMenuField->SetEnabled(row != NULL);
		if (row == NULL) {
			fPlay->SetEnabled(false);
			return;
		}
		const char* path = row->Path();
		BMenuItem* item = NULL;
		if (path[0] == '\0')
			item = fMenu->FindItem("<none>");
		else
			item = fMenu->FindItem(sound_label(path));
		if (item == NULL && path[0] != '\0') {
			AddFileItem(path);
			item = fMenu->FindItem(sound_label(path));
		}
		if (item != NULL)
			item->SetMarked(true);
		fPlay->SetEnabled(path[0] != '\0');
	}

	void SetSelectedPath(const char* path)
	{
		EventRow* row = Selected();
		if (row == NULL)
			return;
		row->SetPath(path);
		fList->UpdateRow(row);
		Save();
		fPlay->SetEnabled(path != NULL && path[0] != '\0');
	}

	void TakeRef(BMessage* message)
	{
		entry_ref ref;
		if (message->FindRef("refs", &ref) != B_OK)
			return;
		BPath path(&ref);
		if (path.InitCheck() != B_OK)
			return;
		AddFileItem(path.Path());
		BMenuItem* item = fMenu->FindItem(sound_label(path.Path()));
		if (item != NULL)
			item->SetMarked(true);
		SetSelectedPath(path.Path());
		BPath parent;
		if (path.GetParent(&parent) == B_OK) {
			entry_ref dir;
			if (get_ref_for_path(parent.Path(), &dir) == B_OK && fPanel != NULL)
				fPanel->SetPanelDirectory(&dir);
		}
	}

	void PlaySelected()
	{
		EventRow* row = Selected();
		if (row == NULL || row->Path()[0] == '\0')
			return;
		if (send_beep(kBeepPlay, row->Path()) == B_OK)
			fStop->SetEnabled(true);
	}

	BColumnListView*	fList;
	BMenu*				fMenu;
	BMenuField*			fMenuField;
	BButton*			fPlay;
	BButton*			fStop;
	BFilePanel*			fPanel;
};


class SoundsApp : public BApplication {
public:
	SoundsApp()
		:
		BApplication("application/x-vnd.Kanso-Sounds")
	{
	}

	void ReadyToRun() override
	{
		(new SoundsWindow())->Show();
	}
};

}  // namespace


int
main()
{
	SoundsApp app;
	app.Run();
	return 0;
}
