// Classes that need a media plug-in. TestPlugin.cpp is the only one they find
// besides the installed ones: the test puts it into a data folder of its own.
#include <gtest/gtest.h>

#include <malloc.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <filesystem>
#include <string>

#include <MediaDecoder.h>
#include <MediaEncoder.h>
#include <MediaFile.h>
#include <MediaTrack.h>
#include <Url.h>

#include "TestPlugin.h"


TestPluginState gTestPluginState;


namespace {

class MediaPluginTest : public testing::Test {
protected:
	static void SetUpTestSuite()
	{
		char path[] = "/tmp/kanso-plugin-test-XXXXXX";
		ASSERT_NE(mkdtemp(path), nullptr);
		sFolder = path;
		std::string plugins = sFolder
			+ "/kanso/non-packaged/add-ons/media/plugins";
		std::filesystem::create_directories(plugins);
		std::filesystem::copy_file(TEST_PLUGIN_PATH,
			plugins + "/kanso_test_plugin.so");
		setenv("XDG_DATA_HOME", path, 1);
	}

	static void TearDownTestSuite()
	{
		std::filesystem::remove_all(sFolder);
	}

	void SetUp() override
	{
		gTestPluginState.refuseSeek = false;
		gTestPluginState.frameRate = 44100;
		gTestPluginState.liveSources = 0;
	}

	static std::string sFolder;
};

std::string MediaPluginTest::sFolder;


media_format
EncodedFormat(int32 encoding)
{
	media_format format;
	format.type = B_MEDIA_ENCODED_AUDIO;
	format.u.encoded_audio = media_encoded_audio_format::wildcard;
	format.u.encoded_audio.encoding
		= (media_encoded_audio_format::audio_encoding)encoding;
	return format;
}

}	// namespace


TEST_F(MediaPluginTest, EncoderFromAFormatIsInitialized)
{
	media_format format = EncodedFormat(7);
	BMediaBufferEncoder encoder;
	ASSERT_EQ(encoder.SetTo(&format), B_OK);
	EXPECT_EQ(encoder.InitCheck(), B_OK);
}


TEST_F(MediaPluginTest, EncoderReportsAnOutputFormatItCannotMake)
{
	media_format format = EncodedFormat(7);
	BMediaBufferEncoder encoder;
	ASSERT_EQ(encoder.SetTo(&format), B_OK);

	media_format input;
	input.type = B_MEDIA_RAW_AUDIO;
	input.u.raw_audio = media_raw_audio_format::wildcard;
	media_format unknown = EncodedFormat(99);
	EXPECT_NE(encoder.SetFormat(&input, &unknown), B_OK);
	EXPECT_NE(encoder.InitCheck(), B_OK);
}


TEST_F(MediaPluginTest, CodecInfoWithoutABuffer)
{
	BMediaFile file(BUrl("test:", true));
	ASSERT_EQ(file.InitCheck(), B_OK);
	BMediaTrack* track = file.TrackAt(0);
	ASSERT_NE(track, nullptr);
	EXPECT_EQ(track->GetCodecInfo(NULL), B_BAD_VALUE);
}


// The reader has moved when the decoder refuses, so that is where the next
// frames come from.
TEST_F(MediaPluginTest, PositionAfterTheDecoderRefusedASeek)
{
	BMediaFile file(BUrl("test:", true));
	ASSERT_EQ(file.InitCheck(), B_OK);
	BMediaTrack* track = file.TrackAt(0);
	ASSERT_NE(track, nullptr);

	gTestPluginState.refuseSeek = true;
	bigtime_t time = 2000000;
	EXPECT_EQ(track->SeekToTime(&time), B_ERROR);
	EXPECT_EQ(track->CurrentTime(), 2000000);
	EXPECT_EQ(track->CurrentFrame(), 88200);

	int64 frame = 44100;
	EXPECT_EQ(track->SeekToFrame(&frame), B_ERROR);
	EXPECT_EQ(track->CurrentTime(), 1000000);
	EXPECT_EQ(track->CurrentFrame(), 44100);
}


TEST_F(MediaPluginTest, ReadFramesBeforeDecodedFormat)
{
	// Fill new memory, so that a field nobody sets is not 0 by chance.
	mallopt(M_PERTURB, 0x5a);
	for (float rate : { 44100.0f, 0.0f }) {
		gTestPluginState.frameRate = rate;
		BMediaFile file(BUrl("test:", true));
		ASSERT_EQ(file.InitCheck(), B_OK);
		BMediaTrack* track = file.TrackAt(0);
		ASSERT_NE(track, nullptr);

		char buffer[4096];
		int64 frames = 0;
		ASSERT_EQ(track->ReadFrames(buffer, &frames), B_OK);
		EXPECT_EQ(frames, 441);
		EXPECT_EQ(track->CurrentTime(), rate == 0 ? 1000000 : 1010000);
	}
	mallopt(M_PERTURB, 0);
}


TEST_F(MediaPluginTest, DecoderFromTheCodecInfoOfATrack)
{
	BMediaFile file(BUrl("test:", true));
	ASSERT_EQ(file.InitCheck(), B_OK);
	BMediaTrack* track = file.TrackAt(0);
	ASSERT_NE(track, nullptr);
	media_codec_info info;
	ASSERT_EQ(track->GetCodecInfo(&info), B_OK);

	BMediaBufferDecoder decoder(&info);
	EXPECT_EQ(decoder.InitCheck(), B_OK);

	// An id belongs to an encoder or to a decoder, never to both.
	BMediaBufferEncoder encoder(&info);
	EXPECT_NE(encoder.InitCheck(), B_OK);
}


TEST_F(MediaPluginTest, FileSetToAUrlDeletesTheSource)
{
	{
		BMediaFile file(BUrl("test:first", true));
		ASSERT_EQ(file.InitCheck(), B_OK);
		EXPECT_EQ(gTestPluginState.liveSources, 1);
		ASSERT_EQ(file.SetTo(BUrl("test:second", true)), B_OK);
		EXPECT_EQ(gTestPluginState.liveSources, 1);
	}
	EXPECT_EQ(gTestPluginState.liveSources, 0);
}
