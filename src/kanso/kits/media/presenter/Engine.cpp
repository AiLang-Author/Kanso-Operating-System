#include <KansoSessionPaths.h>
#include "Engine.h"

#include "AlsaPeriod.h"
#include "CaptureList.h"
#include "ConnectionRing.h"
#include "MixPeriod.h"
#include "MixerNode.h"
#include "PipeWireBackend.h"
#include "ServiceFd.h"

#include <OS.h>

#include <alsa/asoundlib.h>

#include <atomic>
#include <errno.h>
#include <math.h>
#include <poll.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>


namespace kanso {
namespace media {

namespace {

constexpr int kMaxRings = 16;
constexpr uint32_t kFrames = 256;
constexpr uint32_t kChannels = 2;

struct RingSlot {
	ConnectionRing	ring;
	int				conn;
	bool			used;
	int32_t			sourceId;
};

pthread_mutex_t gRingLock = PTHREAD_MUTEX_INITIALIZER;
RingSlot gRings[kMaxRings];
ConnectionRing gBeepRing;
bool gBeepReady = false;
std::atomic<int> gBeepCancel{0};
std::atomic<int> gBeepPlaying{0};
DeviceTimeSource* gClock = NULL;
PwBackend* gPw = NULL;
int gRun = 0;

// A playback connection stays open for the life of the stream. The peer
// closing it, or the pidfd becoming readable, means that stream is gone.
void
reap_closed_rings()
{
	for (int i = 0; i < kMaxRings; i++) {
		if (!gRings[i].used)
			continue;
		pollfd fds[2];
		int n = 0;
		int connIndex = -1;
		int pidIndex = -1;
		if (gRings[i].conn >= 0) {
			connIndex = n;
			fds[n].fd = gRings[i].conn;
			fds[n].events = POLLIN;
			fds[n].revents = 0;
			n++;
		}
		if (gRings[i].ring.pidfd >= 0) {
			pidIndex = n;
			fds[n].fd = gRings[i].ring.pidfd;
			fds[n].events = POLLIN;
			fds[n].revents = 0;
			n++;
		}
		if (n == 0)
			continue;
		int ready = poll(fds, n, 0);
		if (ready <= 0)
			continue;
		bool drop = false;
		if (connIndex >= 0
			&& (fds[connIndex].revents & (POLLHUP | POLLERR | POLLNVAL)) != 0)
			drop = true;
		if (pidIndex >= 0 && (fds[pidIndex].revents & POLLIN) != 0)
			drop = true;
		if (!drop)
			continue;
		if (gRings[i].conn >= 0)
			close(gRings[i].conn);
		gRings[i].conn = -1;
		gRings[i].sourceId = -1;
		ring_close(&gRings[i].ring);
		gRings[i].used = false;
	}
}

// Playback hello. The memfd is measured before anyone maps it.
bool
playback_hello_ok(const RingHello& hello, int memfd)
{
	if (hello.magic != kRingMagic || hello.rate != 48000
		|| hello.channels != kChannels || hello.stride != kRingStride
		|| hello.slots == 0 || hello.slots > 64)
		return false;
	struct stat st;
	if (fstat(memfd, &st) != 0 || st.st_size <= 0)
		return false;
	size_t need = kRingHeaderBytes + static_cast<size_t>(hello.slots)
		* (sizeof(uint32_t) + hello.stride);
	uint64_t size = static_cast<uint64_t>(st.st_size);
	return size >= need && size <= 256 * 1024;
}

void
mix_fill(int16_t* frames, uint32_t frameCount, void* cookie)
{
	(void)cookie;
	ConnectionRing* rings[kMaxRings + 1];
	uint32_t gains[kMaxRings + 1];
	uint32_t count = 0;
	pthread_mutex_lock(&gRingLock);
	reap_closed_rings();
	for (int i = 0; i < kMaxRings && count < kMaxRings; i++) {
		if (!gRings[i].used)
			continue;
		rings[count] = &gRings[i].ring;
		gains[count] = mixer_gain_for_source(gRings[i].sourceId);
		count++;
	}
	if (gBeepReady) {
		rings[count] = &gBeepRing;
		gains[count] = mixer_master_q16();
		count++;
	}
	pthread_mutex_unlock(&gRingLock);
	status_t error = mix_period(rings, gains, count, frames, frameCount,
		kChannels);
	if (error != B_OK)
		memset(frames, 0, frameCount * kChannels * sizeof(int16_t));
}

void
on_clock(uint32_t position, uint32_t rate, void* cookie)
{
	DeviceTimeSource* clock = static_cast<DeviceTimeSource*>(cookie);
	if (clock == NULL || rate == 0)
		return;
	bigtime_t performance = (bigtime_t)position * 1000000 / rate;
	clock->Publish(performance, system_time());
}

void
reload_volume()
{
	FILE* file = fopen(kanso_session::AudioFile("volume").c_str(), "r");
	if (file == NULL)
		return;
	int percent = -1;
	unsigned q16 = 0;
	int gotQ16 = 0;
	if (fscanf(file, "%d", &percent) == 1) {
		if (fscanf(file, " q16 %u", &q16) == 1)
			gotQ16 = 1;
	} else
		percent = -1;
	fclose(file);
	static int lastPercent = -2;
	static int lastWasQ16 = 0;
	static unsigned lastQ16 = 0;
	if (gotQ16) {
		if (lastWasQ16 && lastQ16 == q16)
			return;
		lastWasQ16 = 1;
		lastQ16 = q16;
		lastPercent = percent;
		gMixGainQ16.store(q16);
		return;
	}
	if (percent < 0 || percent > 100)
		return;
	if (!lastWasQ16 && percent == lastPercent)
		return;
	lastWasQ16 = 0;
	lastPercent = percent;
	gMixGainQ16.store((uint32_t)percent * 65536u / 100u);
}

void*
alsa_thread(void* arg)
{
	const char* device = static_cast<const char*>(arg);
	sched_param param;
	memset(&param, 0, sizeof(param));
	param.sched_priority = 20;
	if (pthread_setschedparam(pthread_self(), SCHED_FIFO, &param) != 0) {
		// The session has no RLIMIT_RTPRIO. Stay on the normal scheduler.
	}
	AlsaPeriod period;
	memset(&period, 0, sizeof(period));
	status_t opened = alsa_open(&period, device, 48000, kChannels, kFrames);
	if (opened != B_OK) {
		fprintf(stderr, "media_presenter: ALSA %s: %s\n", device,
			strerror(opened));
		return NULL;
	}
	int ticks = 0;
	while (gRun) {
		if (++ticks >= 50) {
			ticks = 0;
			reload_volume();
		}
		int16_t frames[kFrames * kChannels];
		mix_fill(frames, kFrames, NULL);
		if (alsa_write(&period, frames, kFrames) != B_OK)
			continue;
		uint32_t consumed = 0;
		if (alsa_position(&period, &consumed) != B_OK)
			continue;
		on_clock(consumed, period.rate != 0 ? period.rate : 48000, gClock);
	}
	alsa_close(&period);
	return NULL;
}

void
try_capture(const char* device)
{
	snd_pcm_t* capture = NULL;
	int err = snd_pcm_open(&capture, device, SND_PCM_STREAM_CAPTURE, 0);
	if (err < 0) {
		fprintf(stderr, "media_presenter: capture %s is not available"
			" (B_NOT_SUPPORTED). Playback continues.\n", device);
		return;
	}
	snd_pcm_close(capture);
	fprintf(stderr, "media_presenter: capture %s opened and was released."
		" No audio-input node is registered.\n", device);
}

int16_t
sine_sample(int frame, int hz)
{
	double turns = (double)frame * (double)hz / 48000.0;
	return (int16_t)(sin(turns * 6.283185307179586) * 8000.0);
}

void
publish_beep(const int16_t* stereo, uint32_t frames)
{
	int16_t slot[kFrames * kChannels];
	memset(slot, 0, sizeof(slot));
	uint32_t n = frames < kFrames ? frames : kFrames;
	memcpy(slot, stereo, n * kChannels * sizeof(int16_t));
	for (int attempt = 0; attempt < 8; attempt++) {
		if (ring_publish(&gBeepRing, slot, sizeof(slot)) == B_OK)
			return;
		if (gBeepCancel.load())
			return;
		snooze(5000);
	}
}

void
play_tone(int hz, int totalFrames)
{
	int done = 0;
	while (done < totalFrames && !gBeepCancel.load()) {
		int16_t slot[kFrames * kChannels];
		int n = totalFrames - done;
		if (n > (int)kFrames)
			n = (int)kFrames;
		for (int i = 0; i < n; i++) {
			int16_t sample = sine_sample(done + i, hz);
			slot[i * 2] = sample;
			slot[i * 2 + 1] = sample;
		}
		publish_beep(slot, (uint32_t)n);
		done += n;
	}
}

bool
play_wav(const char* path)
{
	FILE* file = fopen(path, "rb");
	if (file == NULL)
		return false;
	unsigned char header[44];
	if (fread(header, 1, 12, file) != 12 || memcmp(header, "RIFF", 4) != 0) {
		fclose(file);
		return false;
	}
	uint16_t format = 0;
	uint16_t channels = 0;
	uint32_t rate = 0;
	uint16_t bits = 0;
	bool have = false;
	while (!have) {
		unsigned char chunk[8];
		if (fread(chunk, 1, 8, file) != 8)
			break;
		uint32_t size = (uint32_t)chunk[4] | ((uint32_t)chunk[5] << 8)
			| ((uint32_t)chunk[6] << 16) | ((uint32_t)chunk[7] << 24);
		if (memcmp(chunk, "fmt ", 4) == 0 && size >= 16) {
			unsigned char fmt[16];
			if (fread(fmt, 1, 16, file) != 16)
				break;
			format = (uint16_t)(fmt[0] | (fmt[1] << 8));
			channels = (uint16_t)(fmt[2] | (fmt[3] << 8));
			rate = (uint32_t)fmt[4] | ((uint32_t)fmt[5] << 8)
				| ((uint32_t)fmt[6] << 16) | ((uint32_t)fmt[7] << 24);
			bits = (uint16_t)(fmt[14] | (fmt[15] << 8));
			if (size > 16)
				fseek(file, (long)(size - 16), SEEK_CUR);
			have = true;
		} else if (memcmp(chunk, "data", 4) == 0) {
			break;
		} else {
			fseek(file, (long)size, SEEK_CUR);
		}
	}
	if (format != 1 || bits != 16 || channels < 1 || rate == 0) {
		fclose(file);
		return false;
	}
	while (true) {
		unsigned char chunk[8];
		if (fread(chunk, 1, 8, file) != 8) {
			fclose(file);
			return false;
		}
		uint32_t size = (uint32_t)chunk[4] | ((uint32_t)chunk[5] << 8)
			| ((uint32_t)chunk[6] << 16) | ((uint32_t)chunk[7] << 24);
		if (memcmp(chunk, "data", 4) == 0) {
			(void)size;
			break;
		}
		fseek(file, (long)size, SEEK_CUR);
	}
	int frame = 0;
	while (!gBeepCancel.load()) {
		int16_t raw[kFrames * 2];
		size_t got = fread(raw, sizeof(int16_t), kFrames * channels, file);
		if (got == 0)
			break;
		uint32_t inFrames = (uint32_t)(got / channels);
		int16_t slot[kFrames * kChannels];
		for (uint32_t i = 0; i < inFrames; i++) {
			uint32_t src = (uint32_t)((uint64_t)i * rate / 48000);
			if (src >= inFrames)
				src = inFrames - 1;
			int16_t left = raw[src * channels];
			int16_t right = channels > 1 ? raw[src * channels + 1] : left;
			slot[i * 2] = left;
			slot[i * 2 + 1] = right;
		}
		publish_beep(slot, inFrames);
		frame += (int)inFrames;
		(void)frame;
	}
	fclose(file);
	return true;
}

void
play_path(const char* path)
{
	gBeepCancel.store(0);
	if (strcmp(path, "stop") == 0) {
		gBeepCancel.store(1);
		return;
	}
	gBeepPlaying.store(1);
	if (strncmp(path, "tone:", 5) == 0) {
		play_tone(atoi(path + 5) > 0 ? atoi(path + 5) : 440, 48000 / 5);
	} else if (!play_wav(path)) {
		play_tone(440, 48000 / 5);
	}
	gBeepPlaying.store(0);
}

void*
beep_thread(void*)
{
	int listenFd = service_listen_system("media_beep");
	if (listenFd < 0) {
		fprintf(stderr, "media_presenter: media_beep listen failed\n");
		return NULL;
	}
	while (true) {
		int conn = accept(listenFd, NULL, NULL);
		if (conn < 0)
			continue;
		int pidfd = -1;
		if (service_peer_session(conn, &pidfd) != 0) {
			fprintf(stderr, "media_presenter: media_beep peer refused\n");
			close(conn);
			continue;
		}
		if (pidfd >= 0)
			close(pidfd);
		char path[256];
		memset(path, 0, sizeof(path));
		ssize_t n = read(conn, path, sizeof(path) - 1);
		close(conn);
		if (n > 0)
			play_path(path);
	}
	return NULL;
}

void*
ring_thread(void*)
{
	int listenFd = service_listen_system("media_rings");
	if (listenFd < 0) {
		fprintf(stderr, "media_presenter: media_rings listen failed\n");
		return NULL;
	}
	while (true) {
		int conn = accept(listenFd, NULL, NULL);
		if (conn < 0)
			continue;
		int pidfd = -1;
		if (service_peer_session(conn, &pidfd) != 0) {
			fprintf(stderr, "media_presenter: media_rings peer refused\n");
			close(conn);
			continue;
		}
		RingHello hello;
		memset(&hello, 0, sizeof(hello));
		int fds[2] = { -1, -1 };
		int got = service_recv_fds(conn, &hello, sizeof(hello), fds, 2);
		if (got < 2 || !playback_hello_ok(hello, fds[0])) {
			fprintf(stderr, "media_presenter: media_rings hello refused\n");
			if (fds[0] >= 0)
				close(fds[0]);
			if (fds[1] >= 0)
				close(fds[1]);
			if (pidfd >= 0)
				close(pidfd);
			close(conn);
			continue;
		}
		pthread_mutex_lock(&gRingLock);
		reap_closed_rings();
		RingSlot* slot = NULL;
		for (int i = 0; i < kMaxRings; i++) {
			if (!gRings[i].used) {
				slot = &gRings[i];
				break;
			}
		}
		bool stored = false;
		if (slot != NULL && ring_import(fds[0], fds[1], &slot->ring) == B_OK) {
			slot->ring.pidfd = pidfd;
			slot->conn = conn;
			slot->sourceId = hello.source;
			slot->used = true;
			stored = true;
			pidfd = -1;
			conn = -1;
		}
		pthread_mutex_unlock(&gRingLock);
		close(fds[0]);
		close(fds[1]);
		if (!stored) {
			fprintf(stderr, "media_presenter: media_rings %s\n",
				slot == NULL ? "full" : "hello refused");
			if (pidfd >= 0)
				close(pidfd);
			close(conn);
		}
	}
	return NULL;
}

// PipeWire is the system graph. The policy restarts the daemon whenever the
// device set changes, so the presenter connects when the socket is up and
// reconnects after the daemon goes away. It never opens the hardware itself
// here: an exclusive open would keep PipeWire from starting.
void*
pipewire_thread(void* arg)
{
	(void)arg;
	while (gRun) {
		if (gPw != NULL && pw_backend_lost(gPw)) {
			pw_backend_close(gPw);
			gPw = NULL;
			fprintf(stderr, "media_presenter: PipeWire went away;"
				" reconnecting\n");
		}
		if (gPw == NULL) {
			PwBackend* backend = NULL;
			if (pw_backend_open(&backend, mix_fill, on_clock, gClock) == B_OK) {
				gPw = backend;
				fprintf(stderr, "media_presenter: PipeWire connected\n");
			}
		}
		if (gPw != NULL) {
			pthread_mutex_lock(&gRingLock);
			bool active = gBeepPlaying.load();
			for (int i = 0; i < kMaxRings && !active; i++)
				active = gRings[i].used;
			pthread_mutex_unlock(&gRingLock);
			pw_backend_set_active(gPw, active);
		}
		usleep(250000);
	}
	return NULL;
}

}  // namespace


status_t
engine_start(EngineBackend backend, DeviceTimeSource* clock,
	const char* alsaDevice)
{
	gClock = clock;
	gRun = 1;
	if (!gBeepReady) {
		if (ring_create(2, kRingStride, &gBeepRing) == B_OK)
			gBeepReady = true;
	}
	pthread_t thread;
	pthread_create(&thread, NULL, ring_thread, NULL);
	pthread_detach(thread);
	pthread_create(&thread, NULL, beep_thread, NULL);
	pthread_detach(thread);
	capture_list_start();

	if (backend == kEnginePipeWire) {
		pthread_create(&thread, NULL, pipewire_thread, NULL);
		pthread_detach(thread);
		return B_OK;
	}

	const char* device = (alsaDevice != NULL && alsaDevice[0] != '\0')
		? alsaDevice : "hw:0,0";
	try_capture(device);
	char* owned = strdup(device);
	pthread_create(&thread, NULL, alsa_thread, owned);
	pthread_detach(thread);
	return B_OK;
}

}  // namespace media
}  // namespace kanso
