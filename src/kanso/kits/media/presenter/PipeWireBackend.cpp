#include <KansoSessionPaths.h>
#include "PipeWireBackend.h"

#include <stdio.h>
#include <string.h>

#ifdef KANSO_HAVE_PIPEWIRE

#include <pipewire/pipewire.h>
#include <spa/param/audio/format-utils.h>

namespace kanso {
namespace media {

struct PwBackend {
	pw_thread_loop*	loop;
	pw_context*		context;
	pw_core*		core;
	pw_stream*		playback;
	pw_stream*		capture;
	PwFill			fill;
	PwClock			clock;
	void*			cookie;
	uint32_t		position;
	spa_hook		coreListener;
	int				lost;
};

namespace {

int64_t gOutputLatencyUs = 0;

// time.delay is in ticks of time.rate (seconds = ticks * num / denom).
// time.buffered and the period are frames at the stream's 48 kHz.
int64_t
measured_latency(const pw_time& time, uint32_t periodFrames)
{
	int64_t latency = 0;
	if (time.rate.denom != 0 && time.delay > 0) {
		latency = time.delay * (int64_t)time.rate.num * 1000000
			/ (int64_t)time.rate.denom;
	}
	int64_t frames = (int64_t)periodFrames + (int64_t)time.buffered;
	latency += frames * 1000000 / 48000;
	return latency;
}

void
on_core_error(void* userdata, uint32_t id, int seq, int res,
	const char* message)
{
	(void)seq;
	(void)res;
	(void)message;
	PwBackend* backend = static_cast<PwBackend*>(userdata);
	if (id == PW_ID_CORE)
		__atomic_store_n(&backend->lost, 1, __ATOMIC_RELEASE);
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

void
on_playback(void* userdata)
{
	PwBackend* backend = static_cast<PwBackend*>(userdata);
	pw_buffer* buffer = pw_stream_dequeue_buffer(backend->playback);
	if (buffer == NULL)
		return;
	spa_data* data = &buffer->buffer->datas[0];
	if (data->data == NULL) {
		pw_stream_queue_buffer(backend->playback, buffer);
		return;
	}
	uint32_t stride = 4;
	uint32_t frames = data->maxsize / stride;
	if (buffer->requested > 0 && buffer->requested < frames)
		frames = (uint32_t)buffer->requested;
	int16_t* samples = static_cast<int16_t*>(data->data);
	if (backend->fill != NULL)
		backend->fill(samples, frames, backend->cookie);
	else
		memset(samples, 0, frames * stride);
	if (data->chunk != NULL) {
		data->chunk->offset = 0;
		data->chunk->stride = (int32_t)stride;
		data->chunk->size = frames * stride;
	}
	pw_stream_queue_buffer(backend->playback, buffer);

	pw_time time;
	memset(&time, 0, sizeof(time));
	if (pw_stream_get_time(backend->playback, &time) == 0) {
		uint32_t rate = time.rate.denom != 0 ? time.rate.denom : 48000;
		int64_t position = (int64_t)time.ticks - time.delay;
		if (position < 0)
			position = 0;
		backend->position = (uint32_t)position;
		__atomic_store_n(&gOutputLatencyUs, measured_latency(time, frames),
			__ATOMIC_RELAXED);
		if (backend->clock != NULL)
			backend->clock(backend->position, rate, backend->cookie);
	}
}

void
on_capture(void* userdata)
{
	PwBackend* backend = static_cast<PwBackend*>(userdata);
	pw_buffer* buffer = pw_stream_dequeue_buffer(backend->capture);
	if (buffer != NULL)
		pw_stream_queue_buffer(backend->capture, buffer);
}

const spa_pod*
raw_format(spa_pod_builder* builder)
{
	spa_audio_info_raw info;
	memset(&info, 0, sizeof(info));
	info.format = SPA_AUDIO_FORMAT_S16_LE;
	info.channels = 2;
	info.rate = 48000;
	info.position[0] = SPA_AUDIO_CHANNEL_FL;
	info.position[1] = SPA_AUDIO_CHANNEL_FR;
	return spa_format_audio_raw_build(builder, SPA_PARAM_EnumFormat, &info);
}

pw_stream*
connect_stream(pw_loop* loop, const char* name, pw_direction direction,
	void (*process)(void*), PwBackend* backend)
{
	// The events object must outlive the stream. One copy per stream,
	// kept until the process exits.
	pw_stream_events* stored = new pw_stream_events;
	memset(stored, 0, sizeof(*stored));
	stored->version = PW_VERSION_STREAM_EVENTS;
	stored->process = process;
	pw_properties* props = pw_properties_new(
		PW_KEY_MEDIA_TYPE, "Audio",
		PW_KEY_MEDIA_CATEGORY,
		direction == PW_DIRECTION_OUTPUT ? "Playback" : "Capture",
		PW_KEY_MEDIA_ROLE, "Music",
		PW_KEY_APP_NAME, "Kanso",
		PW_KEY_NODE_NAME, name,
		"adapter.auto-port-config",
		"{ mode = dsp monitor = false control = false position = preserve }",
		PW_KEY_NODE_LATENCY, "256/48000",
		NULL);
	pw_stream* stream = pw_stream_new_simple(loop, name, props, stored,
		backend);
	if (stream == NULL)
		return NULL;
	uint8_t pod[1024];
	spa_pod_builder builder = SPA_POD_BUILDER_INIT(pod, sizeof(pod));
	const spa_pod* params[1];
	params[0] = raw_format(&builder);
	int flags = PW_STREAM_FLAG_AUTOCONNECT | PW_STREAM_FLAG_MAP_BUFFERS
		| PW_STREAM_FLAG_RT_PROCESS | PW_STREAM_FLAG_INACTIVE;
	if (pw_stream_connect(stream, direction, PW_ID_ANY,
			(pw_stream_flags)flags, params, 1) < 0) {
		pw_stream_destroy(stream);
		return NULL;
	}
	return stream;
}

}  // namespace


status_t
pw_backend_open(PwBackend** out, PwFill fill, PwClock clock, void* cookie)
{
	if (out == NULL)
		return B_BAD_VALUE;
	*out = NULL;
	kanso_session::EnsureRuntimeEnv();
	pw_init(NULL, NULL);
	PwBackend* backend = new PwBackend();
	memset(backend, 0, sizeof(*backend));
	backend->fill = fill;
	backend->clock = clock;
	backend->cookie = cookie;
	backend->loop = pw_thread_loop_new("kanso-audio", NULL);
	if (backend->loop == NULL) {
		delete backend;
		return B_NO_MEMORY;
	}
	backend->context = pw_context_new(pw_thread_loop_get_loop(backend->loop),
		NULL, 0);
	if (backend->context == NULL) {
		pw_thread_loop_destroy(backend->loop);
		delete backend;
		return B_ERROR;
	}
	backend->core = pw_context_connect(backend->context, NULL, 0);
	if (backend->core == NULL) {
		pw_context_destroy(backend->context);
		pw_thread_loop_destroy(backend->loop);
		delete backend;
		return B_ERROR;
	}
	pw_core_add_listener(backend->core, &backend->coreListener, core_events(),
		backend);
	backend->playback = connect_stream(pw_thread_loop_get_loop(backend->loop),
		"kanso-playback", PW_DIRECTION_OUTPUT, on_playback, backend);
	if (backend->playback == NULL) {
		pw_core_disconnect(backend->core);
		pw_context_destroy(backend->context);
		pw_thread_loop_destroy(backend->loop);
		delete backend;
		return B_ERROR;
	}
	backend->capture = connect_stream(pw_thread_loop_get_loop(backend->loop),
		"kanso-capture", PW_DIRECTION_INPUT, on_capture, backend);
	if (backend->capture == NULL) {
		fprintf(stderr, "media_presenter: capture stream is not available"
			" (B_NOT_SUPPORTED). Playback continues.\n");
	}
	pw_thread_loop_start(backend->loop);
	*out = backend;
	return B_OK;
}


void
pw_backend_close(PwBackend* backend)
{
	if (backend == NULL)
		return;
	pw_thread_loop_stop(backend->loop);
	if (backend->playback != NULL)
		pw_stream_destroy(backend->playback);
	if (backend->capture != NULL)
		pw_stream_destroy(backend->capture);
	if (backend->core != NULL)
		pw_core_disconnect(backend->core);
	if (backend->context != NULL)
		pw_context_destroy(backend->context);
	if (backend->loop != NULL)
		pw_thread_loop_destroy(backend->loop);
	delete backend;
}


bool
pw_backend_lost(PwBackend* backend)
{
	return backend == NULL
		|| __atomic_load_n(&backend->lost, __ATOMIC_ACQUIRE) != 0;
}


void
pw_backend_set_active(PwBackend* backend, bool active)
{
	if (backend == NULL || backend->playback == NULL)
		return;
	pw_thread_loop_lock(backend->loop);
	pw_stream_set_active(backend->playback, active);
	if (backend->capture != NULL)
		pw_stream_set_active(backend->capture, active);
	pw_thread_loop_unlock(backend->loop);
}


int64_t
pw_output_latency()
{
	return __atomic_load_n(&gOutputLatencyUs, __ATOMIC_RELAXED);
}

}  // namespace media
}  // namespace kanso

#else

namespace kanso {
namespace media {

struct PwBackend {
	int unused;
};

status_t
pw_backend_open(PwBackend** out, PwFill fill, PwClock clock, void* cookie)
{
	(void)fill;
	(void)clock;
	(void)cookie;
	if (out != NULL)
		*out = NULL;
	return B_NOT_SUPPORTED;
}

void
pw_backend_close(PwBackend* backend)
{
	(void)backend;
}

bool
pw_backend_lost(PwBackend* backend)
{
	(void)backend;
	return true;
}

void
pw_backend_set_active(PwBackend* backend, bool active)
{
	(void)backend;
	(void)active;
}

int64_t
pw_output_latency()
{
	return 0;
}

}  // namespace media
}  // namespace kanso

#endif
