#include "MixPeriod.h"
#include "WavPcm.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <vector>

#include <gtest/gtest.h>

namespace {

double
measured_hz(const int16_t* samples, uint32_t count, uint32_t rate)
{
	int sign = 0;
	int crossings = 0;
	for (uint32_t i = 0; i < count; i++) {
		int s = samples[i] > 0 ? 1 : samples[i] < 0 ? -1 : 0;
		if (s == 0)
			continue;
		if (sign != 0 && s != sign)
			crossings++;
		sign = s;
	}
	return static_cast<double>(crossings) * rate / (2.0 * count);
}

void
fill_tone(int16_t* dst, uint32_t frames, double* phase, double step, int scale)
{
	for (uint32_t i = 0; i < frames; i++) {
		dst[i] = static_cast<int16_t>(sin(*phase) * scale);
		*phase += step;
	}
}

}  // namespace

TEST(MediaMix, ToneThroughRingIs440)
{
	constexpr uint32_t kRate = 48000;
	constexpr uint32_t kFrames = 256;
	constexpr uint32_t kPeriods = 200;
	constexpr uint32_t kGain = 65536;

	kanso::media::ConnectionRing ring;
	ASSERT_EQ(kanso::media::ring_create(4, kFrames * sizeof(int16_t), &ring), B_OK);

	int16_t quiet[kFrames];
	memset(quiet, 1, sizeof(quiet));
	kanso::media::ConnectionRing* rings[] = { &ring };
	uint32_t gains[] = { kGain };
	ASSERT_EQ(kanso::media::mix_period(rings, gains, 1, quiet, kFrames, 1), B_OK);
	for (uint32_t i = 0; i < kFrames; i++)
		EXPECT_EQ(quiet[i], 0);

	char path[64];
	snprintf(path, sizeof(path), "/tmp/kanso-media-440-%d.wav",
		static_cast<int>(getpid()));
	kanso::media::WavPcm wav;
	wav.fd = -1;
	struct CloseWav {
		kanso::media::WavPcm* wav;
		const char* path;
		~CloseWav()
		{
			if (wav->fd >= 0)
				kanso::media::wav_close(wav);
			unlink(path);
		}
	} closeWav{ &wav, path };
	ASSERT_EQ(kanso::media::wav_create(&wav, path, kRate, 1), B_OK);

	std::vector<int16_t> captured;
	captured.reserve(kPeriods * kFrames);
	double phase = 0;
	const double step = 2.0 * M_PI * 440.0 / kRate;
	int16_t slot[kFrames];
	bool pending = false;
	uint32_t produced = 0;
	uint32_t mixed = 0;
	while (mixed < kPeriods) {
		if (!pending && produced < kPeriods) {
			fill_tone(slot, kFrames, &phase, step, 16000);
			pending = true;
		}
		if (pending) {
			status_t status = kanso::media::ring_publish(&ring, slot, sizeof(slot));
			if (status == B_OK) {
				pending = false;
				produced++;
				continue;
			}
			ASSERT_EQ(status, B_WOULD_BLOCK);
		}
		int16_t period[kFrames];
		ASSERT_EQ(kanso::media::mix_period(rings, gains, 1, period, kFrames, 1),
			B_OK);
		ASSERT_EQ(kanso::media::wav_write(&wav, period, kFrames), B_OK);
		captured.insert(captured.end(), period, period + kFrames);
		mixed++;
	}

	kanso::media::ring_close(&ring);
	ASSERT_EQ(kanso::media::wav_close(&wav), B_OK);
	ASSERT_EQ(captured.size(), static_cast<size_t>(kPeriods * kFrames));

	uint32_t rate = 0;
	uint32_t channels = 0;
	uint32_t frames = 0;
	std::vector<int16_t> fromFile(captured.size());
	ASSERT_EQ(kanso::media::wav_read(path, &rate, &channels, fromFile.data(),
		static_cast<uint32_t>(fromFile.size()), &frames), B_OK);
	unlink(path);
	EXPECT_EQ(rate, kRate);
	EXPECT_EQ(channels, 1u);
	EXPECT_EQ(frames, static_cast<uint32_t>(captured.size()));
	EXPECT_EQ(memcmp(fromFile.data(), captured.data(),
		captured.size() * sizeof(int16_t)), 0);
	EXPECT_NEAR(measured_hz(fromFile.data(), frames, rate), 440.0, 1.0);
	(void)closeWav;
}

TEST(MediaMix, TwoStreamsCancelAndSaturate)
{
	int16_t dst[8];
	int16_t up[8];
	int16_t down[8];
	for (int i = 0; i < 8; i++) {
		dst[i] = 0;
		up[i] = 1000;
		down[i] = -1000;
	}
	kanso::media::mix_add(dst, up, 8, 65536);
	kanso::media::mix_add(dst, down, 8, 65536);
	for (int i = 0; i < 8; i++)
		EXPECT_EQ(dst[i], 0);

	dst[0] = 0;
	up[0] = 20000;
	kanso::media::mix_add(dst, up, 1, 32768);
	EXPECT_EQ(dst[0], 10000);

	dst[0] = 20000;
	kanso::media::mix_add(dst, up, 1, 65536);
	EXPECT_EQ(dst[0], 32767);

	constexpr uint32_t kFrames = 64;
	kanso::media::ConnectionRing tone;
	kanso::media::ConnectionRing invert;
	ASSERT_EQ(kanso::media::ring_create(2, kFrames * sizeof(int16_t), &tone), B_OK);
	ASSERT_EQ(kanso::media::ring_create(2, kFrames * sizeof(int16_t), &invert), B_OK);

	int16_t slot[kFrames];
	int16_t flipped[kFrames];
	double phase = 0.4;
	const double step = 2.0 * M_PI * 440.0 / 48000.0;
	fill_tone(slot, kFrames, &phase, step, 12000);
	for (uint32_t i = 0; i < kFrames; i++)
		flipped[i] = static_cast<int16_t>(-slot[i]);
	ASSERT_EQ(kanso::media::ring_publish(&tone, slot, sizeof(slot)), B_OK);
	ASSERT_EQ(kanso::media::ring_publish(&invert, flipped, sizeof(flipped)), B_OK);

	kanso::media::ConnectionRing* rings[] = { &tone, &invert };
	uint32_t gains[] = { 65536, 65536 };
	int16_t period[kFrames];
	memset(period, 7, sizeof(period));
	ASSERT_EQ(kanso::media::mix_period(rings, gains, 2, period, kFrames, 1), B_OK);
	for (uint32_t i = 0; i < kFrames; i++)
		EXPECT_EQ(period[i], 0);

	kanso::media::ring_close(&tone);
	kanso::media::ring_close(&invert);
}

TEST(MediaMix, TwoFullScaleStreamsKeepTheirShape)
{
	constexpr uint32_t kFrames = 32;
	kanso::media::ConnectionRing a;
	kanso::media::ConnectionRing b;
	ASSERT_EQ(kanso::media::ring_create(2, kFrames * sizeof(int16_t), &a), B_OK);
	ASSERT_EQ(kanso::media::ring_create(2, kFrames * sizeof(int16_t), &b), B_OK);

	int16_t hot[kFrames];
	int16_t hotter[kFrames];
	for (uint32_t i = 0; i < kFrames; i++) {
		hot[i] = 30000;
		hotter[i] = static_cast<int16_t>(i % 2 == 0 ? 30000 : -30000);
	}
	ASSERT_EQ(kanso::media::ring_publish(&a, hot, sizeof(hot)), B_OK);
	ASSERT_EQ(kanso::media::ring_publish(&b, hotter, sizeof(hotter)), B_OK);

	kanso::media::ConnectionRing* rings[] = { &a, &b };
	uint32_t gains[] = { 65536, 65536 };
	int16_t period[kFrames];
	ASSERT_EQ(kanso::media::mix_period(rings, gains, 2, period, kFrames, 1), B_OK);
	for (uint32_t i = 0; i < kFrames; i++) {
		int32_t expect = (30000 + hotter[i]) / 2;
		EXPECT_EQ(period[i], static_cast<int16_t>(expect));
	}

	kanso::media::ring_close(&a);
	kanso::media::ring_close(&b);
}
