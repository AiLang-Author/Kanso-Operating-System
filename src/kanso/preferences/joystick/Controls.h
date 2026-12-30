/*
 * Copyright 2002-2008, Werner Freytag. All rights reserved.
 * Copyright 2009, Haiku, Inc. All rights reserved.
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT License.
 */
#ifndef CONTROLS_H
#define CONTROLS_H

#include <Joystick.h>
#include <Message.h>
#include <String.h>
#include <SupportDefs.h>

// Shared by the window and the input_server add-on.
#define kSignature		"application/x-vnd.Kanso-JoystickSetup"
#define kSettingsFile	"JoystickSetup_settings"
#define kInputDevice	"Joystick Setup"

// BInputDevice::Control() codes. kUseSettings carries the settings message.
enum {
	kUseSettings	= 'jset',
	kPauseKeys		= 'jpau',
};

// Every direction and button is one control. A set of controls is a uint64.
const int32 kAxisControls = 16;		// eight axes, minus and plus
const int32 kFirstHat = kAxisControls;
const int32 kFirstButton = kFirstHat + 4;
const int32 kControlCount = kFirstButton + 32;

// How far an axis has to move, of 32767.
const int32 kPressPoint = 16000;
const int32 kReleasePoint = 12000;


// Works out which controls are held. Kept apart from the device for tests.
class ControlState {
public:
							ControlState() { Reset(NULL, 0); }

			void			Reset(const int16* axes, int32 count);
			uint64			Update(const int16* axes, int32 count, uint8 hat,
								uint32 buttons);

private:
			int16			fStart[kAxisControls / 2];
			bool			fMoved[kAxisControls / 2];
			uint64			fHeld;
};


class Controller {
public:
			bool			Open(int32 index);
			void			Close() { fJoystick.Close(); }

							// False once the controller is gone.
			bool			Read(uint64* held);

			const char*		Name() const { return fName.String(); }
			bool			Has(int32 control);

	static	BString			ControlName(int32 control);

private:
			BJoystick		fJoystick;
			ControlState	fState;
			BString			fName;
};


// Settings message: bool "active", int32 "selected", message "preset" each
// with a string "name" and messages "map". A map has the string "controller",
// and an int32 "control" and a message "key" (a B_KEY_DOWN) for each entry.
status_t	LoadSettings(BMessage* settings);
status_t	SaveSettings(const BMessage& settings);
bool		FindMap(const BMessage& preset, const char* controller,
				BMessage* map, int32* index = NULL);
bool		FindKey(const BMessage& map, int32 control, BMessage* key);
void		SetKey(BMessage* map, int32 control, const BMessage* key);
bool		SelectedPreset(const BMessage& settings, BMessage* preset);

#endif
