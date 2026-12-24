// Guest check. Left channel is a 440 Hz tone through BSoundPlayer.
// Right channel is an 880 Hz tone through the ALSA default device, which
// pipewire-alsa sends into the same graph. Do not run this on the host.
#include <KansoSessionPaths.h>
#include <Application.h>
#include <MediaDefs.h>
#include <OS.h>
#include <SoundPlayer.h>

#include <alsa/asoundlib.h>

#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>


namespace {

struct Tone {
	double	phase;
	int		hz;
	int		channel;
};

void
fill_tone(void* cookie, void* buffer, size_t size,
	const media_raw_audio_format& format)
{
	Tone* tone = static_cast<Tone*>(cookie);
	int16_t* out = static_cast<int16_t*>(buffer);
	uint32 channels = format.channel_count != 0 ? format.channel_count : 2;
	size_t frames = size / (channels * sizeof(int16_t));
	double rate = format.frame_rate != 0 ? format.frame_rate : 48000.0;
	double step = 2.0 * 3.141592653589793 * tone->hz / rate;
	for (size_t i = 0; i < frames; i++) {
		int16_t sample = (int16_t)(sin(tone->phase) * 8000.0);
		for (uint32 c = 0; c < channels; c++)
			out[i * channels + c] = (c == (uint32)tone->channel) ? sample : 0;
		tone->phase += step;
		if (tone->phase > 2.0 * 3.141592653589793)
			tone->phase -= 2.0 * 3.141592653589793;
	}
}

void*
alsa_right(void*)
{
	kanso_session::EnsureRuntimeEnv();
	snd_pcm_t* pcm = NULL;
	int err = snd_pcm_open(&pcm, "default", SND_PCM_STREAM_PLAYBACK, 0);
	if (err < 0) {
		fprintf(stderr, "media_check: ALSA default: %s\n", snd_strerror(err));
		return NULL;
	}
	snd_pcm_hw_params_t* params;
	snd_pcm_hw_params_alloca(&params);
	snd_pcm_hw_params_any(pcm, params);
	snd_pcm_hw_params_set_access(pcm, params, SND_PCM_ACCESS_RW_INTERLEAVED);
	snd_pcm_hw_params_set_format(pcm, params, SND_PCM_FORMAT_S16_LE);
	snd_pcm_hw_params_set_channels(pcm, params, 2);
	unsigned rate = 48000;
	snd_pcm_hw_params_set_rate_near(pcm, params, &rate, NULL);
	snd_pcm_uframes_t frames = 256;
	snd_pcm_hw_params_set_period_size_near(pcm, params, &frames, NULL);
	err = snd_pcm_hw_params(pcm, params);
	if (err < 0) {
		fprintf(stderr, "media_check: hw params: %s\n", snd_strerror(err));
		snd_pcm_close(pcm);
		return NULL;
	}
	double phase = 0;
	double step = 2.0 * 3.141592653589793 * 880.0 / (double)rate;
	if (frames > 256) {
		fprintf(stderr, "media_check: period %lu is above 256\n",
			(unsigned long)frames);
		snd_pcm_close(pcm);
		return NULL;
	}
	int16_t buffer[256 * 2];
	for (int period = 0; period < (int)(rate / frames) * 3; period++) {
		for (snd_pcm_uframes_t i = 0; i < frames; i++) {
			int16_t sample = (int16_t)(sin(phase) * 8000.0);
			buffer[i * 2] = 0;
			buffer[i * 2 + 1] = sample;
			phase += step;
		}
		snd_pcm_sframes_t wrote = snd_pcm_writei(pcm, buffer, frames);
		if (wrote < 0)
			snd_pcm_recover(pcm, (int)wrote, 1);
	}
	snd_pcm_drain(pcm);
	snd_pcm_close(pcm);
	return NULL;
}

class CheckApp : public BApplication {
public:
	CheckApp()
		:
		BApplication("application/x-vnd.Kanso-media-check")
	{
	}

	void ReadyToRun() override
	{
		kanso_session::EnsureRuntimeEnv();
		pthread_t thread;
		pthread_create(&thread, NULL, alsa_right, NULL);

		media_raw_audio_format format;
		memset(&format, 0, sizeof(format));
		format.frame_rate = 48000;
		format.channel_count = 2;
		format.format = media_raw_audio_format::B_AUDIO_SHORT;
		format.byte_order = B_MEDIA_LITTLE_ENDIAN;
		format.buffer_size = 1024;
		fTone.phase = 0;
		fTone.hz = 440;
		fTone.channel = 0;
		fPlayer = new BSoundPlayer(&format, "media_check", fill_tone, NULL,
			&fTone);
		status_t status = fPlayer->InitCheck();
		if (status != B_OK) {
			fprintf(stderr, "media_check: player: %s\n", strerror(status));
		} else {
			fPlayer->Start();
			fPlayer->SetHasData(true);
			// The ALSA client is linked by the policy after its ports
			// appear. Keep the mixer tone running long enough that the
			// two still overlap for more than half a second.
			snooze(5000000);
			fPlayer->Stop();
		}
		pthread_join(thread, NULL);
		fprintf(stderr, "media_check: done\n");
		Quit();
	}

private:
	Tone			fTone;
	BSoundPlayer*	fPlayer;
};

}  // namespace


int
main()
{
	CheckApp app;
	app.Run();
	return 0;
}
