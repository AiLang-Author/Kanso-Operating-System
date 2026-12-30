/*
 * Copyright 2002-2008, Werner Freytag. All rights reserved.
 * Copyright 2009, Haiku, Inc. All rights reserved.
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT License.
 */
// Joystick Setup: press a control on the controller, then the key it should
// send. Changes apply at once; the input_server add-on sends the keys.
#include <Alert.h>
#include <Application.h>
#include <Button.h>
#include <CheckBox.h>
#include <Input.h>
#include <InterfaceDefs.h>
#include <LayoutBuilder.h>
#include <ListView.h>
#include <MenuField.h>
#include <MenuItem.h>
#include <MessageRunner.h>
#include <PopUpMenu.h>
#include <ScrollView.h>
#include <StringItem.h>
#include <StringView.h>
#include <TextControl.h>
#include <Window.h>

#include <string.h>

#include "Controls.h"


enum {
	kTick			= 'tick',
	kActive			= 'actv',
	kPickController	= 'pick',
	kPickPreset		= 'pres',
	kNewPreset		= 'pnew',
	kPresetNamed	= 'pnam',
	kDeletePreset	= 'pdel',
	kKeyPressed		= 'keyp',
	kClearKey		= 'kclr',
};


static BString
KeyLabel(const BMessage& key)
{
	const char* bytes = "";
	key.FindString("bytes", &bytes);
	int32 code = 0;
	key.FindInt32("key", &code);
	switch (bytes[0]) {
		case B_FUNCTION_KEY:
		{
			BString name;
			if (code == B_PRINT_KEY)
				return "Print screen";
			if (code == B_SCROLL_KEY)
				return "Scroll lock";
			if (code == B_PAUSE_KEY)
				return "Pause";
			name.SetToFormat("F%d", (int)code - 1);
			return name;
		}
		case B_BACKSPACE: return "Backspace";
		case B_ENTER: return "Enter";
		case B_SPACE: return "Space";
		case B_TAB: return "Tab";
		case B_ESCAPE: return "Escape";
		case B_LEFT_ARROW: return "Left arrow";
		case B_RIGHT_ARROW: return "Right arrow";
		case B_UP_ARROW: return "Up arrow";
		case B_DOWN_ARROW: return "Down arrow";
		case B_INSERT: return "Insert";
		case B_DELETE: return "Delete";
		case B_HOME: return "Home";
		case B_END: return "End";
		case B_PAGE_UP: return "Page up";
		case B_PAGE_DOWN: return "Page down";
	}
	BString text(bytes);
	if (text.CountChars() == 1)
		text.ToUpper();
	return text;
}


class ControlItem : public BStringItem {
public:
	ControlItem(int32 control)
		:
		BStringItem(""),
		fControl(control)
	{
	}

	int32 fControl;
};


// The list takes every key, so arrows and Enter can be chosen too.
class ControlList : public BListView {
public:
	ControlList()
		:
		BListView("controls", B_SINGLE_SELECTION_LIST)
	{
	}

	void KeyDown(const char*, int32) override
	{
		BMessage* current = Window()->CurrentMessage();
		if (current == NULL || CurrentSelection() < 0)
			return;
		BMessage pressed(kKeyPressed);
		pressed.AddMessage("key", current);
		Window()->PostMessage(&pressed);
	}
};


class NameWindow : public BWindow {
public:
	NameWindow(BWindow* owner)
		:
		BWindow(BRect(0, 0, 300, 90), "New preset", B_FLOATING_WINDOW_LOOK,
			B_MODAL_APP_WINDOW_FEEL,
			B_NOT_RESIZABLE | B_NOT_ZOOMABLE | B_AUTO_UPDATE_SIZE_LIMITS
				| B_CLOSE_ON_ESCAPE),
		fOwner(owner)
	{
		fName = new BTextControl("name", "Name:", "", NULL);
		BButton* add = new BButton("add", "Add", new BMessage(kPresetNamed));
		BLayoutBuilder::Group<>(this, B_VERTICAL)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(fName)
			.AddGroup(B_HORIZONTAL)
				.AddGlue()
				.Add(new BButton("cancel", "Cancel",
					new BMessage(B_QUIT_REQUESTED)))
				.Add(add);
		add->MakeDefault(true);
		fName->MakeFocus(true);
		CenterIn(owner->Frame());
	}

	void MessageReceived(BMessage* message) override
	{
		if (message->what != kPresetNamed) {
			BWindow::MessageReceived(message);
			return;
		}
		if (fName->Text()[0] == '\0')
			return;
		message->AddString("name", fName->Text());
		fOwner.SendMessage(message);
		PostMessage(B_QUIT_REQUESTED);
	}

private:
	BMessenger		fOwner;
	BTextControl*	fName;
};


class SetupWindow : public BWindow {
public:
	SetupWindow()
		:
		BWindow(BRect(0, 0, 440, 480), "Joystick Setup", B_TITLED_WINDOW,
			B_AUTO_UPDATE_SIZE_LIMITS | B_QUIT_ON_WINDOW_CLOSE),
		fSelected(-1),
		fOpen(false),
		fHeld(0),
		fCount(-1),
		fNextScan(0)
	{
		if (LoadSettings(&fSettings) != B_OK || !fSettings.HasMessage("preset")) {
			BMessage preset;
			preset.AddString("name", "Default");
			fSettings.MakeEmpty();
			fSettings.AddBool("active", true);
			fSettings.AddInt32("selected", 0);
			fSettings.AddMessage("preset", &preset);
		}

		fActive = new BCheckBox("active", "Controllers send keys",
			new BMessage(kActive));
		fActive->SetValue(fSettings.FindBool("active")
			? B_CONTROL_ON : B_CONTROL_OFF);
		fControllers = new BPopUpMenu("");
		fPresets = new BPopUpMenu("");
		fList = new ControlList();
		fHint = new BStringView("hint", "");
		fHint->SetExplicitMaxSize(BSize(B_SIZE_UNLIMITED, B_SIZE_UNSET));
		fClear = new BButton("clear", "Clear key", new BMessage(kClearKey));

		BLayoutBuilder::Group<>(this, B_VERTICAL)
			.SetInsets(B_USE_WINDOW_INSETS)
			.Add(fActive)
			.AddGrid(B_USE_DEFAULT_SPACING, B_USE_SMALL_SPACING)
				.AddMenuField(new BMenuField("controller", "Controller:",
					fControllers), 0, 0)
				.AddMenuField(new BMenuField("preset", "Preset:", fPresets),
					0, 1)
			.End()
			.Add(new BScrollView("scroll", fList, 0, false, true))
			.AddGroup(B_HORIZONTAL)
				.Add(fHint)
				.Add(fClear)
			.End();

		_FillPresets();
		_Scan();
		fList->MakeFocus(true);
		CenterOnScreen();
		BMessage tick(kTick);
		fTicker = new BMessageRunner(BMessenger(this), &tick, 30000);
	}

	~SetupWindow()
	{
		delete fTicker;
	}

	// Keys stay off while this window is in front, or choosing one for a
	// control would type into it.
	void WindowActivated(bool active) override
	{
		if (active)
			_Tell(kPauseKeys);
		else
			_Tell(kUseSettings);
		BWindow::WindowActivated(active);
	}

	bool QuitRequested() override
	{
		_Tell(kUseSettings);
		return true;
	}

	void MessageReceived(BMessage* message) override
	{
		switch (message->what) {
			case kTick:
				_Tick();
				break;
			case kActive:
				fSettings.ReplaceBool("active",
					fActive->Value() == B_CONTROL_ON);
				_Save();
				fList->MakeFocus(true);
				break;
			case kPickController:
				fSelected = message->FindInt32("index");
				_OpenController();
				break;
			case kPickPreset:
				_SelectPreset(message->FindInt32("index"));
				break;
			case kNewPreset:
				_FillPresets();
				(new NameWindow(this))->Show();
				break;
			case kPresetNamed:
				_AddPreset(message->FindString("name"));
				break;
			case kDeletePreset:
				_DeletePreset();
				break;
			case kKeyPressed:
			{
				BMessage key;
				if (message->FindMessage("key", &key) == B_OK)
					_Assign(&key);
				break;
			}
			case kClearKey:
				_Assign(NULL);
				fList->MakeFocus(true);
				break;
			default:
				BWindow::MessageReceived(message);
		}
	}

private:
	void _Tell(uint32 code)
	{
		BInputDevice* device = find_input_device(kInputDevice);
		if (device == NULL)
			return;
		BMessage settings(fSettings);
		device->Control(code, &settings);
		delete device;
	}

	void _Save()
	{
		if (SaveSettings(fSettings) != B_OK)
			fHint->SetText("Could not save the settings.");
	}

	int32 _Preset()
	{
		return fSettings.FindInt32("selected");
	}

	void _FillPresets()
	{
		fPresets->RemoveItems(0, fPresets->CountItems(), true);
		BMessage preset;
		int32 count = 0;
		for (; fSettings.FindMessage("preset", count, &preset) == B_OK;
				count++) {
			BMenuItem* item = new BMenuItem(preset.FindString("name"),
				new BMessage(kPickPreset));
			fPresets->AddItem(item);
			item->SetMarked(count == _Preset());
		}
		fPresets->AddSeparatorItem();
		fPresets->AddItem(new BMenuItem("New" B_UTF8_ELLIPSIS,
			new BMessage(kNewPreset)));
		BMenuItem* remove = new BMenuItem("Delete", new BMessage(kDeletePreset));
		remove->SetEnabled(count > 1);
		fPresets->AddItem(remove);
		fPresets->SetTargetForItems(this);
	}

	void _SelectPreset(int32 index)
	{
		fSettings.ReplaceInt32("selected", index);
		_Save();
		_FillPresets();
		_FillList();
	}

	// A new preset starts as a copy of the current one.
	void _AddPreset(const char* name)
	{
		BMessage preset;
		SelectedPreset(fSettings, &preset);
		preset.RemoveName("name");
		preset.AddString("name", name);
		fSettings.AddMessage("preset", &preset);
		int32 count = 0;
		fSettings.GetInfo("preset", NULL, &count);
		_SelectPreset(count - 1);
	}

	void _DeletePreset()
	{
		fSettings.RemoveData("preset", _Preset());
		_SelectPreset(0);
	}

	void _Scan()
	{
		BJoystick finder;
		int32 count = finder.CountDevices();
		fNextScan = system_time() + 1000000;
		if (count == fCount)
			return;
		fCount = count;
		fController.Close();
		fOpen = false;

		fControllers->RemoveItems(0, fControllers->CountItems(), true);
		for (int32 i = 0; i < count; i++) {
			Controller controller;
			if (!controller.Open(i))
				continue;
			BMessage* pick = new BMessage(kPickController);
			fControllers->AddItem(new BMenuItem(controller.Name(), pick));
		}
		if (fControllers->CountItems() == 0) {
			BMenuItem* none = new BMenuItem("None connected", NULL);
			none->SetEnabled(false);
			none->SetMarked(true);
			fControllers->AddItem(none);
			fSelected = -1;
		} else if (fSelected < 0 || fSelected >= fControllers->CountItems())
			fSelected = 0;
		fControllers->SetTargetForItems(this);
		_OpenController();
	}

	void _OpenController()
	{
		fController.Close();
		fHeld = 0;
		fOpen = fSelected >= 0 && fController.Open(fSelected);
		if (fOpen)
			fControllers->ItemAt(fSelected)->SetMarked(true);
		_FillList();
	}

	void _FillList()
	{
		int32 keep = fList->CurrentSelection();
		while (BListItem* item = fList->RemoveItem((int32)0))
			delete item;
		for (int32 i = 0; fOpen && i < kControlCount; i++) {
			if (fController.Has(i))
				fList->AddItem(new ControlItem(i));
		}
		_Label();
		fList->Select(keep >= 0 && keep < fList->CountItems() ? keep : 0);
		fClear->SetEnabled(fOpen);
		fHint->SetText(fOpen
			? "Press a control on the controller, then press a key."
			: "Plug in a controller, or pair it in the Bluetooth window.");
	}

	void _Label()
	{
		BMessage preset;
		BMessage map;
		SelectedPreset(fSettings, &preset);
		FindMap(preset, fController.Name(), &map);
		for (int32 i = 0; i < fList->CountItems(); i++) {
			ControlItem* item = (ControlItem*)fList->ItemAt(i);
			BString text = Controller::ControlName(item->fControl);
			BMessage key;
			if (FindKey(map, item->fControl, &key))
				text << "  \xe2\x86\x92  " << KeyLabel(key);
			item->SetText(text);
		}
		fList->Invalidate();
	}

	void _Assign(const BMessage* key)
	{
		ControlItem* item
			= (ControlItem*)fList->ItemAt(fList->CurrentSelection());
		BMessage preset;
		if (!fOpen || item == NULL || !SelectedPreset(fSettings, &preset))
			return;
		BMessage map;
		int32 index = 0;
		bool known = FindMap(preset, fController.Name(), &map, &index);
		if (!known)
			map.AddString("controller", fController.Name());
		SetKey(&map, item->fControl, key);
		if (known)
			preset.ReplaceMessage("map", index, &map);
		else
			preset.AddMessage("map", &map);
		fSettings.ReplaceMessage("preset", _Preset(), &preset);
		_Save();
		_Label();
	}

	void _Tick()
	{
		if (system_time() >= fNextScan)
			_Scan();
		if (!fOpen)
			return;
		uint64 now;
		if (!fController.Read(&now)) {
			fCount = -1;
			_Scan();
			return;
		}
		uint64 pressed = now & ~fHeld;
		fHeld = now;
		if (pressed == 0 || !IsActive())
			return;
		for (int32 i = 0; i < fList->CountItems(); i++) {
			int32 control = ((ControlItem*)fList->ItemAt(i))->fControl;
			if (((pressed >> control) & 1) != 0) {
				fList->Select(i);
				fList->ScrollToSelection();
				fList->MakeFocus(true);
				return;
			}
		}
	}

	BMessage		fSettings;
	BCheckBox*		fActive;
	BPopUpMenu*		fControllers;
	BPopUpMenu*		fPresets;
	ControlList*	fList;
	BStringView*	fHint;
	BButton*		fClear;
	BMessageRunner*	fTicker;
	Controller		fController;
	int32			fSelected;
	bool			fOpen;
	uint64			fHeld;
	int32			fCount;
	bigtime_t		fNextScan;
};


class SetupApp : public BApplication {
public:
	SetupApp()
		:
		BApplication(kSignature)
	{
	}

	void ReadyToRun() override
	{
		(new SetupWindow())->Show();
	}

	void AboutRequested() override
	{
		BAlert* alert = new BAlert("About Joystick Setup",
			"Joystick Setup\n\nMakes a joystick or gamepad send keys.\n\n"
			"From JoystickUtilizer by Werner Freytag.", "OK");
		alert->Go(NULL);
	}
};


int
main()
{
	SetupApp app;
	app.Run();
	return 0;
}
