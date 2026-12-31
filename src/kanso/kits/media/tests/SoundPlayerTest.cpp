#include <gtest/gtest.h>

#include <malloc.h>
#include <stdlib.h>
#include <string.h>

#include <thread>
#include <vector>

#include <OS.h>
#include <Sound.h>
#include <SoundPlayer.h>


namespace {

// The play list works without a sound server. Name one that does not exist, so
// that the test never plays anything on the machine it runs on.
class BSoundPlayerTest : public testing::Test {
protected:
	virtual void SetUp()
	{
		setenv("PIPEWIRE_REMOTE", "kanso-test-no-such-server", 1);
		media_raw_audio_format format = media_raw_audio_format::wildcard;
		format.format = media_raw_audio_format::B_AUDIO_SHORT;
		format.channel_count = 2;
		format.frame_rate = 48000;
		fSound = new BSound(calloc(1, 4096), 4096, format, true);
	}

	virtual void TearDown()
	{
		fSound->ReleaseRef();
	}

	BSound*	fSound;
};

}	// namespace


TEST_F(BSoundPlayerTest, DestructorReleasesTheSounds)
{
	int32 before = fSound->RefCount();
	{
		BSoundPlayer player("test");
		ASSERT_NE(player.InitCheck(), B_OK);
		EXPECT_GE(player.StartPlaying(fSound), 0);
		EXPECT_GE(player.StartPlaying(fSound), 0);
		EXPECT_EQ(fSound->RefCount(), before + 2);
	}
	EXPECT_EQ(fSound->RefCount(), before);
}


TEST_F(BSoundPlayerTest, WaitForSoundWaitsForTheEnd)
{
	mallopt(M_PERTURB, 0xaa);
		// new memory is not zero, so an unset semaphore ID is a wrong one
	BSoundPlayer player("test");
	BSoundPlayer::play_id id = player.StartPlaying(fSound);
	mallopt(M_PERTURB, 0);
	ASSERT_GE(id, 0);

	status_t status = B_ERROR;
	bigtime_t waited = 0;
	std::thread waiter([&] {
		bigtime_t start = system_time();
		status = player.WaitForSound(id);
		waited = system_time() - start;
	});
	snooze(200000);
	EXPECT_EQ(player.StopPlaying(id), B_OK);
	waiter.join();
	EXPECT_EQ(status, B_OK);
	EXPECT_GT(waited, 50000);
}


namespace {

// Calls what the sound server would call for the next buffer.
template<typename T>
std::vector<T>
NextBuffer(BSoundPlayer& player, uint32 format, size_t frames)
{
	media_raw_audio_format raw = player.Format();
	raw.format = format;
	std::vector<T> buffer(frames * raw.channel_count, (T)99);
	player.BufferPlayer()(player.Cookie(), buffer.data(),
		buffer.size() * sizeof(T), raw);
	return buffer;
}


template<typename T>
BSound*
NewSound(uint32 sampleFormat, T value, size_t frames)
{
	media_raw_audio_format format = media_raw_audio_format::wildcard;
	format.format = sampleFormat;
	format.channel_count = 2;
	format.frame_rate = 48000;
	T* data = (T*)malloc(frames * 2 * sizeof(T));
	for (size_t i = 0; i < frames * 2; i++)
		data[i] = value;
	return new BSound(data, frames * 2 * sizeof(T), format, true);
}


template<typename T>
void
ExpectAll(const std::vector<T>& buffer, size_t from, size_t to, T value)
{
	for (size_t i = from; i < to; i++)
		ASSERT_EQ(buffer[i], value) << "sample " << i;
}

const uint32 kShort = media_raw_audio_format::B_AUDIO_SHORT;
const uint32 kInt = media_raw_audio_format::B_AUDIO_INT;
const uint32 kFloat = media_raw_audio_format::B_AUDIO_FLOAT;
const uint32 kUChar = media_raw_audio_format::B_AUDIO_UCHAR;

}	// namespace


TEST_F(BSoundPlayerTest, SoundsAreMixed)
{
	BSoundPlayer player("test");
	BSound* longSound = NewSound<int16>(kShort, 1000, 300);
	BSound* shortSound = NewSound<int16>(kShort, 200, 150);
	BSoundPlayer::play_id longID = player.StartPlaying(longSound);
	BSoundPlayer::play_id shortID = player.StartPlaying(shortSound);

	std::vector<int16> buffer = NextBuffer<int16>(player, kShort, 100);
	ExpectAll<int16>(buffer, 0, 200, 1200);

	// the short one ends in the middle of this buffer
	buffer = NextBuffer<int16>(player, kShort, 100);
	ExpectAll<int16>(buffer, 0, 100, 1200);
	ExpectAll<int16>(buffer, 100, 200, 1000);

	buffer = NextBuffer<int16>(player, kShort, 100);
	ExpectAll<int16>(buffer, 0, 200, 1000);
	EXPECT_FALSE(player.IsPlaying(shortID));
	EXPECT_TRUE(player.IsPlaying(longID));

	buffer = NextBuffer<int16>(player, kShort, 100);
	ExpectAll<int16>(buffer, 0, 200, 0);
	EXPECT_FALSE(player.IsPlaying(longID));

	EXPECT_EQ(longSound->RefCount(), 1);
	EXPECT_EQ(shortSound->RefCount(), 1);
	longSound->ReleaseRef();
	shortSound->ReleaseRef();
}


TEST_F(BSoundPlayerTest, EachSoundHasItsVolume)
{
	BSoundPlayer player("test");
	BSound* first = NewSound<int16>(kShort, 1000, 1000);
	BSound* second = NewSound<int16>(kShort, 400, 1000);
	player.StartPlaying(first, 0, 0.5f);
	BSoundPlayer::play_id id = player.StartPlaying(second, 0, 0.25f);
	ExpectAll<int16>(NextBuffer<int16>(player, kShort, 100), 0, 200, 600);

	EXPECT_EQ(player.SetSoundVolume(id, 0), B_OK);
	ExpectAll<int16>(NextBuffer<int16>(player, kShort, 100), 0, 200, 500);
	first->ReleaseRef();
	second->ReleaseRef();
}


TEST_F(BSoundPlayerTest, LoudSoundsAreClipped)
{
	BSoundPlayer shorts("test");
	BSound* sound = NewSound<int16>(kShort, -30000, 1000);
	shorts.StartPlaying(sound);
	shorts.StartPlaying(sound);
	ExpectAll<int16>(NextBuffer<int16>(shorts, kShort, 100), 0, 200, -32768);
	sound->ReleaseRef();

	BSoundPlayer ints("test");
	sound = NewSound<int32>(kInt, 2000000001, 1000);
	ints.StartPlaying(sound);
	ExpectAll<int32>(NextBuffer<int32>(ints, kInt, 100), 0, 200, 2000000001);
	ints.StartPlaying(sound);
	ExpectAll<int32>(NextBuffer<int32>(ints, kInt, 100), 0, 200, INT32_MAX);
	sound->ReleaseRef();

	// silence is 128 here
	BSoundPlayer bytes("test");
	sound = NewSound<uint8>(kUChar, 138, 150);
	bytes.StartPlaying(sound);
	bytes.StartPlaying(sound);
	ExpectAll<uint8>(NextBuffer<uint8>(bytes, kUChar, 100), 0, 200, 148);
	std::vector<uint8> end = NextBuffer<uint8>(bytes, kUChar, 100);
	ExpectAll<uint8>(end, 0, 100, 148);
	ExpectAll<uint8>(end, 100, 200, 128);
	sound->ReleaseRef();

	// floats have room above 1, and SetVolume() comes later
	BSoundPlayer floats("test");
	sound = NewSound<float>(kFloat, 0.75f, 1000);
	floats.StartPlaying(sound);
	floats.StartPlaying(sound);
	ExpectAll<float>(NextBuffer<float>(floats, kFloat, 100), 0, 200, 1.5f);
	sound->ReleaseRef();
}


TEST_F(BSoundPlayerTest, SoundStartsAtItsTime)
{
	BSoundPlayer player("test");
	BSound* sound = NewSound<int16>(kShort, 1000, 48000);

	// far away: nothing is heard, and nothing is lost
	BSoundPlayer::play_id id
		= player.StartPlaying(sound, system_time() + 3600000000LL);
	ExpectAll<int16>(NextBuffer<int16>(player, kShort, 100), 0, 200, 0);
	EXPECT_TRUE(player.IsPlaying(id));
	EXPECT_TRUE(player.HasData());
	EXPECT_EQ(player.StopPlaying(id), B_OK);

	// half a second into a buffer of one second
	player.StartPlaying(sound, system_time() + 500000);
	std::vector<int16> buffer = NextBuffer<int16>(player, kShort, 48000);
	size_t start = 0;
	while (start < buffer.size() && buffer[start] == 0)
		start++;
	EXPECT_EQ(start % 2, 0u);
	EXPECT_LE(start / 2, 24001u);
	EXPECT_GT(start / 2, 12000u);
	ExpectAll<int16>(buffer, start, buffer.size(), 1000);

	// the rest of the sound follows
	buffer = NextBuffer<int16>(player, kShort, 100);
	ExpectAll<int16>(buffer, 0, 200, 1000);
	sound->ReleaseRef();
}


namespace {

struct Restart {
	BSoundPlayer*	player;
	BSound*			sound;
	int32			done;
};

Restart* sRestart;

void
RestartSound(void*, BSoundPlayer::sound_player_notification what, ...)
{
	if (what != BSoundPlayer::B_SOUND_DONE)
		return;
	if (sRestart->done++ == 0)
		sRestart->player->StartPlaying(sRestart->sound);
}

}	// namespace


TEST_F(BSoundPlayerTest, NotifierMayStartTheNextSound)
{
	BSoundPlayer player("test", NULL, RestartSound);
	BSound* sound = NewSound<int16>(kShort, 1000, 100);
	Restart restart = { &player, sound, 0 };
	sRestart = &restart;
	player.StartPlaying(sound);
	player.StartPlaying(sound);
	ExpectAll<int16>(NextBuffer<int16>(player, kShort, 100), 0, 200, 2000);

	// both end, and the first to do so starts another one
	NextBuffer<int16>(player, kShort, 100);
	EXPECT_EQ(restart.done, 2);
	ExpectAll<int16>(NextBuffer<int16>(player, kShort, 100), 0, 200, 1000);
	EXPECT_EQ(sound->RefCount(), 2);
	NextBuffer<int16>(player, kShort, 100);
	EXPECT_EQ(sound->RefCount(), 1);
	sound->ReleaseRef();
}
