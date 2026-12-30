/*
 * Copyright 2002-2008, Werner Freytag. All rights reserved.
 * Copyright 2009, Haiku, Inc. All rights reserved.
 * Copyright 2026, Kanso OS.
 * Distributed under the terms of the MIT License.
 */
#include "Controls.h"

#include <File.h>
#include <FindDirectory.h>
#include <Path.h>

#include <stdlib.h>
#include <string.h>


void
ControlState::Reset(const int16* axes, int32 count)
{
	for (int32 i = 0; i < kAxisControls / 2; i++) {
		fStart[i] = i < count ? axes[i] : 0;
		fMoved[i] = false;
	}
	fHeld = 0;
}


uint64
ControlState::Update(const int16* axes, int32 count, uint8 hat, uint32 buttons)
{
	uint64 held = 0;
	for (int32 i = 0; i < count && i < kAxisControls / 2; i++) {
		// Until an axis first moves, its value can be an empty 0 that looks
		// like a stick held to one side.
		if (abs(axes[i] - fStart[i]) > 1000)
			fMoved[i] = true;
		if (!fMoved[i])
			continue;
		uint64 minus = (uint64)1 << (i * 2);
		uint64 plus = minus << 1;
		if (axes[i] < -((fHeld & minus) != 0 ? kReleasePoint : kPressPoint))
			held |= minus;
		if (axes[i] > ((fHeld & plus) != 0 ? kReleasePoint : kPressPoint))
			held |= plus;
	}
	// 1 is up, then clockwise; the even numbers are corners.
	if (hat == 8 || hat == 1 || hat == 2)
		held |= (uint64)1 << kFirstHat;
	if (hat >= 2 && hat <= 4)
		held |= (uint64)1 << (kFirstHat + 1);
	if (hat >= 4 && hat <= 6)
		held |= (uint64)1 << (kFirstHat + 2);
	if (hat >= 6 && hat <= 8)
		held |= (uint64)1 << (kFirstHat + 3);
	held |= (uint64)buttons << kFirstButton;
	fHeld = held;
	return held;
}


bool
Controller::Open(int32 index)
{
	char port[B_OS_NAME_LENGTH];
	if (fJoystick.GetDeviceName(index, port, sizeof(port)) != B_OK
		|| fJoystick.Open(port) != B_OK)
		return false;
	if (fJoystick.GetControllerName(&fName) != B_OK)
		fName = port;
	int16 axes[16] = {};
	fJoystick.GetAxisValues(axes);
	fState.Reset(axes, fJoystick.CountAxes());
	return true;
}


bool
Controller::Read(uint64* held)
{
	if (fJoystick.Update() != B_OK)
		return false;
	int16 axes[16] = {};
	uint8 hats[4] = {};
	fJoystick.GetAxisValues(axes);
	fJoystick.GetHatValues(hats);
	*held = fState.Update(axes, fJoystick.CountAxes(), hats[0],
		fJoystick.ButtonValues());
	return true;
}


bool
Controller::Has(int32 control)
{
	if (control < kFirstHat)
		return control / 2 < fJoystick.CountAxes();
	if (control < kFirstButton)
		return fJoystick.CountHats() > 0;
	return control - kFirstButton < fJoystick.CountButtons();
}


BString
Controller::ControlName(int32 control)
{
	static const char* kStick[] = { "Left stick left", "Left stick right",
		"Left stick up", "Left stick down" };
	static const char* kPad[] = { "D-pad up", "D-pad right", "D-pad down",
		"D-pad left" };
	BString name;
	if (control < 4)
		name = kStick[control];
	else if (control < kFirstHat) {
		name.SetToFormat("Axis %d %s", (int)(control / 2 + 1),
			control % 2 == 0 ? "\xe2\x88\x92" : "+");
	} else if (control < kFirstButton)
		name = kPad[control - kFirstHat];
	else
		name.SetToFormat("Button %d", (int)(control - kFirstButton + 1));
	return name;
}


static status_t
SettingsPath(BPath* path)
{
	status_t status = find_directory(B_USER_SETTINGS_DIRECTORY, path, true);
	return status == B_OK ? path->Append(kSettingsFile) : status;
}


status_t
LoadSettings(BMessage* settings)
{
	BPath path;
	BFile file;
	status_t status = SettingsPath(&path);
	if (status == B_OK)
		status = file.SetTo(path.Path(), B_READ_ONLY);
	if (status == B_OK)
		status = settings->Unflatten(&file);
	return status;
}


status_t
SaveSettings(const BMessage& settings)
{
	BPath path;
	BFile file;
	status_t status = SettingsPath(&path);
	if (status == B_OK) {
		status = file.SetTo(path.Path(),
			B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	}
	if (status == B_OK)
		status = settings.Flatten(&file);
	return status;
}


bool
FindMap(const BMessage& preset, const char* controller, BMessage* map,
	int32* index)
{
	for (int32 i = 0; preset.FindMessage("map", i, map) == B_OK; i++) {
		const char* name;
		if (map->FindString("controller", &name) == B_OK
			&& strcmp(name, controller) == 0) {
			if (index != NULL)
				*index = i;
			return true;
		}
	}
	map->MakeEmpty();
	return false;
}


bool
FindKey(const BMessage& map, int32 control, BMessage* key)
{
	int32 known;
	for (int32 i = 0; map.FindInt32("control", i, &known) == B_OK; i++) {
		if (known == control)
			return map.FindMessage("key", i, key) == B_OK;
	}
	return false;
}


void
SetKey(BMessage* map, int32 control, const BMessage* key)
{
	int32 known;
	for (int32 i = 0; map->FindInt32("control", i, &known) == B_OK; i++) {
		if (known == control) {
			map->RemoveData("control", i);
			map->RemoveData("key", i);
			break;
		}
	}
	if (key != NULL) {
		map->AddInt32("control", control);
		map->AddMessage("key", key);
	}
}


bool
SelectedPreset(const BMessage& settings, BMessage* preset)
{
	int32 selected = 0;
	settings.FindInt32("selected", &selected);
	return settings.FindMessage("preset", selected, preset) == B_OK;
}
