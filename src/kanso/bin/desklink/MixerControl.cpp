/*
 * Copyright 2003-2026, Haiku. All rights reserved.
 * Distributed under the terms of the MIT license.
 *
 * Rewritten for Kanso: PipeWire volume control via pw-cli.
 */


#include "MixerControl.h"

#include <string.h>
#include <stdio.h>
#include <stdlib.h>

#include <File.h>
#include <FindDirectory.h>
#include <Message.h>
#include <Path.h>
#include <KansoSessionPaths.h>


static const char* kSettingsFile = "x-vnd.Kanso-desklink";


static std::string
_FindDefaultSink()
{
	kanso_session::EnsureRuntimeEnv();
	std::string path = kanso_session::RuntimeFile("kanso-default.sink");
	FILE* f = fopen(path.c_str(), "r");
	if (f == NULL)
		return std::string();

	char buf[256];
	buf[0] = '\0';
	if (fgets(buf, sizeof(buf), f) != NULL)
		buf[strcspn(buf, "\r\n")] = '\0';
	fclose(f);
	return std::string(buf);
}


MixerControl::MixerControl()
	:
	fVolumeWhich(VOLUME_USE_MIXER),
	fBeep(true),
	fConnected(false)
{
	_LoadSettings();
}


MixerControl::~MixerControl()
{
	_SaveSettings();
}


bool
MixerControl::Connect(float* _value, const char** _error)
{
	_Disconnect();

	fSinkName = _FindDefaultSink();
	if (fSinkName.empty()) {
		if (_error != NULL)
			*_error = "No default audio sink";
		if (_value != NULL)
			*_value = 0;
		return false;
	}

	fConnected = true;

	if (_value != NULL) {
		float vol = 0.0f;
		if (_ReadProps(&vol, NULL))
			*_value = vol;
		else
			*_value = 0.0f;
	}

	return true;
}


bool
MixerControl::IsConnected()
{
	return fConnected;
}


void
MixerControl::SetMuted(bool mute)
{
	if (!fConnected || fSinkName.empty())
		return;

	char cmd[512];
	snprintf(cmd, sizeof(cmd),
		"pw-cli set-param %s Props '{ mute: %s }' >/dev/null 2>&1",
		fSinkName.c_str(), mute ? "true" : "false");
	system(cmd);
}


bool
MixerControl::IsMuted()
{
	if (!fConnected)
		return false;

	bool mute = false;
	_ReadProps(NULL, &mute);
	return mute;
}


void
MixerControl::SetVolume(float volume)
{
	if (!fConnected || fSinkName.empty())
		return;

	if (volume < 0.0f)
		volume = 0.0f;
	else if (volume > 1.0f)
		volume = 1.0f;

	char cmd[512];
	snprintf(cmd, sizeof(cmd),
		"pw-cli set-param %s Props '{ volume: %f }' >/dev/null 2>&1",
		fSinkName.c_str(), volume);
	system(cmd);
}


void
MixerControl::ChangeVolumeBy(float value)
{
	if (!fConnected || value == 0.0f)
		return;

	float vol = Volume();
	SetVolume(vol + value);
}


float
MixerControl::Volume() const
{
	if (!fConnected)
		return 0.0f;

	float vol = 0.0f;
	_ReadProps(&vol, NULL);
	return vol;
}


void
MixerControl::_Disconnect()
{
	fConnected = false;
	fSinkName.clear();
}


bool
MixerControl::_ReadProps(float* volume, bool* mute) const
{
	if (fSinkName.empty())
		return false;

	char cmd[512];
	snprintf(cmd, sizeof(cmd),
		"pw-cli enum-params %s Props 2>/dev/null",
		fSinkName.c_str());

	FILE* pipe = popen(cmd, "r");
	if (pipe == NULL)
		return false;

	bool gotVolume = false;
	bool gotMute = false;
	char line[256];

	while (fgets(line, sizeof(line), pipe) != NULL) {
		if (volume != NULL && !gotVolume
				&& strstr(line, "Props:volume") != NULL) {
			if (fgets(line, sizeof(line), pipe) != NULL) {
				char* fval = strstr(line, "Float");
				if (fval != NULL) {
					*volume = strtof(fval + 6, NULL);
					gotVolume = true;
				}
			}
		}

		if (mute != NULL && !gotMute
				&& strstr(line, "Props:mute") != NULL
				&& strstr(line, "softMute") == NULL
				&& strstr(line, "monitorMute") == NULL) {
			if (fgets(line, sizeof(line), pipe) != NULL) {
				*mute = (strstr(line, "true") != NULL);
				gotMute = true;
			}
		}
	}

	pclose(pipe);
	return gotVolume || gotMute;
}


void
MixerControl::_LoadSettings()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path, false) < B_OK)
		return;

	path.Append(kSettingsFile);

	BFile settings(path.Path(), B_READ_ONLY);
	if (settings.InitCheck() != B_OK)
		return;

	BMessage message;
	if (message.Unflatten(&settings) != B_OK)
		return;

	int32 volumeWhich;
	if (message.FindInt32("volwhich", &volumeWhich) == B_OK)
		SetVolumeWhich(volumeWhich);

	bool dontBeep;
	if (message.FindBool("dontbeep", &dontBeep) == B_OK)
		SetBeep(!dontBeep);
}


void
MixerControl::_SaveSettings()
{
	BPath path;
	if (find_directory(B_USER_SETTINGS_DIRECTORY, &path, false) != B_OK)
		return;

	path.Append(kSettingsFile);

	BFile settings(path.Path(), B_WRITE_ONLY | B_CREATE_FILE | B_ERASE_FILE);
	if (settings.InitCheck() != B_OK)
		return;

	BMessage message('CNFG');
	message.AddInt32("volwhich", VolumeWhich());
	message.AddBool("dontbeep", !Beep());

	ssize_t size = 0;
	message.Flatten(&settings, &size);
}
