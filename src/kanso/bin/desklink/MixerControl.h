/*
 * Copyright 2003-2026, Haiku. All rights reserved.
 * Distributed under the terms of the MIT license.
 *
 * Rewritten for Kanso: PipeWire volume control via pw-cli.
 */
#ifndef MIXER_CONTROL_H
#define MIXER_CONTROL_H


#include <SupportDefs.h>

#include <string>

#define VOLUME_USE_MIXER		0
#define VOLUME_USE_PHYS_OUTPUT	1


class MixerControl {
public:
							MixerControl();
							~MixerControl();

			bool			Connect(float* _value = NULL, const char** _error = NULL);
			bool			IsConnected();

			void			SetVolumeWhich(int32 volumeWhich) { fVolumeWhich = volumeWhich; }
			int32			VolumeWhich() const { return fVolumeWhich; }

			void			SetBeep(bool beep) { fBeep = beep; }
			int32			Beep() const { return fBeep; }

			void			SetMuted(bool mute);
			bool			IsMuted();

			void			SetVolume(float volume);
			void			ChangeVolumeBy(float value);
			float			Volume() const;

			float			Minimum() const { return 0.0f; }
			float			Maximum() const { return 1.0f; }

private:
			void			_Disconnect();
			void			_LoadSettings();
			void			_SaveSettings();

			bool			_ReadProps(float* volume, bool* mute) const;

			int32			fVolumeWhich;
			bool			fBeep;
			bool			fConnected;
			std::string		fSinkName;
};


#endif	// MIXER_CONTROL_H
