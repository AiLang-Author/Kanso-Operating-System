// Media Kit classes that work on a BDataIO. Needs no media server.
#include <gtest/gtest.h>

#include <malloc.h>
#include <string.h>

#include <AdapterIO.h>
#include <DataIO.h>
#include <Entry.h>
#include <MediaDecoder.h>
#include <MediaDefs.h>
#include <MediaFile.h>
#include <Message.h>
#include <OS.h>


TEST(BMediaDecoder, NullFormatIsBadValue)
{
	BMediaBufferDecoder fromFormat((const media_format*)NULL);
	EXPECT_NE(fromFormat.InitCheck(), B_OK);

	BMediaBufferDecoder fromCodec((const media_codec_info*)NULL);
	EXPECT_NE(fromCodec.InitCheck(), B_OK);

	BMediaBufferDecoder decoder;
	EXPECT_EQ(decoder.SetTo((const media_format*)NULL), B_BAD_VALUE);
	EXPECT_EQ(decoder.SetTo((const media_codec_info*)NULL), B_BAD_VALUE);
}
