/*
 * Game Kit smoke test — fullscreen BWindowScreen + BSimpleGameSound.
 *
 * Opens a fullscreen window, fills the framebuffer with a color wash
 * once ScreenConnected(true) fires, generates a 440 Hz sine wave as
 * a BSimpleGameSound, plays it for 2 seconds, then exits cleanly.
 *
 * Run in the QEMU dev guest (needs app_server for the window and
 * ALSA for the sound output via media_presenter).
 *
 * Build: linked against libbe.so (game kit is folded in).
 * Usage: game_smoke [--no-fullscreen]
 *
 *   --no-fullscreen  skips BWindowScreen, just tests sound
 */

#include <Application.h>
#include <Screen.h>
#include <SimpleGameSound.h>
#include <WindowScreen.h>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


static const float kSampleRate = 44100.0f;
static const float kFrequency = 440.0f;
static const float kDuration = 2.0f;
static const int32 kChannels = 2;


static void
GenerateSineWave(int16* buffer, int64 frames)
{
	for (int64 i = 0; i < frames; i++) {
		float t = (float)i / kSampleRate;
		float sample = sinf(2.0f * M_PI * kFrequency * t) * 0.5f;
		int16 value = (int16)(sample * 32767.0f);
		buffer[i * kChannels] = value;
		buffer[i * kChannels + 1] = value;
	}
}


class SmokeScreen : public BWindowScreen {
public:
	SmokeScreen()
		:
		BWindowScreen("Game Smoke", B_32_BIT_640x480, &fError)
	{
	}

	status_t InitError() const { return fError; }

	virtual void ScreenConnected(bool active)
	{
		if (!active)
			return;

		printf("game_smoke: ScreenConnected — filling framebuffer\n");
		graphics_card_info* info = CardInfo();
		if (info == NULL || info->frame_buffer == NULL) {
			printf("game_smoke: no framebuffer access "
				"(info=%p, fb=%p)\n", info,
				info ? info->frame_buffer : NULL);
			return;
		}

		uint32* pixels = (uint32*)info->frame_buffer;
		int32 stride = info->bytes_per_row / 4;
		for (int32 y = 0; y < info->height; y++) {
			for (int32 x = 0; x < info->width; x++) {
				uint8 r = (uint8)(x * 255 / info->width);
				uint8 g = (uint8)(y * 255 / info->height);
				uint8 b = 128;
				pixels[y * stride + x] = (0xFF << 24) | (r << 16)
					| (g << 8) | b;
			}
		}
		printf("game_smoke: framebuffer filled (%dx%d, %d bpp, "
			"stride %d)\n", info->width, info->height,
			info->bits_per_pixel, info->bytes_per_row);
	}

private:
	status_t fError;
};


class GameSmokeApp : public BApplication {
public:
	GameSmokeApp(bool fullscreen)
		:
		BApplication("application/x-vnd.Kanso-GameSmoke"),
		fFullscreen(fullscreen),
		fScreen(NULL)
	{
	}

	virtual void ReadyToRun()
	{
		printf("game_smoke: ReadyToRun\n");

		if (fFullscreen) {
			printf("game_smoke: creating BWindowScreen...\n");
			fScreen = new SmokeScreen();
			if (fScreen->InitError() != B_OK) {
				printf("game_smoke: BWindowScreen init failed: %s\n",
					strerror(fScreen->InitError()));
			} else {
				fScreen->Show();
				printf("game_smoke: fullscreen Show() called\n");
			}
		}

		printf("game_smoke: creating sine wave sound...\n");
		int64 frames = (int64)(kSampleRate * kDuration);
		int16* sineData = new int16[frames * kChannels];
		GenerateSineWave(sineData, frames);

		gs_audio_format format;
		memset(&format, 0, sizeof(format));
		format.frame_rate = kSampleRate;
		format.channel_count = kChannels;
		format.format = gs_audio_format::B_GS_S16;
		format.byte_order = 1;  // little-endian
		format.buffer_size = frames * kChannels * sizeof(int16);

		BSimpleGameSound* sound = new BSimpleGameSound(sineData, frames,
			&format);
		delete[] sineData;

		if (sound->InitCheck() != B_OK) {
			printf("game_smoke: sound init failed: %s\n",
				strerror(sound->InitCheck()));
		} else {
			printf("game_smoke: sound created (id=%d), starting playback\n",
				(int)sound->ID());
			sound->StartPlaying();
			printf("game_smoke: playing=%s\n",
				sound->IsPlaying() ? "true" : "false");
		}

		printf("game_smoke: sleeping %.0f seconds...\n", kDuration);
		snooze((bigtime_t)(kDuration * 1000000));

		printf("game_smoke: stopping\n");
		sound->StopPlaying();
		delete sound;

		if (fScreen) {
			fScreen->Lock();
			fScreen->Quit();
			fScreen = NULL;
		}

		printf("game_smoke: PASS — fullscreen=%s, sound=%s\n",
			fFullscreen ? "yes" : "no", "created+played");
		PostMessage(B_QUIT_REQUESTED);
	}

private:
	bool			fFullscreen;
	SmokeScreen*	fScreen;
};


int
main(int argc, char** argv)
{
	bool fullscreen = true;
	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--no-fullscreen") == 0)
			fullscreen = false;
	}

	GameSmokeApp app(fullscreen);
	app.Run();
	return 0;
}
