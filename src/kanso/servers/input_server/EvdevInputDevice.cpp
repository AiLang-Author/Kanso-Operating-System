#include "EvdevInputDevice.h"

#include <AppDefs.h>
#include <Application.h>
#include <InterfaceDefs.h>
#include <Message.h>
#include <TypeConstants.h>

#include <errno.h>
#include <pthread.h>
#include <string.h>

#include <sys/epoll.h>

#include "InputServer.h"
#include "KeyCodes.h"
#include "TeamMonitorWindow.h"


EvdevInputDevice::EvdevInputDevice()
	:
	fModifierKeys(),
	fModifiersChanged(false),
	fRun(false),
	fStarted(false)
{
	pthread_mutex_init(&fModifierLock, NULL);
	fKeys.activeDead = 0;
}


EvdevInputDevice::~EvdevInputDevice()
{
	Stop(NULL, NULL);
	pthread_mutex_destroy(&fModifierLock);
}


status_t
EvdevInputDevice::Start(const char* /*device*/, void* /*cookie*/)
{
	if (fStarted)
		return B_OK;

	status_t loaded = _LoadKeymap();
	if (loaded != B_OK)
		return loaded;
	fTranslator.SetKeyChars(&EvdevKeymapHook, &fKeys);

	int width = 800;
	int height = 600;
	if (gInputServer != NULL) {
		BRect frame = gInputServer->ScreenFrame();
		int frameWidth = (int)(frame.Width() + 1);
		int frameHeight = (int)(frame.Height() + 1);
		if (frameWidth > 1 && frameHeight > 1) {
			width = frameWidth;
			height = frameHeight;
		}
	}

	fManager.SetScreen(width, height);
	int opened = fManager.Open("/dev/input");
	if (opened < 0)
		return opened;

	fRun.store(true);
	int created = pthread_create(&fThread, NULL, &EvdevInputDevice::Thread, this);
	if (created != 0) {
		fRun.store(false);
		fManager.Close();
		return B_FROM_POSIX_ERROR(created);
	}
	fStarted = true;
	return B_OK;
}


status_t
EvdevInputDevice::Control(const char* device, void* cookie, uint32 code,
	BMessage* message)
{
	if (code == B_KEY_MAP_CHANGED)
		return _LoadKeymap();
	return BInputServerDevice::Control(device, cookie, code, message);
}


status_t
EvdevInputDevice::Stop(const char* /*device*/, void* /*cookie*/)
{
	if (!fStarted)
		return B_OK;
	fRun.store(false);
	pthread_join(fThread, NULL);
	fManager.Close();
	fStarted = false;
	return B_OK;
}


void
EvdevInputDevice::SetScreen(int width, int height)
{
	fManager.SetScreen(width, height);
}


void*
EvdevInputDevice::Thread(void* self)
{
	static_cast<EvdevInputDevice*>(self)->Loop();
	return NULL;
}


void
EvdevInputDevice::OnEvent(const kanso::InputEvent& event, void* user)
{
	static_cast<EvdevInputDevice*>(user)->Handle(event);
}


/*!	The keymap says which key is Command and which is Control, so the driver
	has to follow it: this is what the Keymap panel's "Switch shortcut keys"
	changes.
*/
status_t
EvdevInputDevice::_LoadKeymap()
{
	status_t status = EvdevKeymapLoad(&fKeys);
	if (status != B_OK)
		return status;

	const key_map& map = fKeys.map.Map();
	pthread_mutex_lock(&fModifierLock);
	fModifierKeys[0] = map.caps_key;
	fModifierKeys[1] = map.scroll_key;
	fModifierKeys[2] = map.num_key;
	fModifierKeys[3] = map.left_shift_key;
	fModifierKeys[4] = map.right_shift_key;
	fModifierKeys[5] = map.left_command_key;
	fModifierKeys[6] = map.right_command_key;
	fModifierKeys[7] = map.left_control_key;
	fModifierKeys[8] = map.right_control_key;
	fModifierKeys[9] = map.left_option_key;
	fModifierKeys[10] = map.right_option_key;
	fModifierKeys[11] = map.menu_key;
	fModifiersChanged.store(true);
	pthread_mutex_unlock(&fModifierLock);
	return B_OK;
}


void
EvdevInputDevice::_TakeModifierKeys()
{
	if (!fModifiersChanged.load())
		return;
	pthread_mutex_lock(&fModifierLock);
	fManager.SetModifierKeys(fModifierKeys);
	fModifiersChanged.store(false);
	pthread_mutex_unlock(&fModifierLock);
}


void
EvdevInputDevice::Loop()
{
	while (fRun.load()) {
		struct epoll_event event;
		int ready = epoll_wait(fManager.Fd(), &event, 1, 200);
		if (!fRun.load())
			break;
		if (ready < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		_TakeModifierKeys();
		if (ready <= 0)
			continue;
		if (gInputServer != NULL)
			gInputServer->UpdateScreen();
		fManager.Dispatch(&EvdevInputDevice::OnEvent, this);
	}
}


static BMessage*
message_from_wire(const kanso_input_event& event)
{
	BMessage* message = new BMessage(event.what);
	message->AddInt64("when", event.when_us);
	message->AddInt32("modifiers", (int32)event.modifiers);
	message->AddData("states", B_UINT8_TYPE, event.states, sizeof(event.states));

	if (event.what == B_MODIFIERS_CHANGED)
		message->AddInt32("be:old_modifiers", event.old_modifiers);

	bool key = event.what == B_KEY_DOWN || event.what == B_KEY_UP
		|| event.what == B_UNMAPPED_KEY_DOWN || event.what == B_UNMAPPED_KEY_UP;
	if (key) {
		message->AddInt32("key", (int32)event.key);
		if (event.raw_char >= 0)
			message->AddInt32("raw_char", event.raw_char);
		if (event.key_repeat >= 2)
			message->AddInt32("be:key_repeat", event.key_repeat);
		if (event.bytes_len > 0) {
			char text[7];
			memcpy(text, event.bytes, event.bytes_len);
			text[event.bytes_len] = '\0';
			message->AddData("bytes", B_STRING_TYPE, text, event.bytes_len + 1);
			for (uint8_t i = 0; i < event.bytes_len; i++)
				message->AddInt8("byte", (int8)event.bytes[i]);
		}
	}

	bool mouse = event.what == B_MOUSE_MOVED || event.what == B_MOUSE_DOWN
		|| event.what == B_MOUSE_UP;
	if (mouse || event.what == B_MOUSE_WHEEL_CHANGED) {
		message->AddInt32("buttons", event.buttons);
		message->AddPoint("where", BPoint(event.where_x, event.where_y));
	}
	if (mouse) {
		message->AddInt32("clicks", event.clicks);
		message->AddInt32("be:delta_x", event.delta_x);
		message->AddInt32("be:delta_y", event.delta_y);
	}
	if (event.what == B_MOUSE_WHEEL_CHANGED) {
		message->AddFloat("be:wheel_delta_x", event.wheel_x);
		message->AddFloat("be:wheel_delta_y", event.wheel_y);
	}
	return message;
}


// Kanso key 0x34 is Delete, the same code Haiku's keyboard device uses.
// Alt is B_COMMAND_KEY. Left and right Ctrl both set B_CONTROL_KEY.
static bool
is_ctrl_alt_delete(const kanso_input_event& event)
{
	bool key = event.what == B_KEY_DOWN || event.what == B_KEY_UP
		|| event.what == B_UNMAPPED_KEY_DOWN || event.what == B_UNMAPPED_KEY_UP;
	if (!key)
		return false;
	if (event.key != 0x34)
		return false;
	if ((event.modifiers & B_CONTROL_KEY) == 0)
		return false;
	if ((event.modifiers & B_COMMAND_KEY) == 0)
		return false;
	return true;
}


void
EvdevInputDevice::Handle(const kanso::InputEvent& event)
{
	// The power button opens the team monitor, which offers Restart and
	// Shut down. Its key code is a HID usage, outside every keymap table,
	// so it never reaches the translator.
	if (event.kansoKey == kanso::kKansoSystemPowerDown) {
		if (event.type == kanso::InputEvent::KeyDown && be_app != NULL)
			be_app->PostMessage(kMsgPowerButtonPressed);
		return;
	}

	kanso_input_event wire[2];
	int count = fTranslator.Translate(event, wire, 2);
	for (int i = 0; i < count; i++) {
		if (is_ctrl_alt_delete(wire[i])) {
			bool down = wire[i].what == B_KEY_DOWN
				|| wire[i].what == B_UNMAPPED_KEY_DOWN;
			if (down && wire[i].key_repeat < 2 && be_app != NULL)
				be_app->PostMessage(kMsgCtrlAltDelPressed);
			continue;
		}
		BMessage* message = message_from_wire(wire[i]);
		if (EnqueueMessage(message) != B_OK)
			delete message;
	}
}
