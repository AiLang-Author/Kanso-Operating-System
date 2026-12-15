/*
 * Tone-generator stand-in for Haiku's fluidlite SoftSynth.
 * The public BSynth / BMidiSynth calls are the same. Notes are
 * oscillators mixed into BSoundPlayer. No soundfont.
 */
#ifndef _SOFT_SYNTH_H
#define _SOFT_SYNTH_H

#include <Midi.h>
#include <SoundPlayer.h>
#include <Synth.h>

class BMidiConsumer;
class BMidiSynth;
class BSynth;

namespace BPrivate {

class BSoftSynth {
public:
	bool				InitCheck();

	void				Unload();
	bool				IsLoaded() const;

	status_t			SetDefaultInstrumentsFile();
	status_t			SetInstrumentsFile(const char* path);

	status_t			LoadAllInstruments();
	status_t			LoadInstrument(int16 instrument);
	status_t			UnloadInstrument(int16 instrument);
	status_t			RemapInstrument(int16 from, int16 to);
	void				FlushInstrumentCache(bool startStopCache);

	void				SetVolume(double volume);
	double				Volume(void) const;

	status_t			SetSamplingRate(int32 rate);
	int32				SamplingRate() const;

	status_t			SetInterpolation(interpolation_mode mode);
	interpolation_mode	Interpolation() const;

	status_t			EnableReverb(bool enabled);
	bool				IsReverbEnabled() const;
	void				SetReverb(reverb_mode mode);
	reverb_mode			Reverb() const;

	status_t			SetMaxVoices(int32 max);
	int16				MaxVoices(void) const;

	status_t			SetLimiterThreshold(int32 threshold);
	int16				LimiterThreshold(void) const;

	void				Pause(void);
	void				Resume(void);

	void				NoteOff(uchar channel, uchar note, uchar velocity,
							uint32 time);
	void				NoteOn(uchar channel, uchar note, uchar velocity,
							uint32 time);
	void				KeyPressure(uchar channel, uchar note, uchar pressure,
							uint32 time);
	void				ControlChange(uchar channel, uchar controlNumber,
							uchar controlValue, uint32 time);
	void				ProgramChange(uchar channel, uchar programNumber,
							uint32 time);
	void				ChannelPressure(uchar channel, uchar pressure,
							uint32 time);
	void				PitchBend(uchar channel, uchar lsb, uchar msb,
							uint32 time);
	void				SystemExclusive(void* data, size_t length, uint32 time);
	void				SystemCommon(uchar status, uchar data1, uchar data2,
							uint32 time);
	void				SystemRealTime(uchar status, uint32 time);
	void				TempoChange(int32 beatsPerMinute, uint32 time);
	void				AllNotesOff(bool justChannel, uint32 time);

private:
	friend class ::BSynth;
	friend class ::BMidiSynth;

						BSoftSynth();
						~BSoftSynth();

	void				_Init();
	void				_Done();
	static void			PlayBuffer(void* cookie, void* data, size_t size,
							const media_raw_audio_format& format);

	struct Voice {
		bool			on;
		int				channel;
		int				note;
		float			phase;
		float			amp;
		float			release;
	};

	void				_Wait(uint32 time);
	int					_Channel(uchar channel) const;
	void				_Silence(int channel);

	bool				fInitCheck;
	char*				fInstrumentsFile;
	int32				fSampleRate;
	interpolation_mode	fInterpMode;
	int16				fMaxVoices;
	int16				fLimiterThreshold;
	reverb_mode			fReverbMode;
	bool				fReverbEnabled;
	double				fVolume;
	bool				fPaused;

	Voice				fVoice[32];
	int					fProgram[16];
	float				fBend[16];

	BSoundPlayer*		fSoundPlayer;
	float*				fMonitor;
	size_t				fMonitorSize;
	int16				fMonitorChans;
};

}  // namespace BPrivate

#endif
