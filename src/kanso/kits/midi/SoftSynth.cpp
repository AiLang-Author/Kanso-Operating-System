/*
 * Tone generator for BMidiSynth. Each note is a short waveform chosen
 * from the channel's program. BSoundPlayer mixes them. There is no
 * soundfont on this image.
 */

#include "SoftSynth.h"

#include "MidiGlue.h"

#include <Locker.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

using namespace BPrivate;

static BLocker gSynthLock("SoftSynth");

static const float kPi = 3.14159265f;
static const int kVoiceCount = 32;


BSoftSynth::BSoftSynth()
	:
	fInitCheck(false),
	fInstrumentsFile(NULL),
	fSampleRate(44100),
	fInterpMode(B_LINEAR_INTERPOLATION),
	fMaxVoices(32),
	fLimiterThreshold(7),
	fReverbMode(B_REVERB_NONE),
	fReverbEnabled(false),
	fVolume(0.8),
	fPaused(false),
	fSoundPlayer(NULL),
	fMonitor(NULL),
	fMonitorSize(0),
	fMonitorChans(-1)
{
	memset(fVoice, 0, sizeof(fVoice));
	memset(fProgram, 0, sizeof(fProgram));
	for (int i = 0; i < 16; i++)
		fBend[i] = 0.0f;
}


BSoftSynth::~BSoftSynth()
{
	delete[] fMonitor;
	Unload();
}


bool
BSoftSynth::InitCheck()
{
	if (!fInitCheck)
		_Init();
	return fInitCheck;
}


void
BSoftSynth::Unload()
{
	_Done();
	free(fInstrumentsFile);
	fInstrumentsFile = NULL;
}


bool
BSoftSynth::IsLoaded() const
{
	return fInstrumentsFile != NULL;
}


status_t
BSoftSynth::SetDefaultInstrumentsFile()
{
	free(fInstrumentsFile);
	fInstrumentsFile = strdup("kanso-tone");
	return fInstrumentsFile != NULL ? B_OK : B_NO_MEMORY;
}


status_t
BSoftSynth::SetInstrumentsFile(const char* path)
{
	if (path == NULL)
		return B_BAD_VALUE;
	free(fInstrumentsFile);
	fInstrumentsFile = strdup(path);
	return fInstrumentsFile != NULL ? B_OK : B_NO_MEMORY;
}


status_t
BSoftSynth::LoadAllInstruments()
{
	InitCheck();
	return B_OK;
}


status_t
BSoftSynth::LoadInstrument(int16 instrument)
{
	(void)instrument;
	return B_OK;
}


status_t
BSoftSynth::UnloadInstrument(int16 instrument)
{
	(void)instrument;
	return B_OK;
}


status_t
BSoftSynth::RemapInstrument(int16 from, int16 to)
{
	(void)from;
	(void)to;
	return B_OK;
}


void
BSoftSynth::FlushInstrumentCache(bool startStopCache)
{
	(void)startStopCache;
}


void
BSoftSynth::SetVolume(double volume)
{
	if (volume < 0.0)
		volume = 0.0;
	if (volume > 1.0)
		volume = 1.0;
	fVolume = volume;
}


double
BSoftSynth::Volume() const
{
	return fVolume;
}


status_t
BSoftSynth::SetSamplingRate(int32 rate)
{
	if (rate == 22050 || rate == 44100 || rate == 48000) {
		fSampleRate = rate;
		return B_OK;
	}
	return B_BAD_VALUE;
}


int32
BSoftSynth::SamplingRate() const
{
	return fSampleRate;
}


status_t
BSoftSynth::SetInterpolation(interpolation_mode mode)
{
	fInterpMode = mode;
	return B_OK;
}


interpolation_mode
BSoftSynth::Interpolation() const
{
	return fInterpMode;
}


status_t
BSoftSynth::EnableReverb(bool enabled)
{
	fReverbEnabled = enabled;
	return B_OK;
}


bool
BSoftSynth::IsReverbEnabled() const
{
	return fReverbEnabled;
}


void
BSoftSynth::SetReverb(reverb_mode mode)
{
	if (mode < B_REVERB_NONE || mode > B_REVERB_DUNGEON)
		return;
	fReverbMode = mode;
}


reverb_mode
BSoftSynth::Reverb() const
{
	return fReverbMode;
}


status_t
BSoftSynth::SetMaxVoices(int32 max)
{
	if (max > 0 && max <= kVoiceCount) {
		fMaxVoices = (int16)max;
		return B_OK;
	}
	return B_BAD_VALUE;
}


int16
BSoftSynth::MaxVoices() const
{
	return fMaxVoices;
}


status_t
BSoftSynth::SetLimiterThreshold(int32 threshold)
{
	if (threshold > 0 && threshold <= 32) {
		fLimiterThreshold = (int16)threshold;
		return B_OK;
	}
	return B_BAD_VALUE;
}


int16
BSoftSynth::LimiterThreshold() const
{
	return fLimiterThreshold;
}


void
BSoftSynth::Pause()
{
	fPaused = true;
}


void
BSoftSynth::Resume()
{
	fPaused = false;
}


void
BSoftSynth::_Wait(uint32 time)
{
	bigtime_t when = MAKE_BIGTIME(time);
	if (when > system_time())
		snooze_until(when, B_SYSTEM_TIMEBASE);
}


int
BSoftSynth::_Channel(uchar channel) const
{
	int index = (int)channel - 1;
	if (index < 0)
		index = 0;
	if (index > 15)
		index = 15;
	return index;
}


void
BSoftSynth::_Silence(int channel)
{
	for (int i = 0; i < kVoiceCount; i++) {
		if (fVoice[i].on && (channel < 0 || fVoice[i].channel == channel))
			fVoice[i].release = 0.002f;
	}
}


void
BSoftSynth::NoteOff(uchar channel, uchar note, uchar velocity, uint32 time)
{
	(void)velocity;
	if (!InitCheck())
		return;
	_Wait(time);
	gSynthLock.Lock();
	int which = _Channel(channel);
	for (int i = 0; i < kVoiceCount; i++) {
		if (fVoice[i].on && fVoice[i].channel == which
			&& fVoice[i].note == (int)note)
			fVoice[i].release = 0.004f;
	}
	gSynthLock.Unlock();
}


void
BSoftSynth::NoteOn(uchar channel, uchar note, uchar velocity, uint32 time)
{
	if (!InitCheck())
		return;
	if (velocity == 0) {
		NoteOff(channel, note, 0, time);
		return;
	}
	_Wait(time);
	gSynthLock.Lock();
	int which = _Channel(channel);
	int slot = -1;
	for (int i = 0; i < fMaxVoices && i < kVoiceCount; i++) {
		if (!fVoice[i].on) {
			slot = i;
			break;
		}
	}
	if (slot < 0)
		slot = 0;
	fVoice[slot].on = true;
	fVoice[slot].channel = which;
	fVoice[slot].note = (int)note;
	fVoice[slot].phase = 0.0f;
	fVoice[slot].amp = (float)velocity / 127.0f;
	fVoice[slot].release = 0.0f;
	gSynthLock.Unlock();
}


void
BSoftSynth::KeyPressure(uchar channel, uchar note, uchar pressure, uint32 time)
{
	(void)channel;
	(void)note;
	(void)pressure;
	(void)time;
}


void
BSoftSynth::ControlChange(uchar channel, uchar controlNumber,
	uchar controlValue, uint32 time)
{
	(void)controlValue;
	if (controlNumber == B_ALL_NOTES_OFF || controlNumber == 120)
		AllNotesOff(true, time);
	else
		(void)channel;
}


void
BSoftSynth::ProgramChange(uchar channel, uchar programNumber, uint32 time)
{
	(void)time;
	gSynthLock.Lock();
	fProgram[_Channel(channel)] = (int)programNumber;
	gSynthLock.Unlock();
}


void
BSoftSynth::ChannelPressure(uchar channel, uchar pressure, uint32 time)
{
	(void)channel;
	(void)pressure;
	(void)time;
}


void
BSoftSynth::PitchBend(uchar channel, uchar lsb, uchar msb, uint32 time)
{
	(void)time;
	int value = ((int)msb << 7) | (int)lsb;
	float semis = ((float)value - 8192.0f) / 8192.0f * 2.0f;
	gSynthLock.Lock();
	fBend[_Channel(channel)] = semis;
	gSynthLock.Unlock();
}


void
BSoftSynth::SystemExclusive(void* data, size_t length, uint32 time)
{
	(void)data;
	(void)length;
	(void)time;
}


void
BSoftSynth::SystemCommon(uchar status, uchar data1, uchar data2, uint32 time)
{
	(void)status;
	(void)data1;
	(void)data2;
	(void)time;
}


void
BSoftSynth::SystemRealTime(uchar status, uint32 time)
{
	(void)status;
	(void)time;
}


void
BSoftSynth::TempoChange(int32 beatsPerMinute, uint32 time)
{
	(void)beatsPerMinute;
	(void)time;
}


void
BSoftSynth::AllNotesOff(bool justChannel, uint32 time)
{
	(void)justChannel;
	if (!InitCheck())
		return;
	_Wait(time);
	gSynthLock.Lock();
	_Silence(-1);
	gSynthLock.Unlock();
}


void
BSoftSynth::_Init()
{
	_Done();
	media_raw_audio_format format = media_raw_audio_format::wildcard;
	format.channel_count = 2;
	format.frame_rate = (float)fSampleRate;
	format.format = media_raw_audio_format::B_AUDIO_FLOAT;
	fSoundPlayer = new BSoundPlayer(&format, "Soft Synth", &PlayBuffer, NULL,
		this);
	if (fSoundPlayer->InitCheck() != B_OK) {
		delete fSoundPlayer;
		fSoundPlayer = NULL;
		return;
	}
	fSoundPlayer->SetHasData(true);
	fSoundPlayer->Start();
	fInitCheck = true;
}


void
BSoftSynth::_Done()
{
	fInitCheck = false;
	if (fSoundPlayer != NULL) {
		fSoundPlayer->SetHasData(false);
		fSoundPlayer->Stop();
		delete fSoundPlayer;
		fSoundPlayer = NULL;
	}
}


static float
tone(int program, float phase)
{
	float p = phase - floorf(phase);
	switch (program & 3) {
		case 1:
			return p < 0.5f ? 0.6f : -0.6f;
		case 2:
			return (p < 0.5f ? (4.0f * p - 1.0f) : (3.0f - 4.0f * p)) * 0.6f;
		case 3:
			return (2.0f * p - 1.0f) * 0.4f;
		default:
			return sinf(p * 2.0f * kPi) * 0.5f;
	}
}


void
BSoftSynth::PlayBuffer(void* cookie, void* data, size_t size,
	const media_raw_audio_format& format)
{
	BSoftSynth* synth = (BSoftSynth*)cookie;
	int channels = (int)format.channel_count;
	if (channels < 1)
		channels = 2;
	float rate = format.frame_rate > 0 ? format.frame_rate
		: (float)synth->fSampleRate;
	int frames = (int)(size / sizeof(float) / (size_t)channels);
	float* out = (float*)data;
	memset(out, 0, size);
	if (synth->fPaused || frames <= 0)
		return;

	gSynthLock.Lock();
	for (int frame = 0; frame < frames; frame++) {
		float sample = 0.0f;
		for (int i = 0; i < kVoiceCount; i++) {
			Voice* voice = &synth->fVoice[i];
			if (!voice->on)
				continue;
			float bend = synth->fBend[voice->channel];
			float freq = 440.0f * powf(2.0f,
				((float)voice->note - 69.0f + bend) / 12.0f);
			voice->phase += freq / rate;
			if (voice->phase >= 1.0f)
				voice->phase -= floorf(voice->phase);
			float amp = voice->amp;
			if (voice->release > 0.0f) {
				amp *= voice->release > 0.0f ? (1.0f - voice->release) : 1.0f;
				voice->amp *= 0.9995f;
				if (voice->amp < 0.002f)
					voice->on = false;
			}
			sample += tone(synth->fProgram[voice->channel], voice->phase)
				* amp;
		}
		sample *= (float)synth->fVolume * 0.25f;
		if (sample > 1.0f)
			sample = 1.0f;
		if (sample < -1.0f)
			sample = -1.0f;
		for (int c = 0; c < channels; c++)
			out[frame * channels + c] = sample;
	}
	if (synth->fMonitorSize < size) {
		delete[] synth->fMonitor;
		synth->fMonitor = new float[size / sizeof(float)];
		synth->fMonitorSize = size;
	}
	memcpy(synth->fMonitor, out, size);
	synth->fMonitorChans = (int16)channels;
	gSynthLock.Unlock();
}
