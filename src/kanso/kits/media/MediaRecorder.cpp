/*
 * Copyright 2015, Hamish Morrison <hamishm53@gmail.com>
 * Copyright 2014-2016, Dario Casalinuovo
 * Copyright 1999, Be Incorporated
 * All Rights Reserved.
 * This file may be used under the terms of the Be Sample Code License.
 *
 * Rewritten for Kanso: direct PipeWire capture shim, no media graph.
 */


#include <MediaRecorder.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <OS.h>

#include "MediaDebug.h"

#ifdef KANSO_HAVE_PIPEWIRE
#include <dlfcn.h>
#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>
#include <KansoSessionPaths.h>
#endif


// ---- PipeWire runtime loader (shared with SoundPlayer) ----

#ifdef KANSO_HAVE_PIPEWIRE

struct PwApi {
	void* handle = NULL;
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

static PwApi sRPw;

static bool
pw_rec_load()
{
	if (sRPw.handle != NULL)
		return true;

	void* h = dlopen("libpipewire-0.3.so.0", RTLD_NOW | RTLD_GLOBAL);
	if (h == NULL) {
		fprintf(stderr, "BMediaRecorder: %s\n", dlerror());
		return false;
	}

	#define PW_SYM(name, sym) \
		*(void**)&sRPw.name = dlsym(h, sym); \
		if (sRPw.name == NULL) { \
			fprintf(stderr, "BMediaRecorder: missing %s\n", sym); \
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

	sRPw.handle = h;
	return true;
}

#endif  // KANSO_HAVE_PIPEWIRE


// ---- PipeWire capture state ----

struct PwRecorderState {
#ifdef KANSO_HAVE_PIPEWIRE
	pw_thread_loop*	loop;
	pw_context*		context;
	pw_core*		core;
	spa_hook		coreListener;
	pw_stream*		stream;
	spa_hook		streamListener;
#endif
	BMediaRecorder*	recorder;
};


#ifdef KANSO_HAVE_PIPEWIRE

static void
on_rec_core_error(void* userdata, uint32_t id, int seq, int res,
	const char* message)
{
	(void)seq; (void)res;
	fprintf(stderr, "BMediaRecorder: core error id=%u res=%d: %s\n",
		id, res, message ? message : "(null)");
	(void)userdata;
}

static const pw_core_events*
pw_rec_core_events()
{
	static pw_core_events events;
	static bool ready = false;
	if (!ready) {
		memset(&events, 0, sizeof(events));
		events.version = PW_VERSION_CORE_EVENTS;
		events.error = on_rec_core_error;
		ready = true;
	}
	return &events;
}

static void
on_rec_state_changed(void* userdata, enum pw_stream_state old,
	enum pw_stream_state state, const char* error)
{
	PwRecorderState* ps = static_cast<PwRecorderState*>(userdata);
	(void)old;
	if (error != NULL)
		fprintf(stderr, "BMediaRecorder: stream error: %s\n", error);
	if (state == PW_STREAM_STATE_PAUSED
			|| state == PW_STREAM_STATE_ERROR) {
		sRPw.thread_loop_signal(ps->loop, false);
	}
}

void
on_rec_process(void* userdata)
{
	PwRecorderState* state = static_cast<PwRecorderState*>(userdata);
	BMediaRecorder* recorder = state->recorder;
	pw_buffer* buf = sRPw.stream_dequeue_buffer(state->stream);
	if (buf == NULL)
		return;
	spa_data* data = &buf->buffer->datas[0];
	if (data->data == NULL || data->chunk == NULL
			|| data->chunk->size == 0) {
		sRPw.stream_queue_buffer(state->stream, buf);
		return;
	}

	media_header header;
	memset(&header, 0, sizeof(header));
	header.start_time = system_time();
	header.type = B_MEDIA_RAW_AUDIO;

	recorder->BufferReceived(
		static_cast<uint8_t*>(data->data) + data->chunk->offset,
		data->chunk->size, header);

	sRPw.stream_queue_buffer(state->stream, buf);
}

#endif  // KANSO_HAVE_PIPEWIRE


// ---- BMediaRecorder ----


BMediaRecorder::BMediaRecorder(const char* name, media_type type)
	:
	fInitErr(B_OK),
	fConnected(false),
	fRunning(false),
	fRecordHook(NULL),
	fNotifyHook(NULL),
	fPwState(NULL),
	fBufferCookie(NULL)
{
	CALLED();
	(void)type;

	memset(&fAcceptedFormat, 0, sizeof(fAcceptedFormat));
	memset(&fNegotiatedFormat, 0, sizeof(fNegotiatedFormat));
	memset(&fMediaSource, 0, sizeof(fMediaSource));
	memset(fPadding, 0, sizeof(fPadding));

	fAcceptedFormat.type = B_MEDIA_RAW_AUDIO;
	fAcceptedFormat.u.raw_audio = media_raw_audio_format::wildcard;

	fNegotiatedFormat = fAcceptedFormat;

#ifdef KANSO_HAVE_PIPEWIRE
	kanso_session::EnsureRuntimeEnv();
	if (!pw_rec_load()) {
		fInitErr = B_NOT_SUPPORTED;
		return;
	}
	sRPw.init(NULL, NULL);

	PwRecorderState* state = new PwRecorderState();
	memset(state, 0, sizeof(*state));
	state->recorder = this;

	state->loop = sRPw.thread_loop_new("kanso-capture", NULL);
	if (state->loop == NULL) {
		fprintf(stderr, "BMediaRecorder: pw_thread_loop_new failed\n");
		delete state;
		fInitErr = B_ERROR;
		return;
	}

	state->context = sRPw.context_new(
		sRPw.thread_loop_get_loop(state->loop), NULL, 0);
	if (state->context == NULL) {
		fprintf(stderr, "BMediaRecorder: pw_context_new failed\n");
		sRPw.thread_loop_destroy(state->loop);
		delete state;
		fInitErr = B_ERROR;
		return;
	}

	state->core = sRPw.context_connect(state->context, NULL, 0);
	if (state->core == NULL) {
		fprintf(stderr, "BMediaRecorder: pw_context_connect failed\n");
		sRPw.context_destroy(state->context);
		sRPw.thread_loop_destroy(state->loop);
		delete state;
		fInitErr = B_ERROR;
		return;
	}

	pw_core_add_listener(state->core, &state->coreListener,
		pw_rec_core_events(), state);

	fPwState = state;
#else
	fInitErr = B_NOT_SUPPORTED;
#endif
}


BMediaRecorder::~BMediaRecorder()
{
	CALLED();

	if (fRunning)
		Stop();
	if (fConnected)
		Disconnect();

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState != NULL && sRPw.handle != NULL) {
		if (fPwState->loop != NULL)
			sRPw.thread_loop_stop(fPwState->loop);
		if (fPwState->stream != NULL)
			sRPw.stream_destroy(fPwState->stream);
		if (fPwState->core != NULL)
			sRPw.core_disconnect(fPwState->core);
		if (fPwState->context != NULL)
			sRPw.context_destroy(fPwState->context);
		if (fPwState->loop != NULL)
			sRPw.thread_loop_destroy(fPwState->loop);
		delete fPwState;
	}
#endif
}


status_t
BMediaRecorder::InitCheck() const
{
	CALLED();
	return fInitErr;
}


void
BMediaRecorder::SetAcceptedFormat(const media_format& format)
{
	CALLED();
	fAcceptedFormat = format;
}


const media_format&
BMediaRecorder::AcceptedFormat() const
{
	CALLED();
	return fAcceptedFormat;
}


status_t
BMediaRecorder::SetHooks(ProcessFunc recordFunc, NotifyFunc notifyFunc,
	void* cookie)
{
	CALLED();
	fRecordHook = recordFunc;
	fNotifyHook = notifyFunc;
	fBufferCookie = cookie;
	return B_OK;
}


void
BMediaRecorder::BufferReceived(void* buffer, size_t size,
	const media_header& header)
{
	CALLED();
	if (fRecordHook) {
		(*fRecordHook)(fBufferCookie, header.start_time,
			buffer, size, fNegotiatedFormat);
	}
}


status_t
BMediaRecorder::Connect(const media_format& format)
{
	CALLED();

	if (fInitErr != B_OK)
		return fInitErr;
	if (fConnected)
		return B_MEDIA_ALREADY_CONNECTED;

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState == NULL)
		return B_ERROR;

	media_raw_audio_format raw;
	if (format.type == B_MEDIA_RAW_AUDIO
			&& format.u.raw_audio.frame_rate > 0) {
		raw = format.u.raw_audio;
	} else {
		raw.format = media_raw_audio_format::B_AUDIO_SHORT;
		raw.channel_count = 2;
		raw.frame_rate = 48000.0f;
		raw.byte_order = B_MEDIA_LITTLE_ENDIAN;
		raw.buffer_size = 4096;
	}

	if (raw.format == 0)
		raw.format = media_raw_audio_format::B_AUDIO_SHORT;
	if (raw.channel_count == 0)
		raw.channel_count = 2;
	if (raw.frame_rate <= 0)
		raw.frame_rate = 48000.0f;
	if (raw.byte_order == 0)
		raw.byte_order = B_MEDIA_LITTLE_ENDIAN;
	if (raw.buffer_size == 0)
		raw.buffer_size = 4096;

	fNegotiatedFormat.type = B_MEDIA_RAW_AUDIO;
	static_cast<media_raw_audio_format&>(fNegotiatedFormat.u.raw_audio) = raw;

	uint32_t sampleSize = raw.format
		& media_raw_audio_format::B_AUDIO_SIZE_MASK;
	if (sampleSize == 0)
		sampleSize = 2;
	uint32_t periodFrames = (uint32_t)(raw.buffer_size
		/ (sampleSize * raw.channel_count));
	if (periodFrames == 0)
		periodFrames = 256;

	char latencyStr[64];
	snprintf(latencyStr, sizeof(latencyStr), "%u/%u",
		periodFrames, (uint32_t)raw.frame_rate);

	char targetBuf[128];
	targetBuf[0] = '\0';
	const char* targetNode = getenv("KANSO_AUDIO_SOURCE");
	if (targetNode == NULL || targetNode[0] == '\0') {
		std::string srcPath = kanso_session::RuntimeFile(
			"kanso-default.source");
		FILE* sf = fopen(srcPath.c_str(), "r");
		if (sf != NULL) {
			if (fgets(targetBuf, sizeof(targetBuf), sf) != NULL)
				targetBuf[strcspn(targetBuf, "\r\n")] = '\0';
			fclose(sf);
		}
		if (targetBuf[0] != '\0')
			targetNode = targetBuf;
	}

	pw_properties* props = sRPw.properties_new(
		PW_KEY_MEDIA_TYPE, "Audio",
		PW_KEY_MEDIA_CATEGORY, "Capture",
		PW_KEY_MEDIA_ROLE, "Music",
		PW_KEY_APP_NAME, "Kanso",
		PW_KEY_NODE_NAME, "SoundRecorder",
		PW_KEY_NODE_LATENCY, latencyStr,
		"adapter.auto-port-config",
			"{ mode = dsp monitor = false control = false position = preserve }",
		NULL);

	if (targetNode != NULL && targetNode[0] != '\0')
		sRPw.properties_set(props, PW_KEY_TARGET_OBJECT, targetNode);

	fPwState->stream = sRPw.stream_new(fPwState->core,
		"SoundRecorder", props);

	if (fPwState->stream == NULL) {
		fprintf(stderr, "BMediaRecorder: pw_stream_new failed\n");
		return B_ERROR;
	}

	// PipeWire keeps the pointer as long as the stream exists.
	static const pw_stream_events streamEvents = [] {
		pw_stream_events events;
		memset(&events, 0, sizeof(events));
		events.version = PW_VERSION_STREAM_EVENTS;
		events.process = on_rec_process;
		events.state_changed = on_rec_state_changed;
		return events;
	}();

	sRPw.stream_add_listener(fPwState->stream, &fPwState->streamListener,
		&streamEvents, fPwState);

	enum spa_audio_format spaFmt = SPA_AUDIO_FORMAT_S16_LE;
	switch (raw.format) {
		case media_raw_audio_format::B_AUDIO_FLOAT:
			spaFmt = (raw.byte_order == B_MEDIA_BIG_ENDIAN)
				? SPA_AUDIO_FORMAT_F32_BE : SPA_AUDIO_FORMAT_F32_LE;
			break;
		case media_raw_audio_format::B_AUDIO_INT:
			spaFmt = (raw.byte_order == B_MEDIA_BIG_ENDIAN)
				? SPA_AUDIO_FORMAT_S32_BE : SPA_AUDIO_FORMAT_S32_LE;
			break;
		case media_raw_audio_format::B_AUDIO_SHORT:
			spaFmt = (raw.byte_order == B_MEDIA_BIG_ENDIAN)
				? SPA_AUDIO_FORMAT_S16_BE : SPA_AUDIO_FORMAT_S16_LE;
			break;
		case media_raw_audio_format::B_AUDIO_UCHAR:
			spaFmt = SPA_AUDIO_FORMAT_U8;
			break;
		case media_raw_audio_format::B_AUDIO_CHAR:
			spaFmt = SPA_AUDIO_FORMAT_S8;
			break;
	}

	uint8_t pod[1024];
	spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
	spa_audio_info_raw info;
	memset(&info, 0, sizeof(info));
	info.format = spaFmt;
	info.channels = (uint32_t)raw.channel_count;
	info.rate = (uint32_t)raw.frame_rate;
	if (info.channels >= 1)
		info.position[0] = SPA_AUDIO_CHANNEL_FL;
	if (info.channels >= 2)
		info.position[1] = SPA_AUDIO_CHANNEL_FR;
	const spa_pod* params[1];
	params[0] = spa_format_audio_raw_build(&builder, SPA_PARAM_EnumFormat,
		&info);

	int flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS
		| PW_STREAM_FLAG_RT_PROCESS;

	if (sRPw.stream_connect(fPwState->stream, PW_DIRECTION_INPUT, PW_ID_ANY,
			(pw_stream_flags)flags, params, 1) < 0) {
		fprintf(stderr, "BMediaRecorder: pw_stream_connect failed\n");
		sRPw.stream_destroy(fPwState->stream);
		fPwState->stream = NULL;
		return B_ERROR;
	}

	sRPw.thread_loop_start(fPwState->loop);

	sRPw.thread_loop_lock(fPwState->loop);
	for (int tries = 0; tries < 50; tries++) {
		enum pw_stream_state st = sRPw.stream_get_state(
			fPwState->stream, NULL);
		if (st == PW_STREAM_STATE_PAUSED || st == PW_STREAM_STATE_STREAMING)
			break;
		if (st == PW_STREAM_STATE_ERROR) {
			fprintf(stderr, "BMediaRecorder: stream failed during setup\n");
			sRPw.thread_loop_unlock(fPwState->loop);
			sRPw.thread_loop_stop(fPwState->loop);
			sRPw.stream_destroy(fPwState->stream);
			fPwState->stream = NULL;
			return B_ERROR;
		}
		sRPw.thread_loop_wait(fPwState->loop);
	}
	sRPw.thread_loop_unlock(fPwState->loop);

	fConnected = true;
	return B_OK;
#else
	return B_NOT_SUPPORTED;
#endif
}


status_t
BMediaRecorder::Connect(const dormant_node_info& dormantInfo,
	const media_format& format)
{
	CALLED();
	(void)dormantInfo;
	return Connect(format);
}


status_t
BMediaRecorder::Connect(const media_node& node,
	const media_output* output, const media_format* format)
{
	CALLED();
	(void)node;
	(void)output;
	if (format != NULL)
		return Connect(*format);

	media_format defaultFmt;
	memset(&defaultFmt, 0, sizeof(defaultFmt));
	defaultFmt.type = B_MEDIA_RAW_AUDIO;
	defaultFmt.u.raw_audio = media_raw_audio_format::wildcard;
	return Connect(defaultFmt);
}


status_t
BMediaRecorder::Disconnect()
{
	CALLED();

	if (!fConnected)
		return B_MEDIA_NOT_CONNECTED;

	if (fRunning)
		Stop();

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState != NULL && fPwState->stream != NULL) {
		sRPw.thread_loop_stop(fPwState->loop);
		sRPw.stream_destroy(fPwState->stream);
		fPwState->stream = NULL;
	}
#endif

	fConnected = false;
	return B_OK;
}


status_t
BMediaRecorder::Start(bool force)
{
	CALLED();

	if (fInitErr != B_OK)
		return fInitErr;
	if (!fConnected)
		return B_MEDIA_NOT_CONNECTED;
	if (fRunning && !force)
		return EALREADY;

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState != NULL && fPwState->stream != NULL) {
		sRPw.thread_loop_lock(fPwState->loop);
		sRPw.stream_set_active(fPwState->stream, true);
		sRPw.thread_loop_unlock(fPwState->loop);
	}
#endif

	fRunning = true;

	if (fNotifyHook)
		fNotifyHook(fBufferCookie, B_WILL_START);

	return B_OK;
}


status_t
BMediaRecorder::Stop(bool force)
{
	CALLED();

	if (!fRunning && !force)
		return EALREADY;

#ifdef KANSO_HAVE_PIPEWIRE
	if (fPwState != NULL && fPwState->stream != NULL) {
		sRPw.thread_loop_lock(fPwState->loop);
		sRPw.stream_set_active(fPwState->stream, false);
		sRPw.thread_loop_unlock(fPwState->loop);
	}
#endif

	fRunning = false;

	if (fNotifyHook)
		fNotifyHook(fBufferCookie, B_WILL_STOP);

	return B_OK;
}


bool
BMediaRecorder::IsRunning() const
{
	CALLED();
	return fRunning;
}


bool
BMediaRecorder::IsConnected() const
{
	CALLED();
	return fConnected;
}


const media_source&
BMediaRecorder::MediaSource() const
{
	CALLED();
	return fMediaSource;
}


const media_input
BMediaRecorder::MediaInput() const
{
	CALLED();
	media_input input;
	memset(&input, 0, sizeof(input));
	return input;
}


const media_format&
BMediaRecorder::Format() const
{
	CALLED();
	return fNegotiatedFormat;
}


status_t
BMediaRecorder::SetUpConnection(media_source outputSource)
{
	(void)outputSource;
	return B_NOT_SUPPORTED;
}


void BMediaRecorder::_ReservedMediaRecorder0() { }
void BMediaRecorder::_ReservedMediaRecorder1() { }
void BMediaRecorder::_ReservedMediaRecorder2() { }
void BMediaRecorder::_ReservedMediaRecorder3() { }
void BMediaRecorder::_ReservedMediaRecorder4() { }
void BMediaRecorder::_ReservedMediaRecorder5() { }
void BMediaRecorder::_ReservedMediaRecorder6() { }
void BMediaRecorder::_ReservedMediaRecorder7() { }
