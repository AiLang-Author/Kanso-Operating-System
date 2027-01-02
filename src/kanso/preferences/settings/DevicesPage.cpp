/*
 * Copyright 2026, Kanso.
 * Distributed under the terms of the MIT License.
 */


#include <algorithm>
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <Button.h>
#include <Catalog.h>
#include <Directory.h>
#include <Entry.h>
#include <File.h>
#include <FindDirectory.h>
#include <Input.h>
#include <InterfaceDefs.h>
#include <List.h>
#include <Messenger.h>
#include <Node.h>
#include <Path.h>

#include "bt_server.h"
#include "DevicesView.h"
#include "InputTouchpadPref.h"
#include "../keymap/Keymap.h"
#include "ListPane.h"
#include "OpenProgram.h"
#include "PrinterState.h"
#include "PrintStore.h"
#include "ClockGate.h"
#include "Setting.h"
#include "SettingsWindow.h"


#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "DevicesPage"


static const uint32 kMsgMain = 'dMai';
static const uint32 kMsgOther = 'dOth';
static const uint32 kMsgOpen = 'dOpn';


// #pragma mark - Mouse and touchpad


/*!	The first pointing device of a kind. "" when there is none. */
static BString
pointing_device(bool touchpad)
{
	BString found;
	BList devices;
	if (get_input_devices(&devices) != B_OK)
		return found;
	for (int32 i = 0; i < devices.CountItems(); i++) {
		BInputDevice* device
			= static_cast<BInputDevice*>(devices.ItemAt(i));
		BString name(device->Name());
		if (found.IsEmpty() && device->Type() == B_POINTING_DEVICE
			&& (name.FindFirst("Touchpad") >= 0) == touchpad) {
			found = name;
		}
		delete device;
	}
	return found;
}


static BString
no_mouse()
{
	return pointing_device(false).IsEmpty()
		? B_TRANSLATE("No mouse found") : "";
}


// The sliders run from 0 to 1000. input_server wants the speed from 8192 up
// to 64 times that, and the acceleration from 0 to 262144.
static int32
speed_to_slider(int32 speed)
{
	return (int32)round(log2(std::max(speed, (int32)8192) / 8192.0)
		* 1000 / 6);
}


static int32
slider_to_speed(int32 value)
{
	return (int32)round(pow(2, value * 6.0 / 1000) * 8192);
}


static int32
acceleration_to_slider(int32 factor)
{
	return (int32)round(sqrt(std::max(factor, (int32)0) / 16384.0)
		* 1000 / 4);
}


static int32
slider_to_acceleration(int32 value)
{
	return (int32)round(pow(value * 4.0 / 1000, 2) * 16384);
}


static Setting&
add_mouse_slider(Tab& tab, const char* label, uint32 flags,
	status_t (*read)(const BString&, int32*),
	status_t (*write)(const BString&, int32))
{
	Setting& setting = tab.Add(kRange, label, flags);
	setting.max = 1000;
	setting.minLabel = B_TRANSLATE("Slow");
	setting.maxLabel = B_TRANSLATE("Fast");
	setting.blocked = no_mouse;
	setting.get = [read]() {
		int32 value;
		BString mouse = pointing_device(false);
		return !mouse.IsEmpty() && read(mouse, &value) == B_OK
			? number(value) : BString();
	};
	setting.set = [write](const BString& value) {
		return write(pointing_device(false), atoi(value.String()));
	};
	return setting;
}


static void
add_mouse_tab(Page& page)
{
	Tab& tab = page.Add("mouse", B_TRANSLATE("Mouse"));
	Setting& type = tab.Add(kPick, B_TRANSLATE("Mouse type"), kAdvanced);
	type.standard = "3";
	type.choices = []() {
		return choices_of({"1", B_TRANSLATE("1-Button"),
			"2", B_TRANSLATE("2-Button"), "3", B_TRANSLATE("3-Button"),
			"4", B_TRANSLATE("4-Button"), "5", B_TRANSLATE("5-Button"),
			"6", B_TRANSLATE("6-Button")});
	};
	type.blocked = no_mouse;
	type.get = []() {
		int32 value;
		BString mouse = pointing_device(false);
		return !mouse.IsEmpty() && get_mouse_type(mouse, &value) == B_OK
			? number(value) : BString();
	};
	type.set = [](const BString& value) {
		return set_mouse_type(pointing_device(false), atoi(value.String()));
	};

	add_mouse_slider(tab, B_TRANSLATE("Mouse speed"), 0,
		[](const BString& mouse, int32* value) -> status_t {
			int32 speed;
			status_t status = get_mouse_speed(mouse, &speed);
			*value = speed_to_slider(speed);
			return status;
		}, [](const BString& mouse, int32 value) -> status_t {
			return set_mouse_speed(mouse, slider_to_speed(value));
		});
	add_mouse_slider(tab, B_TRANSLATE("Mouse acceleration"), kAdvanced,
		[](const BString& mouse, int32* value) -> status_t {
			int32 factor;
			status_t status = get_mouse_acceleration(mouse, &factor);
			*value = acceleration_to_slider(factor);
			return status;
		}, [](const BString& mouse, int32 value) -> status_t {
			return set_mouse_acceleration(mouse,
				slider_to_acceleration(value));
		});
	add_mouse_slider(tab, B_TRANSLATE("Double-click speed"), 0,
		[](const BString& mouse, int32* value) -> status_t {
			bigtime_t speed;
			status_t status = get_click_speed(mouse, &speed);
			*value = (int32)((1000000 - speed) / 1000);
			return status;
		}, [](const BString& mouse, int32 value) -> status_t {
			return set_click_speed(mouse, 1000000 - (bigtime_t)value * 1000);
		});

	Setting& focus = tab.Add(kPick, B_TRANSLATE("Focus mode"), kAdvanced);
	focus.standard = number(B_NORMAL_MOUSE);
	focus.choices = []() {
		std::vector<Choice> list(3);
		list[0].value = number(B_NORMAL_MOUSE);
		list[0].label = B_TRANSLATE("Click to focus and raise");
		list[1].value = number(B_CLICK_TO_FOCUS_MOUSE);
		list[1].label = B_TRANSLATE("Click to focus");
		list[2].value = number(B_FOCUS_FOLLOWS_MOUSE);
		list[2].label = B_TRANSLATE("Focus follows mouse");
		return list;
	};
	focus.get = []() { return number(mouse_mode()); };
	focus.set = [](const BString& value) -> status_t {
		set_mouse_mode((mode_mouse)atoi(value.String()));
		return B_OK;
	};

	Setting& first = tab.Add(kCheck, B_TRANSLATE("Accept first click"),
		kAdvanced);
	first.standard = "on";
	first.get = []() { return on_off(accept_first_click()); };
	first.set = [](const BString& value) -> status_t {
		set_accept_first_click(value == "on");
		return B_OK;
	};
	first.blocked = []() {
		return BString(mouse_mode() == B_FOCUS_FOLLOWS_MOUSE
			? B_TRANSLATE("Always, while focus follows the mouse") : "");
	};
}


/*!	Reads the touchpad's settings, lets `edit` change them, and stores and
	applies the result. TouchpadPref saves when it goes away.
*/
static status_t
with_touchpad(const std::function<void(TouchpadPref&)>& edit)
{
	BInputDevice* device = find_input_device(pointing_device(true));
	if (device == NULL)
		return B_DEV_NOT_READY;
	TouchpadPref touchpad(device);
	edit(touchpad);
	return touchpad.UpdateRunningSettings();
}


static BString
read_touchpad(const std::function<BString(touchpad_settings&)>& read)
{
	BInputDevice* device = find_input_device(pointing_device(true));
	if (device == NULL)
		return "";
	TouchpadPref touchpad(device);
	return read(touchpad.Settings());
}


static BString
no_touchpad()
{
	return pointing_device(true).IsEmpty()
		? B_TRANSLATE("No touchpad found") : "";
}


static void
add_touchpad_box(Tab& tab, const char* label, bool touchpad_settings::* field)
{
	Setting& setting = tab.Add(kCheck, label);
	setting.blocked = no_touchpad;
	setting.get = [field]() {
		return read_touchpad([field](touchpad_settings& settings) {
			return on_off(settings.*field);
		});
	};
	setting.set = [field](const BString& value) {
		return with_touchpad([&](TouchpadPref& touchpad) {
			touchpad.Settings().*field = value == "on";
		});
	};
}


static void
add_touchpad_tab(Page& page)
{
	Tab& tab = page.Add("touchpad", B_TRANSLATE("Touchpad"));
	add_touchpad_box(tab, B_TRANSLATE("Two finger scrolling"),
		&touchpad_settings::scroll_twofinger);
	add_touchpad_box(tab, B_TRANSLATE("Natural scrolling"),
		&touchpad_settings::scroll_twofinger_natural_scrolling);

	Setting& speed = tab.Add(kRange, B_TRANSLATE("Trackpad speed"));
	speed.max = 1000;
	speed.minLabel = B_TRANSLATE("Slow");
	speed.maxLabel = B_TRANSLATE("Fast");
	speed.blocked = no_touchpad;
	speed.get = []() {
		return read_touchpad([](touchpad_settings& settings) {
			return number(speed_to_slider(settings.trackpad_speed));
		});
	};
	speed.set = [](const BString& value) {
		return with_touchpad([&](TouchpadPref& touchpad) {
			// SetSpeed() takes the slider's value.
			touchpad.SetSpeed(atoi(value.String()));
		});
	};

	Setting& tap = tab.Add(kRange, B_TRANSLATE("Tapping sensitivity"),
		kAdvanced);
	tap.max = 50;
	tap.minLabel = B_TRANSLATE("Off");
	tap.maxLabel = B_TRANSLATE("High");
	tap.standard = number(kDefaultTouchpadSettings.tapgesture_sensibility);
	tap.blocked = no_touchpad;
	tap.get = []() {
		return read_touchpad([](touchpad_settings& settings) {
			return number(settings.tapgesture_sensibility);
		});
	};
	tap.set = [](const BString& value) {
		return with_touchpad([&](TouchpadPref& touchpad) {
			touchpad.Settings().tapgesture_sensibility
				= atoi(value.String());
		});
	};
}


// #pragma mark - Keyboard


static status_t
current_keymap(entry_ref& ref)
{
	BPath path;
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, &path);
	if (status == B_OK)
		status = path.Append("Key_map");
	return status == B_OK ? get_ref_for_path(path.Path(), &ref) : status;
}


/*!	The login screen's layout. A new account starts with it. */
static BString
login_keymap()
{
	BFile file("/etc/kanso/keymap", B_READ_ONLY);
	char text[256];
	ssize_t length = file.InitCheck() == B_OK
		? file.Read(text, sizeof(text) - 1) : 0;
	if (length <= 0)
		return "US.keymap";
	text[length] = '\0';
	text[strcspn(text, "\r\n")] = '\0';
	return text;
}


static std::vector<Choice>
keymaps()
{
	std::vector<Choice> list;
	BPath path;
	if (find_directory(B_SYSTEM_DATA_DIRECTORY, &path) != B_OK)
		return list;
	path.Append("Keymaps");
	BDirectory directory(path.Path());
	entry_ref ref;
	while (directory.GetNextRef(&ref) == B_OK) {
		// A list of the names is in the folder too.
		if (!BString(ref.name).EndsWith(".keymap"))
			continue;
		Choice choice;
		choice.value = ref.name;
		choice.label = B_TRANSLATE_NOCOLLECT_ALL((ref.name), "KeymapNames",
			NULL);
		choice.label.RemoveLast(".keymap");
		list.push_back(choice);
	}
	std::sort(list.begin(), list.end(), [](const Choice& a, const Choice& b) {
		return a.label.ICompare(b.label) < 0;
	});
	return list;
}


static void
add_keyboard_tab(Page& page)
{
	Tab& tab = page.Add("keyboard", B_TRANSLATE("Keyboard"));
	Setting& rate = tab.Add(kRange, B_TRANSLATE("Key repeat rate"));
	rate.min = 20;
	rate.max = 300;
	rate.minLabel = B_TRANSLATE("Slow");
	rate.maxLabel = B_TRANSLATE("Fast");
	rate.get = []() {
		int32 value;
		return get_key_repeat_rate(&value) == B_OK ? number(value)
			: BString();
	};
	rate.set = [](const BString& value) {
		return set_key_repeat_rate(atoi(value.String()));
	};

	Setting& delay = tab.Add(kRange, B_TRANSLATE("Delay until key repeat"));
	delay.min = 250000;
	delay.max = 1000000;
	delay.minLabel = B_TRANSLATE("Short");
	delay.maxLabel = B_TRANSLATE("Long");
	delay.get = []() {
		bigtime_t value;
		return get_key_repeat_delay(&value) == B_OK ? number(value)
			: BString();
	};
	delay.set = [](const BString& value) {
		return set_key_repeat_delay(atoi(value.String()));
	};

	Setting& map = tab.Add(kPick, B_TRANSLATE("My layout"));
	map.choices = keymaps;
	map.get = []() {
		entry_ref ref;
		BString name;
		if (current_keymap(ref) == B_OK)
			BNode(&ref).ReadAttrString("keymap:name", &name);
		if (name.IsEmpty())
			return login_keymap();
		// The Keymap panel's own default name has no ending.
		if (!name.EndsWith(".keymap"))
			name << ".keymap";
		return name;
	};
	map.set = [](const BString& value) -> status_t {
		BPath path;
		status_t status = find_directory(B_SYSTEM_DATA_DIRECTORY, &path);
		if (status != B_OK)
			return status;
		path.Append("Keymaps");
		path.Append(value);
		entry_ref from;
		entry_ref to;
		Keymap keymap;
		if ((status = get_ref_for_path(path.Path(), &from)) != B_OK
			|| (status = keymap.Load(from)) != B_OK
			|| (status = current_keymap(to)) != B_OK) {
			return status;
		}
		keymap.SetName(value);
		if ((status = keymap.Save(to)) != B_OK)
			return status;
		return keymap.Use();
	};

	// Keeps what was typed while the window is open. Nothing is saved.
	std::shared_ptr<BString> typed = std::make_shared<BString>();
	Setting& test = tab.Add(kText, B_TRANSLATE("Try typing here"), kSelector);
	test.get = [typed]() { return *typed; };
	test.set = [typed](const BString& value) -> status_t {
		*typed = value;
		return B_OK;
	};

	Setting& login = tab.Add(kPick, B_TRANSLATE("Login screen layout"),
		kAdmin);
	login.choices = keymaps;
	login.get = login_keymap;
	login.set = [](const BString& value) -> status_t {
		return set_login_keymap_through_gate(value);
	};

	add_program_button(tab, B_TRANSLATE("Layout editor"),
		B_TRANSLATE("Edit layout" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-Keymap", kAdvanced);
	add_program_button(tab, B_TRANSLATE("Shortcuts"),
		B_TRANSLATE("Edit shortcuts" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-Shortcuts", kAdvanced);
}


// #pragma mark - Bluetooth


struct BluetoothDevice {
	BString	address;
	BString	name;
	int32	type = 0;
	bool	paired = false;
	bool	connected = false;
};


struct BluetoothState {
	bool							read = false;
	bool							answered = false;
	bool							adapter = false;
	bool							powered = false;
	bool							visible = false;
	std::vector<BluetoothDevice>	devices;
};


typedef std::shared_ptr<BluetoothState> BluetoothRef;


/*!	Every request to the Bluetooth server is answered with its state. */
static BluetoothState
ask_bluetooth(BMessage request)
{
	BluetoothState state;
	state.read = true;
	BMessage reply;
	if (BMessenger(BTSV_SIGNATURE_TYPE).SendMessage(&request, &reply,
			5000000, 10000000) != B_OK) {
		return state;
	}
	state.answered = true;
	state.adapter = reply.GetInt32("count", 0) > 0;
	state.powered = reply.GetBool("powered", false);
	state.visible = reply.GetBool("discoverable", false);
	const char* address;
	for (int32 i = 0; reply.FindString("device_address", i, &address)
			== B_OK; i++) {
		BluetoothDevice device;
		device.address = address;
		device.name = reply.GetString("device_name", i, "");
		if (device.name.IsEmpty())
			device.name = address;
		device.type = reply.GetInt32("device_type", i, 0);
		device.paired = reply.GetBool("device_paired", i, false);
		device.connected = reply.GetBool("device_connected", i, false);
		state.devices.push_back(device);
	}
	return state;
}


static BString
no_bluetooth(const BluetoothRef& state)
{
	if (!state->read)
		return "";
	if (!state->answered)
		return B_TRANSLATE("The Bluetooth service is not running");
	return state->adapter ? "" : B_TRANSLATE("No Bluetooth adapter found");
}


class BluetoothPane : public ListPane {
public:
	BluetoothPane(SettingsWindow* window, const BluetoothRef& state)
		:
		ListPane(window),
		fState(state)
	{
		fMain = AddButton(B_TRANSLATE("Connect"), kMsgMain);
		fForget = AddButton(B_TRANSLATE("Forget"), kMsgOther);
		// Pairing asks for codes. That dialog is in the Bluetooth program.
		fAdd = AddButton(B_TRANSLATE("Add device" B_UTF8_ELLIPSIS),
			kMsgOpen);
	}

	virtual void Refresh()
	{
		std::vector<Entry> entries;
		for (const BluetoothDevice& device : fState->devices) {
			if (!device.paired)
				continue;
			Entry entry;
			entry.key = device.address;
			entry.title = device.name;
			entry.detail = device.connected ? B_TRANSLATE("Connected")
				: B_TRANSLATE("Paired, not connected");
			entries.push_back(entry);
		}
		BString why = no_bluetooth(fState);
		SetEntries(entries, !why.IsEmpty() ? why.String()
			: B_TRANSLATE("No device is paired with this PC."));
	}

	virtual void MessageReceived(BMessage* message)
	{
		const BluetoothDevice* device = _Device();
		switch (message->what) {
			case kMsgMain:
				if (device != NULL)
					_Send(device->connected ? BTSV_DISCONNECT : BTSV_CONNECT);
				break;
			case kMsgOther:
				if (device != NULL)
					_Send(BTSV_UNPAIR);
				break;
			case kMsgOpen:
				open_program("application/x-vnd.Kanso-Bluetooth");
				break;
			default:
				ListPane::MessageReceived(message);
		}
	}

protected:
	virtual void SelectionChanged()
	{
		const BluetoothDevice* device = _Device();
		fMain->SetEnabled(device != NULL && fState->powered);
		fMain->SetLabel(device != NULL && device->connected
			? B_TRANSLATE("Disconnect") : B_TRANSLATE("Connect"));
		fForget->SetEnabled(device != NULL && fState->powered);
		fAdd->SetEnabled(fState->adapter && fState->powered);
	}

private:
	const BluetoothDevice* _Device() const
	{
		const Entry* selected = Selected();
		for (const BluetoothDevice& device : fState->devices) {
			if (selected != NULL && device.address == selected->key)
				return &device;
		}
		return NULL;
	}

	void _Send(uint32 what)
	{
		BMessage request(what);
		request.AddString("address", _Device()->address);
		request.AddInt32("type", _Device()->type);
		fWindow->RunAside([request]() -> Worker::Done {
			ask_bluetooth(request);
			return Worker::Done();
		});
	}

	BluetoothRef	fState;
	BButton*		fMain;
	BButton*		fForget;
	BButton*		fAdd;
};


static void
add_bluetooth_tab(Page& page)
{
	Tab& tab = page.Add("bluetooth", B_TRANSLATE("Bluetooth"));
	BluetoothRef state = std::make_shared<BluetoothState>();
	tab.refresh = 3000000;
	tab.load = [state]() -> std::function<void()> {
		BluetoothState now = ask_bluetooth(BMessage(BTSV_GET_STATE));
		return [state, now]() { *state = now; };
	};

	struct Switch {
		const char*			label;
		uint32				what;
		const char*			key;
		bool BluetoothState::*	field;
	};
	const Switch kSwitches[] = {
		{B_TRANSLATE("Bluetooth on"), BTSV_SET_POWERED,
			"powered", &BluetoothState::powered},
		{B_TRANSLATE("Let other devices find this PC"),
			BTSV_SET_DISCOVERABLE, "discoverable",
			&BluetoothState::visible}
	};
	for (const Switch& one : kSwitches) {
		Setting& setting = tab.Add(kCheck, one.label, kSlow);
		bool BluetoothState::* field = one.field;
		uint32 what = one.what;
		const char* key = one.key;
		setting.blocked = [state]() { return no_bluetooth(state); };
		setting.get = [state, field]() {
			return state->read ? on_off((*state).*field) : BString();
		};
		// The tab is read again after this, which shows what came of it.
		setting.set = [what, key](const BString& value) -> status_t {
			BMessage request(what);
			request.AddBool(key, value == "on");
			return ask_bluetooth(request).answered ? B_OK : B_TIMED_OUT;
		};
	}
	tab.Add(kView, B_TRANSLATE("Bluetooth devices")).make
		= [state](SettingsWindow* window) -> BView* {
			return new BluetoothPane(window, state);
		};
}


// #pragma mark - Printers


struct Printer {
	BString	name;
	BString	detail;
	bool	standard = false;
};


typedef std::shared_ptr<std::vector<Printer>> PrintersRef;


static std::vector<Printer>
read_printers()
{
	std::vector<Printer> list;
	PrintStore store;
	PrinterState state = PrinterState::Read();
	BMessage records;
	if (store.ListPrinters(&records) != B_OK)
		return list;
	const char* name;
	for (int32 i = 0; records.FindString("name", i, &name) == B_OK; i++) {
		Printer printer;
		printer.name = name;
		printer.standard = records.GetBool("active", i, false);
		BString transport(records.GetString("transport", i, ""));
		printer.detail = B_TRANSLATE("Ready");
		if (transport == "cups") {
			const ReadyPrinter* ready
				= state.Find(records.GetString("address", i, ""));
			if (ready == NULL)
				printer.detail = B_TRANSLATE("Not found now");
			else if (!ready->reason.empty())
				printer.detail = ready->reason.c_str();
			else if (ready->state == "printing")
				printer.detail = B_TRANSLATE("Printing");
			else if (ready->state == "stopped")
				printer.detail = B_TRANSLATE("Stopped");
		} else if (transport == "pdf")
			printer.detail = B_TRANSLATE("Saves in your Documents folder");
		if (printer.standard)
			printer.detail << ". " << B_TRANSLATE("Default printer");
		list.push_back(printer);
	}
	return list;
}


class PrintersPane : public ListPane {
public:
	PrintersPane(SettingsWindow* window, const PrintersRef& state)
		:
		ListPane(window),
		fState(state)
	{
		fDefault = AddButton(B_TRANSLATE("Make default"), kMsgMain);
		AddButton(B_TRANSLATE("Look for printers"), kMsgOther);
		AddButton(B_TRANSLATE("Jobs and test page" B_UTF8_ELLIPSIS),
			kMsgOpen);
	}

	virtual void Refresh()
	{
		std::vector<Entry> entries;
		for (const Printer& printer : *fState) {
			Entry entry;
			entry.key = printer.name;
			entry.title = printer.name;
			entry.detail = printer.detail;
			entries.push_back(entry);
		}
		SetEntries(entries, B_TRANSLATE("No printer yet. Printers are found "
			"on their own."));
	}

	virtual void MessageReceived(BMessage* message)
	{
		const Entry* selected = Selected();
		switch (message->what) {
			case kMsgMain:
				if (selected != NULL) {
					status_t status = PrintStore().SetActive(selected->key);
					fWindow->SetStatus(status == B_OK
						? B_TRANSLATE("Changes apply at once.")
						: strerror(status));
					fWindow->Reload();
				}
				break;
			case kMsgOther:
				fWindow->SetStatus(PrinterState::Ask("look")
					? B_TRANSLATE("Looking for printers" B_UTF8_ELLIPSIS)
					: B_TRANSLATE("The printing service is not running."));
				break;
			case kMsgOpen:
				open_program("application/x-vnd.Be-PRNT");
				break;
			default:
				ListPane::MessageReceived(message);
		}
	}

protected:
	virtual void SelectionChanged()
	{
		const Entry* selected = Selected();
		bool can = false;
		for (const Printer& printer : *fState) {
			if (selected != NULL && printer.name == selected->key)
				can = !printer.standard;
		}
		fDefault->SetEnabled(can);
	}

private:
	PrintersRef	fState;
	BButton*	fDefault;
};


static void
add_printers_tab(Page& page)
{
	Tab& tab = page.Add("printers", B_TRANSLATE("Printers"));
	PrintersRef state = std::make_shared<std::vector<Printer>>();
	tab.refresh = 3000000;
	tab.load = [state]() -> std::function<void()> {
		std::vector<Printer> now = read_printers();
		return [state, now]() { *state = now; };
	};
	tab.Add(kView, B_TRANSLATE("Printers of this PC")).make
		= [state](SettingsWindow* window) -> BView* {
			return new PrintersPane(window, state);
		};
}


Page
make_devices_page()
{
	Page page;
	page.id = "devices";
	page.name = B_TRANSLATE("Devices & Input");
	add_mouse_tab(page);
	add_touchpad_tab(page);
	add_keyboard_tab(page);
	add_bluetooth_tab(page);
	add_printers_tab(page);

	Tab& joystick = page.Add("joystick", B_TRANSLATE("Joystick"));
	add_program_button(joystick, B_TRANSLATE("Joystick"),
		B_TRANSLATE("Set up" B_UTF8_ELLIPSIS),
		"application/x-vnd.Kanso-JoystickSetup", kAdvanced);

	Tab& all = page.Add("all", B_TRANSLATE("All devices"));
	all.Add(kView, B_TRANSLATE("Device list"), kAdvanced).make
		= [](SettingsWindow*) -> BView* {
			DevicesView* view = new DevicesView();
			// It can't block a driver, and only says so.
			view->FindView("block")->Hide();
			view->FindView("notice")->Hide();
			return view;
		};
	return page;
}
