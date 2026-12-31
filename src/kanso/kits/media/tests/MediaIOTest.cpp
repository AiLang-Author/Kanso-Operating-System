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


TEST(BMediaFile, CopyrightWithoutAReader)
{
	// fails before there is an extractor
	entry_ref missing;
	ASSERT_EQ(get_ref_for_path("/tmp/no such media file", &missing), B_OK);
	BMediaFile unopened(&missing);
	EXPECT_NE(unopened.InitCheck(), B_OK);
	EXPECT_EQ(unopened.Copyright(), nullptr);

	// has an extractor, but no reader knows this data
	BMallocIO garbage;
	garbage.Write("not a media file", 16);
	garbage.Seek(0, SEEK_SET);
	BMediaFile unknown(&garbage);
	EXPECT_NE(unknown.InitCheck(), B_OK);
	EXPECT_EQ(unknown.Copyright(), nullptr);
	BMessage metaData;
	EXPECT_NE(unknown.GetMetaData(&metaData), B_OK);
}
