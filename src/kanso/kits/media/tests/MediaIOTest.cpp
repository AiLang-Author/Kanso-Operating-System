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


static size_t
HeapInUse()
{
	struct mallinfo2 info = mallinfo2();
	return info.uordblks + info.hblkhd;
}


static int32
SemaphoresInUse()
{
	thread_info thread;
	get_thread_info(find_thread(NULL), &thread);
	int32 count = 0;
	int32 cookie = 0;
	sem_info info;
	while (get_next_sem_info(thread.team, &cookie, &info) == B_OK)
		count++;
	return count;
}


namespace {

class StreamAdapter : public BAdapterIO {
public:
	StreamAdapter()
		:
		BAdapterIO(B_MEDIA_STREAMING | B_MEDIA_SEEKABLE | B_MEDIA_MUTABLE_SIZE,
			0)
	{
	}
};

}	// namespace


TEST(BAdapterIO, FlushBeforeReportsAndFreesOnFailure)
{
	StreamAdapter adapter;
	ASSERT_EQ(adapter.BuildInputAdapter()->Write("0123456789", 10), 10);

	EXPECT_EQ(adapter.FlushBefore(100), B_BAD_VALUE);

	size_t before = HeapInUse();
	for (int32 i = 0; i < 10000; i++)
		adapter.FlushBefore(100);
	EXPECT_LT(HeapInUse(), before + 100000);

	// not read yet
	EXPECT_EQ(adapter.FlushBefore(4), B_BAD_VALUE);

	EXPECT_EQ(adapter.Seek(4, SEEK_SET), 4);
	EXPECT_EQ(adapter.FlushBefore(4), B_OK);
	char data[6];
	EXPECT_EQ(adapter.ReadAt(4, data, 6), 6);
	EXPECT_EQ(memcmp(data, "456789", 6), 0);

	// nothing left to drop there
	before = HeapInUse();
	for (int32 i = 0; i < 10000; i++)
		EXPECT_EQ(adapter.FlushBefore(1), B_OK);
	EXPECT_LT(HeapInUse(), before + 100000);
}


TEST(BAdapterIO, RefusedSeekLeavesNoSemaphore)
{
	StreamAdapter adapter;
	ASSERT_EQ(adapter.BuildInputAdapter()->Write("0123456789", 10), 10);
	ASSERT_EQ(adapter.Seek(4, SEEK_SET), 4);
	ASSERT_EQ(adapter.FlushBefore(4), B_OK);

	int32 before = SemaphoresInUse();
	for (int32 i = 0; i < 10; i++)
		EXPECT_EQ(adapter.Seek(0, SEEK_SET), (off_t)B_NOT_SUPPORTED);
	EXPECT_EQ(SemaphoresInUse(), before);
}


namespace {

// A backend that can continue the stream at any position.
class SeekingAdapter : public StreamAdapter {
public:
	SeekingAdapter()
		:
		fRequested(-1)
	{
	}

	off_t	fRequested;

protected:
	virtual status_t SeekRequested(off_t position)
	{
		fRequested = position;
		SeekCompleted();
		return B_OK;
	}
};

}	// namespace


TEST(BAdapterIO, SeekSetLooksAtTheTarget)
{
	StreamAdapter adapter;
	ASSERT_EQ(adapter.BuildInputAdapter()->Write("0123456789", 10), 10);
	ASSERT_EQ(adapter.Seek(4, SEEK_SET), 4);
	ASSERT_EQ(adapter.FlushBefore(4), B_OK);

	// still in the buffer, although position 0 is not
	EXPECT_EQ(adapter.Seek(6, SEEK_SET), 6);
	EXPECT_EQ(adapter.Position(), 6);
	EXPECT_EQ(adapter.Seek(1, SEEK_CUR), 7);
	EXPECT_EQ(adapter.Position(), 7);

	// not received, and nothing more will come
	EXPECT_EQ(adapter.Seek(100, SEEK_SET), (off_t)B_NOT_SUPPORTED);
	EXPECT_EQ(adapter.Position(), 7);
}


TEST(BAdapterIO, SeekAsksTheBackendForTheTarget)
{
	SeekingAdapter adapter;
	ASSERT_EQ(adapter.BuildInputAdapter()->Write("0123456789", 10), 10);
	ASSERT_EQ(adapter.Seek(8, SEEK_SET), 8);
	ASSERT_EQ(adapter.FlushBefore(8), B_OK);

	EXPECT_EQ(adapter.Seek(5, SEEK_SET), 5);
	EXPECT_EQ(adapter.fRequested, 5);
	EXPECT_EQ(adapter.Position(), 5);

	EXPECT_EQ(adapter.Seek(-2, SEEK_CUR), 3);
	EXPECT_EQ(adapter.fRequested, 3);
	EXPECT_EQ(adapter.Position(), 3);

	// what the backend sends now starts there
	ASSERT_EQ(adapter.BuildInputAdapter()->Write("3456", 4), 4);
	char data[4];
	EXPECT_EQ(adapter.ReadAt(3, data, 4), 4);
	EXPECT_EQ(memcmp(data, "3456", 4), 0);
}
