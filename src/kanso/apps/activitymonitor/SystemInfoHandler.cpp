/*
 * Copyright 2008, François Revol, revol@free.fr. All rights reserved.
 * Distributed under the terms of the MIT License.
 */


#include "SystemInfoHandler.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>

#include <Catalog.h>
#include <Clipboard.h>
#include <Drivers.h>
#include <Handler.h>
#include <Input.h>
#include <List.h>
#include <Messenger.h>
#include <Roster.h>

#undef B_TRANSLATION_CONTEXT
#define B_TRANSLATION_CONTEXT "SystemInfoHandler"


SystemInfoHandler::SystemInfoHandler()
	: BHandler("SystemInfoHandler")
{
	fRunningApps = 0;
	fClipboardSize = 0;
	fClipboardTextSize = 0;
	fThermalZoneName = B_TRANSLATE("No thermal sensor");

	// Linux thermal zones publish a type and a millidegree temperature.
	// Kanso's /dev/power/acpi_thermal device is not present here.
	DIR* dir = opendir("/sys/class/thermal");
	if (dir == NULL)
		return;
	while (dirent* entry = readdir(dir)) {
		if (strncmp(entry->d_name, "thermal_zone", 12) != 0)
			continue;
		BString path;
		path.SetToFormat("/sys/class/thermal/%s", entry->d_name);
		BString typePath(path);
		typePath << "/type";
		FILE* typeFile = fopen(typePath.String(), "r");
		if (typeFile == NULL)
			continue;
		char buffer[256];
		bool gotType = fgets(buffer, sizeof(buffer), typeFile) != NULL;
		fclose(typeFile);
		if (!gotType)
			continue;
		size_t length = strlen(buffer);
		if (length > 0 && buffer[length - 1] == '\n')
			buffer[length - 1] = '\0';
		if (buffer[0] == '\0')
			continue;
		fThermalPath = path;
		fThermalZoneName = buffer;
		break;
	}
	closedir(dir);
}


SystemInfoHandler::~SystemInfoHandler()
{
}


status_t
SystemInfoHandler::Archive(BMessage* data, bool deep) const
{
	// we don't want ourselves to be archived at all...
	// return BHandler::Archive(data, deep);
	return B_OK;
}


void
SystemInfoHandler::StartWatching()
{
	status_t status;
	fRunningApps = 0;
	fClipboardSize = 0;
	fClipboardTextSize = 0;
	// running applications count
	BList teamList;
	if (be_roster) {
		be_roster->StartWatching(BMessenger(this),
			B_REQUEST_LAUNCHED | B_REQUEST_QUIT);
		be_roster->GetAppList(&teamList);
		fRunningApps = teamList.CountItems();
		teamList.MakeEmpty();
	}

	// useless clipboard size
	if (be_clipboard) {
		be_clipboard->StartWatching(BMessenger(this));
		_UpdateClipboardData();
	}

	watch_input_devices(BMessenger(this), true);
}


void
SystemInfoHandler::StopWatching()
{
	watch_input_devices(BMessenger(this), false);
	if (be_clipboard)
		be_clipboard->StopWatching(BMessenger(this));
	if (be_roster)
		be_roster->StopWatching(BMessenger(this));
}


void
SystemInfoHandler::MessageReceived(BMessage* message)
{
	switch (message->what) {
		case B_SOME_APP_LAUNCHED:
			fRunningApps++;
			// TODO: maybe resync periodically in case we miss one
			break;
		case B_SOME_APP_QUIT:
			fRunningApps--;
			// TODO: maybe resync periodically in case we miss one
			break;
		case B_CLIPBOARD_CHANGED:
			_UpdateClipboardData();
			break;
		default:
			message->PrintToStream();
			BHandler::MessageReceived(message);
	}
}


uint32
SystemInfoHandler::RunningApps() const
{
	return fRunningApps;
}


uint32
SystemInfoHandler::ClipboardSize() const
{
	return fClipboardSize;
}


uint32
SystemInfoHandler::ClipboardTextSize() const
{
	return fClipboardTextSize;
}


float
SystemInfoHandler::Temperature() const
{
	float temperature = std::nanf("");
	if (fThermalPath.Length() == 0)
		return temperature;

	// temp is millidegrees Celsius. A missing file stays NaN.
	BString tempPath(fThermalPath);
	tempPath << "/temp";
	FILE* tempFile = fopen(tempPath.String(), "r");
	if (tempFile == NULL)
		return temperature;
	long milli = 0;
	if (fscanf(tempFile, "%ld", &milli) == 1)
		temperature = static_cast<float>(milli) / 1000.0f;
	fclose(tempFile);

	return temperature;
}


const BString&
SystemInfoHandler::ThermalZone() const
{
	return fThermalZoneName;
}


void
SystemInfoHandler::_UpdateClipboardData()
{
	fClipboardSize = 0;
	fClipboardTextSize = 0;

	if (be_clipboard == NULL || !be_clipboard->Lock())
		return;

	BMessage* data = be_clipboard->Data();
	if (data) {
		ssize_t size = data->FlattenedSize();
		fClipboardSize = size < 0 ? 0 : (uint32)size;

		const void* text;
		ssize_t textSize;
		if (data->FindData("text/plain", B_MIME_TYPE, &text, &textSize) >= B_OK)
			fClipboardTextSize = textSize;
	}

	be_clipboard->Unlock();
}

