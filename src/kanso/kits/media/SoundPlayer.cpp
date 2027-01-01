/*
 * Copyright 2002-2009, Haiku.
 * Distributed under the terms of the MIT License.
 *
 * Authors:
 *		Marcus Overhagen
 *		Jérôme Duval
 *
 * Rewritten for Kanso: direct PipeWire shim, no media graph.
 */


#include <SoundPlayer.h>

#include <math.h>
#include <string.h>
#include <stdio.h>
#include <unistd.h>
#include <time.h>

#include <algorithm>
#include <limits>

#include <Autolock.h>
#include <MediaNode.h>
#include <Sound.h>

#include <KansoSessionPaths.h>

#ifdef KANSO_HAVE_PIPEWIRE
#include <dlfcn.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#endif

#include "MediaDebug.h"


enum {
	F_HAS_DATA		= (1 << 1),
	F_IS_STARTED	= (1 << 2),
	F_PW_READY		= (1 << 3),
};


static BSoundPlayer::play_id sCurrentPlayID = 1;


// ---- PipeWire runtime loader ----

#ifdef KANSO_HAVE_PIPEWIRE

struct PwApi {
	void* handle;

	void (*init)(int*, char***);
	pw_thread_loop* (*thread_loop_new)(const char*, const struct spa_dict*);
	void (*thread_loop_destroy)(pw_thread_loop*);
	int (*thread_loop_start)(pw_thread_loop*);
	void (*thread_loop_stop)(pw_thread_loop*);
	void (*thread_loop_lock)(pw_thread_loop*);
	void (*thread_loop_unlock)(pw_thread_loop*);
	void (*thread_loop_signal)(pw_thread_loop*, bool);
	void (*thread_loop_wait)(pw_thread_loop*);
	pw_loop* (*thread_loop_get_loop)(pw_thread_loop*);

	pw_context* (*context_new)(pw_loop*, pw_properties*, size_t);
	void (*context_destroy)(pw_context*);
	pw_core* (*context_connect)(pw_context*, pw_properties*, size_t);
	void (*core_disconnect)(pw_core*);

	pw_stream* (*stream_new_simple)(pw_loop*, const char*,
		pw_properties*, const pw_stream_events*, void*);
	pw_stream* (*stream_new)(pw_core*, const char*, pw_properties*);
	void (*stream_add_listener)(pw_stream*, spa_hook*,
		const pw_stream_events*, void*);
	void (*stream_destroy)(pw_stream*);
	int (*stream_connect)(pw_stream*, enum pw_direction, uint32_t,
		enum pw_stream_flags, const struct spa_pod**, uint32_t);
	int (*stream_set_active)(pw_stream*, bool);
	enum pw_stream_state (*stream_get_state)(pw_stream*, const char**);
	pw_buffer* (*stream_dequeue_buffer)(pw_stream*);
	int (*stream_queue_buffer)(pw_stream*, pw_buffer*);

	pw_properties* (*properties_new)(const char*, ...);
	int (*properties_set)(pw_properties*, const char*, const char*);
};

static PwApi sPw;

static bool
pw_load()
{
	if (sPw.handle != NULL)
		return true;

	void* h = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_GLOBAL);
	if (h == NULL) {
		fprintf(stderr, "BSoundPlayer: %s\n", dlerror());
		return false;
	}

	#define PW_SYM(name, sym) \
		*(void**)&sPw.name = dlsym(h, sym); \
		if (sPw.name == NULL) { \
			fprintf(stderr, "BSoundPlayer: missing %s\n", sym); \
			dlclose(h); return false; \
		}

	PW_SYM(init, "pw_init")
	PW_SYM(thread_loop_new, "pw_thread_loop_new")
	PW_SYM(thread_loop_destroy, "pw_thread_loop_destroy")
	PW_SYM(thread_loop_start, "pw_thread_loop_start")
	PW_SYM(thread_loop_stop, "pw_thread_loop_stop")
	PW_SYM(thread_loop_lock, "pw_thread_loop_lock")
	PW_SYM(thread_loop_unlock, "pw_thread_loop_unlock")
	PW_SYM(thread_loop_signal, "pw_thread_loop_signal")
	PW_SYM(thread_loop_wait, "pw_thread_loop_wait")
	PW_SYM(thread_loop_get_loop, "pw_thread_loop_get_loop")
	PW_SYM(context_new, "pw_context_new")
	PW_SYM(context_destroy, "pw_context_destroy")
	PW_SYM(context_connect, "pw_context_connect")
	PW_SYM(core_disconnect, "pw_core_disconnect")
	PW_SYM(stream_new_simple, "pw_stream_new_simple")
	PW_SYM(stream_new, "pw_stream_new")
	PW_SYM(stream_add_listener, "pw_stream_add_listener")
	PW_SYM(stream_destroy, "pw_stream_destroy")
	PW_SYM(stream_connect, "pw_stream_connect")
	PW_SYM(stream_set_active, "pw_stream_set_active")
	PW_SYM(stream_get_state, "pw_stream_get_state")
	PW_SYM(stream_dequeue_buffer, "pw_stream_dequeue_buffer")
	PW_SYM(stream_queue_buffer, "pw_stream_queue_buffer")
	PW_SYM(properties_new, "pw_properties_new")
	PW_SYM(properties_set, "pw_properties_set")

	#undef PW_SYM

	sPw.handle = h;
	return true;
}

#endif  // KANSO_HAVE_PIPEWIRE


// ---- PipeWire state, hidden from the header ----

struct PwPlayerState {
#ifdef KANSO_HAVE_PIPEWIRE
	pw_thread_loop*	loop;
	pw_context*		context;
	pw_core*		core;
	spa_hook		coreListener;
	pw_stream*		stream;
	spa_hook		streamListener;
#endif
	BSoundPlayer*	player;
};


#ifdef KANSO_HAVE_PIPEWIRE

namespace {

void
on_core_error(void* userdata, uint32_t id, int seq, int res,
	const char* message)
{
	(void)seq;
	(void)res;
	PwPlayerState* state = static_cast<PwPlayerState*>(userdata);
	fprintf(stderr, "BSoundPlayer: core error id=%u res=%d: %s\n",
		id, res, message ? message : "(null)");
	(void)state;
}

const pw_core_events*
pw_player_core_events()
{
	static pw_core_events events;
	static bool ready = false;
	if (!ready) {
		memset(&events, 0, sizeof(events));
		events.version = PW_VERSION_CORE_EVENTS;
		events.error = on_core_error;
		ready = true;
	}
	return &events;
}

void
on_state_changed(void* userdata, enum pw_stream_state old,
	enum pw_stream_state state, const char* error)
{
	PwPlayerState* ps = static_cast<PwPlayerState*>(userdata);
	(void)old;
	if (error != NULL)
		fprintf(stderr, "BSoundPlayer: stream error: %s\n", error);
	if (state == PW_STREAM_STATE_PAUSED
			|| state == PW_STREAM_STATE_ERROR) {
		sPw.thread_loop_signal(ps->loop, false);
	}
}

}  // namespace

#endif  // KANSO_HAVE_PIPEWIRE


void
pw_on_process(void* userdata)
{
#ifdef KANSO_HAVE_PIPEWIRE
	PwPlayerState* state = static_cast<PwPlayerState*>(userdata);
	BSoundPlayer* player = state->player;
	pw_buffer* buf = sPw.stream_dequeue_buffer(state->stream);
	if (buf == NULL)
		return;
	spa_data* data = &buf->buffer->datas[0];
	if (data->data == NULL) {
		sPw.stream_queue_buffer(state->stream, buf);
		return;
	}

	media_raw_audio_format fmt = player->Format();
	uint32_t sampleSize = fmt.format & media_raw_audio_format::B_AUDIO_SIZE_MASK;
	if (sampleSize == 0)
		sampleSize = 2;
	uint32_t channels = fmt.channel_count > 0 ? (uint32_t)fmt.channel_count : 2;
	uint32_t frameSize = sampleSize * channels;
	uint32_t frames = data->maxsize / frameSize;
	if (buf->requested > 0 && buf->requested < frames)
		frames = (uint32_t)buf->requested;
	size_t size = frames * frameSize;

	if (player->HasData())
		player->PlayBuffer(data->data, size, fmt);
	else
		memset(data->data, 0, size);

	float gain = player->fGain;
	if (gain < 0.999f) {
		uint32_t totalSamples = frames * channels;
		if (fmt.format == media_raw_audio_format::B_AUDIO_FLOAT) {
			float* s = static_cast<float*>(data->data);
			for (uint32_t i = 0; i < totalSamples; i++)
				s[i] *= gain;
		} else if (fmt.format == media_raw_audio_format::B_AUDIO_SHORT) {
			int16_t* s = static_cast<int16_t*>(data->data);
			for (uint32_t i = 0; i < totalSamples; i++)
				s[i] = (int16_t)(s[i] * gain);
		} else if (fmt.format == media_raw_audio_format::B_AUDIO_INT) {
			int32_t* s = static_cast<int32_t*>(data->data);
			for (uint32_t i = 0; i < totalSamples; i++)
				s[i] = (int32_t)((int64_t)s[i] * (int64_t)(gain * 65536.0f) >> 16);
		}
	}

	if (data->chunk != NULL) {
		data->chunk->offset = 0;
		data->chunk->stride = (int32_t)frameSize;
		data->chunk->size = frames * frameSize;
	}
	sPw.stream_queue_buffer(state->stream, buf);
#else
	(void)userdata;
#endif
}


// ---- Mixing of the play list ----


template<typename T>
static T
swap_sample(T value, bool swap)
{
	if (swap) {
		uint8* bytes = (uint8*)&value;
		std::reverse(bytes, bytes + sizeof(T));
	}
	return value;
}


template<typename T>
static void
mix_samples(void* _to, const void* _from, size_t size, float volume,
	int32 silence, bool swap)
{
	T* to = (T*)_to;
	const T* from = (const T*)_from;
	for (size_t i = 0; i < size / sizeof(T); i++) {
		double sum = (double)swap_sample(to[i], swap)
			+ ((double)swap_sample(from[i], swap) - silence) * volume;
		if (std::numeric_limits<T>::is_integer) {
			sum = std::min(std::max(sum, (double)std::numeric_limits<T>::min()),
				(double)std::numeric_limits<T>::max());
		}
		to[i] = swap_sample((T)sum, swap);
	}
}


static void
mix_sound(void* to, const void* from, size_t size, float volume,
	const media_raw_audio_format& format)
{
	bool swap = format.byte_order == B_MEDIA_BIG_ENDIAN;
	switch (format.format) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
			mix_samples<float>(to, from, size, volume, 0, swap);
			break;
		case media_raw_audio_format::B_AUDIO_INT:
			mix_samples<int32>(to, from, size, volume, 0, swap);
			break;
		case media_raw_audio_format::B_AUDIO_SHORT:
			mix_samples<int16>(to, from, size, volume, 0, swap);
			break;
		case media_raw_audio_format::B_AUDIO_UCHAR:
			mix_samples<uint8>(to, from, size, volume, 128, false);
			break;
		case media_raw_audio_format::B_AUDIO_CHAR:
			mix_samples<int8>(to, from, size, volume, 0, false);
			break;
	}
}


// ---- BSoundPlayer ----


BSoundPlayer::BSoundPlayer(const char* name, BufferPlayerFunc playerFunction,
	EventNotifierFunc eventNotifierFunction, void* cookie)
{
	CALLED();
	media_raw_audio_format format = media_raw_audio_format::wildcard;
	_Init(&format, name, playerFunction, eventNotifierFunction, cookie);
}


BSoundPlayer::BSoundPlayer(const media_raw_audio_format* _format,
	const char* name, BufferPlayerFunc playerFunction,
	EventNotifierFunc eventNotifierFunction, void* cookie)
{
	CALLED();
	media_raw_audio_format format;
	if (_format != NULL)
		format = *_format;
	else
		format = media_raw_audio_format::wildcard;
	_Init(&format, name, playerFunction, eventNotifierFunction, cookie);
}


BSoundPlayer::BSoundPlayer(const media_node& toNode,
	const media_multi_audio_format* format, const char* name,
	const media_input* input, BufferPlayerFunc playerFunction,
	EventNotifierFunc eventNotifierFunction, void* cookie)
{
	CALLED();
	(void)toNode;
	(void)input;
	media_raw_audio_format raw;
	if (format != NULL)
		raw = *(const media_raw_audio_format*)format;
	else
		raw = media_raw_audio_format::wildcard;
	_Init(&raw, name, playerFunction, eventNotifierFunction, cookie);
}


BSoundPlayer::~BSoundPlayer()
{
	CALLED();

	if ((fFlags & F_IS_STARTED) != 0)
		Stop(true, false);

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState != NULL && sPw.handle != NULL) {
		if (fPwState->loop != NULL)
			sPw.thread_loop_stop(fPwState->loop);
		if (fPwState->stream != NULL)
			sPw.stream_destroy(fPwState->stream);
		if (fPwState->core != NULL)
			sPw.core_disconnect(fPwState->core);
		if (fPwState->context != NULL)
			sPw.context_destroy(fPwState->context);
		if (fPwState->loop != NULL)
			sPw.thread_loop_destroy(fPwState->loop);
		delete fPwState;
	}
#endif

	while (playing_sound* item = fPlayingSounds) {
		fPlayingSounds = item->next;
		if (item->wait_sem >= 0)
			delete_sem(item->wait_sem);
		item->sound->ReleaseRef();
		free(item);
	}
}


status_t
BSoundPlayer::InitCheck()
{
	CALLED();
	return fInitStatus;
}


media_raw_audio_format
BSoundPlayer::Format() const
{
	CALLED();
	return fFormat;
}


status_t
BSoundPlayer::Start()
{
	CALLED();

	if ((fFlags & F_IS_STARTED) != 0)
		return B_OK;
	if (fInitStatus != B_OK)
		return B_NO_INIT;

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState != NULL && fPwState->stream != NULL) {
		sPw.thread_loop_lock(fPwState->loop);
		sPw.stream_set_active(fPwState->stream, true);
		sPw.thread_loop_unlock(fPwState->loop);
	}
#endif

	if (fNotifierFunc != NULL)
		fNotifierFunc(fCookie, B_STARTED, this);

	SetHasData(true);
	fStartTime = system_time();
	atomic_or(&fFlags, F_IS_STARTED);

	return B_OK;
}


void
BSoundPlayer::Stop(bool block, bool flush)
{
	CALLED();
	(void)flush;

	if ((fFlags & F_IS_STARTED) == 0)
		return;

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState != NULL && fPwState->stream != NULL) {
		sPw.thread_loop_lock(fPwState->loop);
		sPw.stream_set_active(fPwState->stream, false);
		sPw.thread_loop_unlock(fPwState->loop);
	}
#endif

	atomic_and(&fFlags, ~F_IS_STARTED);
	SetHasData(false);

	if (block)
		usleep(10000);

	if (fNotifierFunc)
		fNotifierFunc(fCookie, B_STOPPED, this);
}


bigtime_t
BSoundPlayer::Latency()
{
	CALLED();
	return 5333;  // ~256 frames at 48kHz
}


void
BSoundPlayer::SetHasData(bool hasData)
{
	CALLED();
	if (hasData)
		atomic_or(&fFlags, F_HAS_DATA);
	else
		atomic_and(&fFlags, ~F_HAS_DATA);
}


bool
BSoundPlayer::HasData()
{
	CALLED();
	return (atomic_get(&fFlags) & F_HAS_DATA) != 0;
}


BSoundPlayer::BufferPlayerFunc
BSoundPlayer::BufferPlayer() const
{
	CALLED();
	return fPlayBufferFunc;
}


void
BSoundPlayer::SetBufferPlayer(BufferPlayerFunc playerFunction)
{
	CALLED();
	BAutolock _(fLocker);
	fPlayBufferFunc = playerFunction;
}


BSoundPlayer::EventNotifierFunc
BSoundPlayer::EventNotifier() const
{
	CALLED();
	return fNotifierFunc;
}


void
BSoundPlayer::SetNotifier(EventNotifierFunc eventNotifierFunction)
{
	CALLED();
	BAutolock _(fLocker);
	fNotifierFunc = eventNotifierFunction;
}


void*
BSoundPlayer::Cookie() const
{
	CALLED();
	return fCookie;
}


void
BSoundPlayer::SetCookie(void *cookie)
{
	CALLED();
	BAutolock _(fLocker);
	fCookie = cookie;
}


void
BSoundPlayer::SetCallbacks(BufferPlayerFunc playerFunction,
	EventNotifierFunc eventNotifierFunction, void* cookie)
{
	CALLED();
	BAutolock _(fLocker);
	SetBufferPlayer(playerFunction);
	SetNotifier(eventNotifierFunction);
	SetCookie(cookie);
}


bigtime_t
BSoundPlayer::CurrentTime()
{
	if (fInitStatus != B_OK)
		return 0;
	return system_time() - fStartTime;
}


bigtime_t
BSoundPlayer::PerformanceTime()
{
	if (fInitStatus != B_OK)
		return (bigtime_t)B_ERROR;
	return system_time();
}


status_t
BSoundPlayer::Preroll()
{
	CALLED();
	return fInitStatus == B_OK ? B_OK : B_NO_INIT;
}


BSoundPlayer::play_id
BSoundPlayer::StartPlaying(BSound* sound, bigtime_t atTime)
{
	return StartPlaying(sound, atTime, 1.0);
}


BSoundPlayer::play_id
BSoundPlayer::StartPlaying(BSound* sound, bigtime_t atTime, float withVolume)
{
	CALLED();

	playing_sound* item = (playing_sound*)malloc(sizeof(playing_sound));
	if (item == NULL)
		return B_NO_MEMORY;

	item->current_offset = 0;
	item->sound = sound;
	item->id = atomic_add(&sCurrentPlayID, 1);
	item->delta = 0;
	item->rate = 0;
	item->wait_sem = -1;
	item->volume = withVolume;
	item->start_time = atTime;
	item->finished = false;

	if (!fLocker.Lock()) {
		free(item);
		return B_ERROR;
	}

	sound->AcquireRef();
	item->next = fPlayingSounds;
	fPlayingSounds = item;
	fLocker.Unlock();

	SetHasData(true);
	return item->id;
}


status_t
BSoundPlayer::SetSoundVolume(play_id id, float newVolume)
{
	CALLED();
	if (!fLocker.Lock())
		return B_ERROR;

	playing_sound *item = fPlayingSounds;
	while (item) {
		if (item->id == id) {
			item->volume = newVolume;
			fLocker.Unlock();
			return B_OK;
		}
		item = item->next;
	}

	fLocker.Unlock();
	return B_ENTRY_NOT_FOUND;
}


bool
BSoundPlayer::IsPlaying(play_id id)
{
	CALLED();
	if (!fLocker.Lock())
		return false;

	playing_sound *item = fPlayingSounds;
	while (item) {
		if (item->id == id) {
			fLocker.Unlock();
			return true;
		}
		item = item->next;
	}

	fLocker.Unlock();
	return false;
}


status_t
BSoundPlayer::StopPlaying(play_id id)
{
	CALLED();
	if (!fLocker.Lock())
		return B_ERROR;

	playing_sound** link = &fPlayingSounds;
	playing_sound* item = fPlayingSounds;

	while (item != NULL) {
		if (item->id == id) {
			*link = item->next;
			sem_id waitSem = item->wait_sem;
			item->sound->ReleaseRef();
			free(item);
			fLocker.Unlock();

			_NotifySoundDone(id, true);
			if (waitSem >= 0)
				release_sem(waitSem);

			return B_OK;
		}

		link = &item->next;
		item = item->next;
	}

	fLocker.Unlock();
	return B_ENTRY_NOT_FOUND;
}


status_t
BSoundPlayer::WaitForSound(play_id id)
{
	CALLED();
	if (!fLocker.Lock())
		return B_ERROR;

	playing_sound* item = fPlayingSounds;
	while (item != NULL) {
		if (item->id == id) {
			sem_id waitSem = item->wait_sem;
			if (waitSem < 0)
				waitSem = item->wait_sem = create_sem(0, "wait for sound");

			fLocker.Unlock();
			return acquire_sem(waitSem);
		}
		item = item->next;
	}

	fLocker.Unlock();
	return B_ENTRY_NOT_FOUND;
}


float
BSoundPlayer::Volume()
{
	CALLED();
	return fGain;
}


void
BSoundPlayer::SetVolume(float newVolume)
{
	CALLED();
	if (newVolume < 0.0f) newVolume = 0.0f;
	if (newVolume > 1.0f) newVolume = 1.0f;
	fGain = newVolume;
	fVolumeDB = 20.0f * log10f(newVolume > 0.0001f ? newVolume : 0.0001f);
}


float
BSoundPlayer::VolumeDB(bool forcePoll)
{
	CALLED();
	(void)forcePoll;
	return fVolumeDB;
}


void
BSoundPlayer::SetVolumeDB(float volumeDB)
{
	CALLED();
	if (volumeDB < -94.0f) volumeDB = -94.0f;
	if (volumeDB > 0.0f) volumeDB = 0.0f;
	fVolumeDB = volumeDB;
	fGain = powf(10.0f, volumeDB / 20.0f);
}


status_t
BSoundPlayer::GetVolumeInfo(media_node* _node, int32* _parameterID,
	float* _minDB, float* _maxDB)
{
	CALLED();
	if (_node != NULL)
		memset(_node, 0, sizeof(*_node));
	if (_parameterID != NULL)
		*_parameterID = 0;
	if (_minDB != NULL)
		*_minDB = -94.0f;
	if (_maxDB != NULL)
		*_maxDB = 0.0f;
	return B_OK;
}


// #pragma mark - protected


void
BSoundPlayer::SetInitError(status_t error)
{
	CALLED();
	fInitStatus = error;
}


// #pragma mark - private


void
BSoundPlayer::_SoundPlayBufferFunc(void *cookie, void *buffer, size_t size,
	const media_raw_audio_format &format)
{
	BSoundPlayer *player = (BSoundPlayer *)cookie;
	int silence = format.format == media_raw_audio_format::B_AUDIO_UCHAR
		? 0x80 : 0;
	if (!player->fLocker.Lock()) {
		memset(buffer, silence, size);
		return;
	}

	memset(buffer, silence, size);

	if (player->fPlayingSounds == NULL) {
		player->SetHasData(false);
		player->fLocker.Unlock();
		return;
	}

	size_t frameSize = (format.format & media_raw_audio_format::B_AUDIO_SIZE_MASK)
		* format.channel_count;
	void* data = malloc(size);
	if (data == NULL || frameSize == 0) {
		free(data);
		player->fLocker.Unlock();
		return;
	}

	// the performance time is the system time, see PerformanceTime()
	bigtime_t now = system_time();
	for (playing_sound* sound = player->fPlayingSounds; sound != NULL;
			sound = sound->next) {
		size_t start = 0;
		if (sound->start_time > now) {
			double frames = (double)(sound->start_time - now)
				* format.frame_rate / 1000000;
			if (frames >= size / frameSize)
				continue;
			start = (size_t)frames * frameSize;
		}

		size_t used = 0;
		if (!sound->sound->GetDataAt(sound->current_offset, data, size - start,
				&used)) {
			sound->finished = true;
			continue;
		}
		sound->current_offset += used;
		sound->start_time = 0;
		mix_sound((uint8*)buffer + start, data, used, sound->volume, format);
	}
	free(data);

	// The notifier may start and stop sounds, so begin again after each one.
	playing_sound* sound = player->fPlayingSounds;
	while (sound != NULL) {
		if (sound->finished) {
			player->StopPlaying(sound->id);
			sound = player->fPlayingSounds;
		} else
			sound = sound->next;
	}
	player->fLocker.Unlock();
}


status_t BSoundPlayer::_Reserved_SoundPlayer_0(void*, ...) { return B_ERROR; }
status_t BSoundPlayer::_Reserved_SoundPlayer_1(void*, ...) { return B_ERROR; }
status_t BSoundPlayer::_Reserved_SoundPlayer_2(void*, ...) { return B_ERROR; }
status_t BSoundPlayer::_Reserved_SoundPlayer_3(void*, ...) { return B_ERROR; }
status_t BSoundPlayer::_Reserved_SoundPlayer_4(void*, ...) { return B_ERROR; }
status_t BSoundPlayer::_Reserved_SoundPlayer_5(void*, ...) { return B_ERROR; }
status_t BSoundPlayer::_Reserved_SoundPlayer_6(void*, ...) { return B_ERROR; }
status_t BSoundPlayer::_Reserved_SoundPlayer_7(void*, ...) { return B_ERROR; }


void
BSoundPlayer::_Init(const media_raw_audio_format* format,
	const char* name, BufferPlayerFunc playerFunction,
	EventNotifierFunc eventNotifierFunction, void* cookie)
{
	CALLED();

	fPwState = NULL;
	fPlayingSounds = NULL;
	fWaitingSounds = NULL;
	fFlags = 0;
	fInitStatus = B_ERROR;
	fVolumeDB = 0.0f;
	fGain = 1.0f;
	fStartTime = 0;

	if (playerFunction == NULL) {
		fPlayBufferFunc = _SoundPlayBufferFunc;
		fCookie = this;
	} else {
		fPlayBufferFunc = playerFunction;
		fCookie = cookie;
	}
	fNotifierFunc = eventNotifierFunction;

	fFormat.format = media_raw_audio_format::B_AUDIO_SHORT;
	fFormat.channel_count = 2;
	fFormat.frame_rate = 48000.0f;
	fFormat.byte_order = B_MEDIA_LITTLE_ENDIAN;
	fFormat.buffer_size = 1024;

	if (format != NULL) {
		if (format->frame_rate > 0)
			fFormat.frame_rate = format->frame_rate;
		if (format->channel_count > 0)
			fFormat.channel_count = format->channel_count;
		if (format->format != 0)
			fFormat.format = format->format;
		if (format->byte_order != 0)
			fFormat.byte_order = format->byte_order;
		if (format->buffer_size > 0)
			fFormat.buffer_size = format->buffer_size;
	}

#ifdef KANSO_HAVE_PIPEWIRE
	kanso_session::EnsureRuntimeEnv();
	if (!pw_load()) {
		fprintf(stderr, "BSoundPlayer: PipeWire not available\n");
		fInitStatus = B_NOT_SUPPORTED;
		return;
	}
	sPw.init(NULL, NULL);

	PwPlayerState* state = new PwPlayerState();
	memset(state, 0, sizeof(*state));
	state->player = this;

	state->loop = sPw.thread_loop_new("kanso-sound", NULL);
	if (state->loop == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_thread_loop_new failed\n");
		delete state;
		return;
	}

	state->context = sPw.context_new(
		sPw.thread_loop_get_loop(state->loop), NULL, 0);
	if (state->context == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_context_new failed\n");
		sPw.thread_loop_destroy(state->loop);
		delete state;
		return;
	}

	state->core = sPw.context_connect(state->context, NULL, 0);
	if (state->core == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_context_connect failed\n");
		sPw.context_destroy(state->context);
		sPw.thread_loop_destroy(state->loop);
		delete state;
		return;
	}

	pw_core_add_listener(state->core, &state->coreListener,
		pw_player_core_events(), state);

	uint32_t sampleSize = fFormat.format
		& media_raw_audio_format::B_AUDIO_SIZE_MASK;
	if (sampleSize == 0)
		sampleSize = 2;
	uint32_t periodFrames = (uint32_t)(fFormat.buffer_size
		/ (sampleSize * fFormat.channel_count));
	if (periodFrames == 0)
		periodFrames = 256;

	char latencyStr[64];
	snprintf(latencyStr, sizeof(latencyStr), "%u/%u",
		periodFrames, (uint32_t)fFormat.frame_rate);

	char targetBuf[128];
	targetBuf[0] = '\0';
	const char* targetNode = getenv("KANSO_AUDIO_SINK");
	if (targetNode == NULL || targetNode[0] == '\0') {
		std::string sinkPath = kanso_session::RuntimeFile(
			"kanso-default.sink");
		FILE* sf = fopen(sinkPath.c_str(), "r");
		if (sf != NULL) {
			if (fgets(targetBuf, sizeof(targetBuf), sf) != NULL)
				targetBuf[strcspn(targetBuf, "\r\n")] = '\0';
			fclose(sf);
		}
		if (targetBuf[0] != '\0')
			targetNode = targetBuf;
	}

	pw_properties* props = sPw.properties_new(
		PW_KEY_MEDIA_TYPE, "Audio",
		PW_KEY_MEDIA_CATEGORY, "Playback",
		PW_KEY_MEDIA_ROLE, "Music",
		PW_KEY_APP_NAME, "Kanso",
		PW_KEY_NODE_NAME, name ? name : "BSoundPlayer",
		PW_KEY_NODE_LATENCY, latencyStr,
		"adapter.auto-port-config",
			"{ mode = dsp monitor = false control = false position = preserve }",
		NULL);

	if (targetNode != NULL && targetNode[0] != '\0')
		sPw.properties_set(props, PW_KEY_TARGET_OBJECT, targetNode);

	state->stream = sPw.stream_new(state->core,
		name ? name : "BSoundPlayer", props);

	if (state->stream == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_stream_new failed\n");
		sPw.core_disconnect(state->core);
		sPw.context_destroy(state->context);
		sPw.thread_loop_destroy(state->loop);
		delete state;
		return;
	}

	pw_stream_events* streamEvents = new pw_stream_events;
	memset(streamEvents, 0, sizeof(*streamEvents));
	streamEvents->version = PW_VERSION_STREAM_EVENTS;
	streamEvents->process = pw_on_process;
	streamEvents->state_changed = on_state_changed;

	sPw.stream_add_listener(state->stream, &state->streamListener,
		streamEvents, state);

	// Map BeAPI audio format to SPA
	enum spa_audio_format spaFmt = SPA_AUDIO_FORMAT_S16_LE;
	switch (fFormat.format) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
			spaFmt = (fFormat.byte_order == B_MEDIA_BIG_ENDIAN)
				? SPA_AUDIO_FORMAT_F32_BE : SPA_AUDIO_FORMAT_F32_LE;
			break;
		case media_raw_audio_format::B_AUDIO_INT:
			spaFmt = (fFormat.byte_order == B_MEDIA_BIG_ENDIAN)
				? SPA_AUDIO_FORMAT_S32_BE : SPA_AUDIO_FORMAT_S32_LE;
			break;
		case media_raw_audio_format::B_AUDIO_SHORT:
			spaFmt = (fFormat.byte_order == B_MEDIA_BIG_ENDIAN)
				? SPA_AUDIO_FORMAT_S16_BE : SPA_AUDIO_FORMAT_S16_LE;
			break;
		case media_raw_audio_format::B_AUDIO_UCHAR:
			spaFmt = SPA_AUDIO_FORMAT_U8;
			break;
		case media_raw_audio_format::B_AUDIO_CHAR:
			spaFmt = SPA_AUDIO_FORMAT_S8;
			break;
	}

	// Build the SPA format pod
	uint8_t pod[1024];
	spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
	spa_audio_info_raw info;
	memset(&info, 0, sizeof(info));
	info.format = spaFmt;
	info.channels = (uint32_t)fFormat.channel_count;
	info.rate = (uint32_t)fFormat.frame_rate;
	if (info.channels >= 1)
		info.position[0] = SPA_AUDIO_CHANNEL_FL;
	if (info.channels >= 2)
		info.position[1] = SPA_AUDIO_CHANNEL_FR;
	const spa_pod* params[1];
	params[0] = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat,
		&info);

	int flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS
		| PW_STREAM_FLAG_RT_PROCESS;

	if (sPw.stream_connect(state->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
			(pw_stream_flags)flags, params, 1) < 0) {
		fprintf(stderr, "BSoundPlayer: pw_stream_connect failed\n");
		sPw.stream_destroy(state->stream);
		sPw.core_disconnect(state->core);
		sPw.context_destroy(state->context);
		sPw.thread_loop_destroy(state->loop);
		delete streamEvents;
		delete state;
		return;
	}

	sPw.thread_loop_start(state->loop);

	sPw.thread_loop_lock(state->loop);
	for (int tries = 0; tries < 50; tries++) {
		enum pw_stream_state st = sPw.stream_get_state(state->stream, NULL);
		if (st == PW_STREAM_STATE_PAUSED || st == PW_STREAM_STATE_STREAMING)
			break;
		if (st == PW_STREAM_STATE_ERROR) {
			fprintf(stderr, "BSoundPlayer: stream failed during setup\n");
			sPw.thread_loop_unlock(state->loop);
			sPw.thread_loop_stop(state->loop);
			sPw.stream_destroy(state->stream);
			sPw.core_disconnect(state->core);
			sPw.context_destroy(state->context);
			sPw.thread_loop_destroy(state->loop);
			delete streamEvents;
			delete state;
			return;
		}
		sPw.thread_loop_wait(state->loop);
	}
	sPw.thread_loop_unlock(state->loop);

	fPwState = state;
	fInitStatus = B_OK;
	fFlags |= F_PW_READY;
#else
	fprintf(stderr, "BSoundPlayer: built without PipeWire support\n");
	fInitStatus = B_NOT_SUPPORTED;
#endif
}


void
BSoundPlayer::_NotifySoundDone(play_id id, bool gotToPlay)
{
	CALLED();
	Notify(B_SOUND_DONE, id, gotToPlay);
}


void
BSoundPlayer::Notify(sound_player_notification what, ...)
{
	CALLED();
	if (fLocker.Lock()) {
		if (fNotifierFunc)
			(*fNotifierFunc)(fCookie, what);
		fLocker.Unlock();
	}
}


void
BSoundPlayer::PlayBuffer(void* buffer, size_t size,
	const media_raw_audio_format& format)
{
	if (fLocker.Lock()) {
		if (fPlayBufferFunc)
			(*fPlayBufferFunc)(fCookie, buffer, size, format);
		fLocker.Unlock();
	}
}


// #pragma mark - sound_error


sound_error::sound_error(const char* string)
{
	m_str_const = string;
}


const char*
sound_error::what() const throw()
{
	return m_str_const;
}
