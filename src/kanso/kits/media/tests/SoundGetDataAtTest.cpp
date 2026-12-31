#include <gtest/gtest.h>
#include <Sound.h>
#include <MediaDefs.h>
#include <string.h>

static media_raw_audio_format make_format()
{
	media_raw_audio_format fmt;
	memset(&fmt, 0, sizeof(fmt));
	fmt.format = media_raw_audio_format::B_AUDIO_SHORT;
	fmt.channel_count = 1;
	fmt.frame_rate = 44100;
	fmt.byte_order = B_MEDIA_HOST_ENDIAN;
	fmt.buffer_size = 1024;
	return fmt;
}

TEST(BSoundGetDataAt, OffsetPastEnd)
{
	uint8 data[64];
	memset(data, 0xAB, sizeof(data));
	media_raw_audio_format fmt = make_format();
	BSound* sound = new BSound(data, sizeof(data), fmt, false);
	ASSERT_EQ(sound->InitCheck(), B_OK);

	uint8 dest[64];
	memset(dest, 0, sizeof(dest));
	size_t used = 999;
	EXPECT_FALSE(sound->GetDataAt(64, dest, sizeof(dest), &used));
	EXPECT_FALSE(sound->GetDataAt(100, dest, sizeof(dest), &used));
	sound->ReleaseRef();
}

TEST(BSoundGetDataAt, NegativeOffset)
{
	uint8 data[64];
	memset(data, 0xAB, sizeof(data));
	media_raw_audio_format fmt = make_format();
	BSound* sound = new BSound(data, sizeof(data), fmt, false);
	ASSERT_EQ(sound->InitCheck(), B_OK);

	uint8 dest[64];
	size_t used = 999;
	EXPECT_FALSE(sound->GetDataAt(-1, dest, sizeof(dest), &used));
	sound->ReleaseRef();
}

TEST(BSoundGetDataAt, ValidOffset)
{
	uint8 data[64];
	for (int i = 0; i < 64; i++)
		data[i] = (uint8)i;
	media_raw_audio_format fmt = make_format();
	BSound* sound = new BSound(data, sizeof(data), fmt, false);
	ASSERT_EQ(sound->InitCheck(), B_OK);

	uint8 dest[32];
	memset(dest, 0, sizeof(dest));
	size_t used = 0;
	EXPECT_TRUE(sound->GetDataAt(16, dest, sizeof(dest), &used));
	EXPECT_EQ(used, 32u);
	EXPECT_EQ(dest[0], 16);
	EXPECT_EQ(dest[31], 47);
	sound->ReleaseRef();
}

TEST(BSoundGetDataAt, ClampAtEnd)
{
	uint8 data[64];
	memset(data, 0xCC, sizeof(data));
	media_raw_audio_format fmt = make_format();
	BSound* sound = new BSound(data, sizeof(data), fmt, false);
	ASSERT_EQ(sound->InitCheck(), B_OK);

	uint8 dest[64];
	memset(dest, 0, sizeof(dest));
	size_t used = 0;
	EXPECT_TRUE(sound->GetDataAt(48, dest, sizeof(dest), &used));
	EXPECT_EQ(used, 16u);
	sound->ReleaseRef();
}
