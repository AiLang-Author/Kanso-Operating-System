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

#include <Autolock.h>
#include <MediaNode.h>
#include <Sound.h>

#include <KansoSessionPaths.h>

#ifdef KANSO_HAVE_PIPEWIRE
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


// ---- PipeWire state, hidden from the header ----

struct PwPlayerState {
#ifdef KANSO_HAVE_PIPEWIRE
	pw_thread_loop*	loop;
	pw_context*		context;
	pw_core*		core;
	pw_stream*		stream;
	spa_hook		coreListener;
	int				lost;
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
	(void)message;
	PwPlayerState* state = static_cast<PwPlayerState*>(userdata);
	if (id == PW_ID_CORE)
		__atomic_store_n(&state->lost, 1, __ATOMIC_RELEASE);
}

const pw_core_events*
core_events()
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

}  // namespace

#endif  // KANSO_HAVE_PIPEWIRE


void
pw_on_process(void* userdata)
{
#ifdef KANSO_HAVE_PIPEWIRE
	PwPlayerState* state = static_cast<PwPlayerState*>(userdata);
	BSoundPlayer* player = state->player;
	pw_buffer* buf = pw_stream_dequeue_buffer(state->stream);
	if (buf == NULL)
		return;
	spa_data* data = &buf->buffer->datas[0];
	if (data->data == NULL) {
		pw_stream_queue_buffer(state->stream, buf);
		return;
	}

	uint32_t stride = 4;  // int16 stereo
	uint32_t frames = data->maxsize / stride;
	if (buf->requested > 0 && buf->requested < frames)
		frames = (uint32_t)buf->requested;
	size_t size = frames * stride;

	if (player->HasData())
		player->PlayBuffer(data->data, size, player->Format());
	else
		memset(data->data, 0, size);

	float gain = player->fGain;
	if (gain < 0.999f) {
		int16_t* samples = static_cast<int16_t*>(data->data);
		for (uint32_t i = 0; i < frames * 2; i++)
			samples[i] = (int16_t)(samples[i] * gain);
	}

	if (data->chunk != NULL) {
		data->chunk->offset = 0;
		data->chunk->stride = (int32_t)stride;
		data->chunk->size = frames * stride;
	}
	pw_stream_queue_buffer(state->stream, buf);
#else
	(void)userdata;
#endif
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
	if (fPwState != NULL) {
		if (fPwState->loop != NULL)
			pw_thread_loop_stop(fPwState->loop);
		if (fPwState->stream != NULL)
			pw_stream_destroy(fPwState->stream);
		if (fPwState->core != NULL)
			pw_core_disconnect(fPwState->core);
		if (fPwState->context != NULL)
			pw_context_destroy(fPwState->context);
		if (fPwState->loop != NULL)
			pw_thread_loop_destroy(fPwState->loop);
		delete fPwState;
	}
#endif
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
		pw_thread_loop_lock(fPwState->loop);
		pw_stream_set_active(fPwState->stream, true);
		pw_thread_loop_unlock(fPwState->loop);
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
		pw_thread_loop_lock(fPwState->loop);
		pw_stream_set_active(fPwState->stream, false);
		pw_thread_loop_unlock(fPwState->loop);
	}
#endif

	atomic_and(&fFlags, ~F_IS_STARTED);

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
	(void)atTime;

	playing_sound* item = (playing_sound*)malloc(sizeof(playing_sound));
	if (item == NULL)
		return B_NO_MEMORY;

	item->current_offset = 0;
	item->sound = sound;
	item->id = atomic_add(&sCurrentPlayID, 1);
	item->delta = 0;
	item->rate = 0;
	item->volume = withVolume;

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
		return B_ERROR;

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
	if (!player->fLocker.Lock()) {
		memset(buffer, 0, size);
		return;
	}

	playing_sound *sound = player->fPlayingSounds;
	if (sound == NULL) {
		player->SetHasData(false);
		player->fLocker.Unlock();
		memset(buffer, 0, size);
		return;
	}

	size_t used = 0;
	if (!sound->sound->GetDataAt(sound->current_offset, buffer, size, &used)) {
		player->StopPlaying(sound->id);
		player->fLocker.Unlock();
		memset(buffer, 0, size);
		return;
	}

	sound->current_offset += used;
	player->fLocker.Unlock();

	if (used < size)
		memset((uint8 *)buffer + used, 0, size - used);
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
	fFormat.buffer_size = 1024;  // 256 frames * 4 bytes

	if (format != NULL) {
		if (format->frame_rate > 0)
			fFormat.frame_rate = format->frame_rate;
		if (format->channel_count > 0)
			fFormat.channel_count = format->channel_count;
	}

#ifdef KANSO_HAVE_PIPEWIRE
	kanso_session::EnsureRuntimeEnv();
	pw_init(NULL, NULL);

	PwPlayerState* state = new PwPlayerState();
	memset(state, 0, sizeof(*state));
	state->player = this;

	state->loop = pw_thread_loop_new("kanso-sound", NULL);
	if (state->loop == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_thread_loop_new failed\n");
		delete state;
		return;
	}

	state->context = pw_context_new(pw_thread_loop_get_loop(state->loop),
		NULL, 0);
	if (state->context == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_context_new failed\n");
		pw_thread_loop_destroy(state->loop);
		delete state;
		return;
	}

	state->core = pw_context_connect(state->context, NULL, 0);
	if (state->core == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_context_connect failed "
			"(is PipeWire running?)\n");
		pw_context_destroy(state->context);
		pw_thread_loop_destroy(state->loop);
		delete state;
		return;
	}

	pw_core_add_listener(state->core, &state->coreListener, core_events(),
		state);

	// Stream events
	pw_stream_events* streamEvents = new pw_stream_events;
	memset(streamEvents, 0, sizeof(*streamEvents));
	streamEvents->version = PW_VERSION_STREAM_EVENTS;
	streamEvents->process = pw_on_process;

	pw_properties* props = pw_properties_new(
		PW_KEY_MEDIA_TYPE, "Audio",
		PW_KEY_MEDIA_CATEGORY, "Playback",
		PW_KEY_MEDIA_ROLE, "Music",
		PW_KEY_APP_NAME, "Kanso",
		PW_KEY_NODE_NAME, name ? name : "BSoundPlayer",
		PW_KEY_NODE_LATENCY, "256/48000",
		NULL);

	state->stream = pw_stream_new_simple(
		pw_thread_loop_get_loop(state->loop),
		name ? name : "BSoundPlayer",
		props, streamEvents, state);

	if (state->stream == NULL) {
		fprintf(stderr, "BSoundPlayer: pw_stream_new_simple failed\n");
		pw_core_disconnect(state->core);
		pw_context_destroy(state->context);
		pw_thread_loop_destroy(state->loop);
		delete streamEvents;
		delete state;
		return;
	}

	// Build the SPA format pod
	uint8_t pod[1024];
	spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
	spa_audio_info_raw info;
	memset(&info, 0, sizeof(info));
	info.format = SPA_AUDIO_FORMAT_S16_LE;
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
		| PW_STREAM_FLAG_RT_PROCESS | PW_STREAM_FLAG_INACTIVE;

	if (pw_stream_connect(state->stream, PW_DIRECTION_OUTPUT, PW_ID_ANY,
			(pw_stream_flags)flags, params, 1) < 0) {
		fprintf(stderr, "BSoundPlayer: pw_stream_connect failed\n");
		pw_stream_destroy(state->stream);
		pw_core_disconnect(state->core);
		pw_context_destroy(state->context);
		pw_thread_loop_destroy(state->loop);
		delete streamEvents;
		delete state;
		return;
	}

	pw_thread_loop_start(state->loop);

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
