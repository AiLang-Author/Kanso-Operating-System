/*
 * Copyright 2009, Haiku, Inc. All rights reserved.
 * Distributed under the terms of the MIT License.
 */
#ifndef _JOYSTICK_H
#define _JOYSTICK_H


#include <OS.h>
#include <String.h>
#include <SupportDefs.h>


// A joystick or gamepad, wired or Bluetooth. Kanso opens the device through
// Init, so a program running as the signed-in user can read it.
//
// The fields hold the first stick on 0..4096 with 2048 as the center, the
// range older programs expect. GetAxisValues() reports every axis on
// -32768..32767, as Haiku does. Update() fails once the controller is gone;
// close it and look for devices again.
class BJoystick {
public:
							BJoystick();
	virtual					~BJoystick();

			status_t		Open(const char* portName);
			void			Close();

			status_t		Update();

			bigtime_t		timestamp;
			int16			horizontal;
			int16			vertical;
			bool			button1;
			bool			button2;

			int32			CountDevices();
			status_t		GetDeviceName(int32 index, char* name,
								size_t bufSize = B_OS_NAME_LENGTH);
			status_t		RescanDevices();

			int32			CountSticks();

			int32			CountAxes();
			status_t		GetAxisValues(int16* outValues,
								int32 forStick = 0);

								// 0 is centered, 1 is up, then clockwise.
			int32			CountHats();
			status_t		GetHatValues(uint8* outHats,
								int32 forStick = 0);

			int32			CountButtons();
			uint32			ButtonValues(int32 forStick = 0);

								// The name the maker gave the controller.
			status_t		GetControllerName(char* name, size_t bufSize);
			status_t		GetControllerName(BString* outName);

								// What the kernel knows the controller by. The
								// bus is a BUS_ value of <linux/input.h>.
			status_t		GetControllerID(uint16* outBus,
								uint16* outVendor, uint16* outProduct,
								uint16* outVersion);

								// The BTN_ or ABS_ code of <linux/input.h> behind
								// a button bit or an axis, or -1.
			int32			ButtonCode(int32 index);
			int32			AxisCode(int32 index);

private:
			struct State;

			void			_Refresh();
			void			_Publish();

			int				fFd;
			State*			fState;
			uint32			fButtons;
			int32			fButtonCount;
			uint16			fButtonCode[32];
			uint32			_reserved[2];
};


// Inline: this class is in libkanso, which does not link the support kit.
inline status_t
BJoystick::GetControllerName(BString* outName)
{
	if (outName == NULL)
		return B_BAD_VALUE;
	char name[128];
	status_t status = GetControllerName(name, sizeof(name));
	if (status == B_OK)
		outName->SetTo(name);
	return status;
}

#endif
