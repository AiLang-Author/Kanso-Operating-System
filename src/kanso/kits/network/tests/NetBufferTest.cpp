#include <gtest/gtest.h>

#include <string.h>

#include <string>
#include <vector>

#include <Message.h>
#include <NetBuffer.h>


static void
ExpectAppendedBytesMatch(const BMessage& message)
{
	ssize_t size = message.FlattenedSize();
	ASSERT_GT(size, 0);
	std::vector<char> expected(size);
	ASSERT_EQ(message.Flatten(expected.data(), size), B_OK);

	BNetBuffer buffer(size);
	ASSERT_EQ(buffer.AppendMessage(message), B_OK);
	ASSERT_EQ(buffer.Size(), (size_t)size);
	EXPECT_EQ(memcmp(buffer.Data(), expected.data(), size), 0);
}


TEST(NET_NetBuffer, AppendSmallMessage)
{
	BMessage message(0x42);
	message.AddInt32("n", 7);
	ASSERT_LE(message.FlattenedSize(), 2048);
	ExpectAppendedBytesMatch(message);
}


// Over 2048 bytes AppendMessage flattens into a heap buffer.
TEST(NET_NetBuffer, AppendLargeMessage)
{
	BMessage message(0x42);
	message.AddString("text", std::string(4096, 'x').c_str());
	ASSERT_GT(message.FlattenedSize(), 2048);
	ExpectAppendedBytesMatch(message);
}


TEST(NET_NetBuffer, ArchiveKeepsTheQueue)
{
	// 5 unread bytes in a buffer with other free space than that
	BNetBuffer buffer(64);
	ASSERT_EQ(buffer.AppendData("xxhello", 7), B_OK);
	char skipped[2];
	ASSERT_EQ(buffer.RemoveData(skipped, 2), B_OK);

	BMessage archive;
	ASSERT_EQ(buffer.Archive(&archive), B_OK);

	BArchivable* object = BNetBuffer::Instantiate(&archive);
	ASSERT_NE(object, nullptr);
	BNetBuffer* copy = dynamic_cast<BNetBuffer*>(object);
	ASSERT_NE(copy, nullptr);
	ASSERT_EQ(copy->Size(), (size_t)5);
	EXPECT_EQ(memcmp(copy->Data(), "hello", 5), 0);
	delete object;
}


TEST(NET_NetBuffer, EmptyQueueCanBeArchived)
{
	BNetBuffer buffer(64);
	BMessage archive;
	ASSERT_EQ(buffer.Archive(&archive), B_OK);

	BArchivable* object = BNetBuffer::Instantiate(&archive);
	ASSERT_NE(object, nullptr);
	EXPECT_EQ(dynamic_cast<BNetBuffer*>(object)->Size(), (size_t)0);
	delete object;
}


TEST(NET_NetBuffer, RemoveMessageReturnsWhatWasAppended)
{
	BMessage first('frst');
	first.AddInt32("n", 7);
	BMessage second('scnd');
	second.AddString("text", std::string(3000, 'a').c_str());

	BNetBuffer buffer(64);
	ASSERT_EQ(buffer.AppendMessage(first), B_OK);
	ASSERT_EQ(buffer.AppendMessage(second), B_OK);
	ASSERT_EQ(buffer.AppendInt32(42), B_OK);

	BMessage message;
	ASSERT_EQ(buffer.RemoveMessage(message), B_OK);
	EXPECT_EQ(message.what, (uint32)'frst');
	EXPECT_EQ(message.GetInt32("n", 0), 7);

	ASSERT_EQ(buffer.RemoveMessage(message), B_OK);
	EXPECT_EQ(message.what, (uint32)'scnd');
	EXPECT_EQ(strlen(message.GetString("text", "")), (size_t)3000);

	int32 number = 0;
	ASSERT_EQ(buffer.RemoveInt32(number), B_OK);
	EXPECT_EQ(number, 42);
	EXPECT_EQ(buffer.Size(), (size_t)0);
}


TEST(NET_NetBuffer, RemoveMessageLeavesOtherDataAlone)
{
	BMessage message;
	BNetBuffer buffer(64);
	EXPECT_NE(buffer.RemoveMessage(message), B_OK);

	ASSERT_EQ(buffer.AppendData("ab", 2), B_OK);
	EXPECT_NE(buffer.RemoveMessage(message), B_OK);
	EXPECT_EQ(buffer.Size(), (size_t)2);

	// a message whose end has not arrived yet
	BMessage whole('whol');
	whole.AddInt32("n", 7);
	std::vector<char> flat(whole.FlattenedSize());
	ASSERT_EQ(whole.Flatten(flat.data(), flat.size()), B_OK);
	BNetBuffer partial(64);
	ASSERT_EQ(partial.AppendData(flat.data(), flat.size() - 1), B_OK);
	EXPECT_NE(partial.RemoveMessage(message), B_OK);
	EXPECT_EQ(partial.Size(), flat.size() - 1);
}
