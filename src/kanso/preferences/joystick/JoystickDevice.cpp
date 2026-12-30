/*
 * Copyright 2002-2008, Werner Freytag. All rights reserved.
 * Copyright 2009, Haiku, Inc. All rights reserved.
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT License.
 */
// The input_server add-on: reads controllers with BJoystick and sends the
// key chosen for each control.
#include <InputServerDevice.h>

#include <Autolock.h>
#include <Locker.h>
#include <OS.h>

#include <string.h>

#include "Controls.h"


static const int32 kMaxControllers = 8;
static const bigtime_t kPollInterval = 8000;
static const bigtime_t kScanInterval = 2000000;


class JoystickDevice : public BInputServerDevice {
public:
								JoystickDevice();

	virtual	status_t			InitCheck();
	virtual	status_t			Start(const char* name, void* cookie);
	virtual	status_t			Stop(const char* name, void* cookie);
	virtual	status_t			Control(const char* name, void* cookie,
									uint32 code, BMessage* message);

private:
	static	status_t			_Entry(void* self);
			void				_Loop();
			void				_Scan(bool again);
			void				_Use(const BMessage& settings);
			void				_FindMaps();
			void				_Send(int32 index, uint64 now);
			void				_SendKey(int32 index, int32 control, bool down);

			BLocker				fLock;
			thread_id			fThread;
			volatile bool		fQuit;
			bool				fActive;
			bool				fPaused;
			BMessage			fPreset;
			Controller			fController[kMaxControllers];
			BMessage			fMap[kMaxControllers];
			uint64				fHeld[kMaxControllers];
			int32				fCount;
			uint8				fStates[16];
};


JoystickDevice::JoystickDevice()
	:
	fLock("joystick setup"),
	fThread(-1),
	fQuit(false),
	fActive(false),
	fPaused(false),
	fCount(0)
{
	memset(fHeld, 0, sizeof(fHeld));
	memset(fStates, 0, sizeof(fStates));
}


status_t
JoystickDevice::InitCheck()
{
	static input_device_ref device
		= { (char*)kInputDevice, B_KEYBOARD_DEVICE, NULL };
	input_device_ref* list[] = { &device, NULL };
	return RegisterDevices(list);
}


status_t
JoystickDevice::Start(const char*, void*)
{
	if (fThread >= 0)
		return B_OK;
	BMessage settings;
	if (LoadSettings(&settings) == B_OK) {
		BAutolock locked(fLock);
		_Use(settings);
	}
	fQuit = false;
	fThread = spawn_thread(_Entry, "joystick setup", B_DISPLAY_PRIORITY, this);
	if (fThread < 0)
		return fThread;
	return resume_thread(fThread);
}


status_t
JoystickDevice::Stop(const char*, void*)
{
	fQuit = true;
	status_t result;
	if (fThread >= 0)
		wait_for_thread(fThread, &result);
	fThread = -1;
	return B_OK;
}


status_t
JoystickDevice::Control(const char*, void*, uint32 code, BMessage* message)
{
	BAutolock locked(fLock);
	if (code == kPauseKeys) {
		for (int32 i = 0; i < fCount; i++)
			_Send(i, 0);
		fPaused = true;
	} else if (code == kUseSettings && message != NULL) {
		_Use(*message);
		fPaused = false;
	}
	return B_OK;
}


status_t
JoystickDevice::_Entry(void* self)
{
	static_cast<JoystickDevice*>(self)->_Loop();
	return B_OK;
}


void
JoystickDevice::_Loop()
{
	bigtime_t nextScan = 0;
	while (!fQuit) {
		bool polling;
		{
			BAutolock locked(fLock);
			bool gone = false;
			for (int32 i = 0; i < fCount; i++) {
				uint64 now;
				if (!fController[i].Read(&now)) {
					gone = true;
					break;
				}
				if (fActive && !fPaused)
					_Send(i, now);
			}
			if (gone || system_time() >= nextScan) {
				_Scan(gone);
				nextScan = system_time() + kScanInterval;
			}
			polling = fActive && fCount > 0;
		}
		snooze(polling ? kPollInterval : 100000);
	}
	BAutolock locked(fLock);
	for (int32 i = 0; i < fCount; i++) {
		_Send(i, 0);
		fController[i].Close();
	}
	fCount = 0;
}


// Opens the controllers again when one came or went.
void
JoystickDevice::_Scan(bool again)
{
	BJoystick finder;
	int32 count = min_c(finder.CountDevices(), kMaxControllers);
	if (!again && count == fCount)
		return;
	for (int32 i = 0; i < fCount; i++) {
		_Send(i, 0);
		fController[i].Close();
	}
	fCount = 0;
	for (int32 i = 0; i < count; i++) {
		if (fController[fCount].Open(i))
			fHeld[fCount++] = 0;
	}
	_FindMaps();
}


void
JoystickDevice::_Use(const BMessage& settings)
{
	for (int32 i = 0; i < fCount; i++)
		_Send(i, 0);
	if (!SelectedPreset(settings, &fPreset))
		fPreset.MakeEmpty();
	fActive = settings.FindBool("active");
	_FindMaps();
}


void
JoystickDevice::_FindMaps()
{
	for (int32 i = 0; i < fCount; i++)
		FindMap(fPreset, fController[i].Name(), &fMap[i]);
}


void
JoystickDevice::_Send(int32 index, uint64 now)
{
	uint64 changed = now ^ fHeld[index];
	fHeld[index] = now;
	for (int32 i = 0; changed != 0; i++, changed >>= 1) {
		if ((changed & 1) != 0)
			_SendKey(index, i, ((now >> i) & 1) != 0);
	}
}


void
JoystickDevice::_SendKey(int32 index, int32 control, bool down)
{
	BMessage key;
	if (!FindKey(fMap[index], control, &key))
		return;
	int32 code = 0;
	key.FindInt32("key", &code);
	if (code > 0 && code < 128) {
		uint8 bit = 1 << (7 - code % 8);
		if (down)
			fStates[code / 8] |= bit;
		else
			fStates[code / 8] &= ~bit;
	}
	BMessage* event = new BMessage(key);
	event->what = down ? B_KEY_DOWN : B_KEY_UP;
	event->RemoveName("when");
	event->AddInt64("when", system_time());
	event->RemoveName("states");
	event->AddData("states", B_UINT8_TYPE, fStates, sizeof(fStates));
	if (EnqueueMessage(event) != B_OK)
		delete event;
}


extern "C" _EXPORT BInputServerDevice*
instantiate_input_device()
{
	return new JoystickDevice();
}
