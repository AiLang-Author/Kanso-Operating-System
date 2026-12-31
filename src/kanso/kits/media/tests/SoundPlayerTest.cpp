#include <gtest/gtest.h>

#include <malloc.h>
#include <stdlib.h>

#include <thread>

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
